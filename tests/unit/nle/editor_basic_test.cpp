#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "media/video_encoder.h"
#include "nle/nle.h"
#include "persist/sqlite_store.h"
#include "persist/timeline_serializer.h"
#include "timeline/timeline.h"

namespace rookie::nle {
namespace {

class TempDir {
public:
    TempDir() {
        path_ = std::filesystem::temp_directory_path() /
                ("rookie_nle_editor_basic_" + generate_uuid_v7().to_string());
        std::filesystem::create_directories(path_);
    }
    ~TempDir() {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }
    [[nodiscard]] const std::filesystem::path& path() const {
        return path_;
    }

private:
    std::filesystem::path path_;
};

void write_dummy_file(const std::filesystem::path& path) {
    VideoEncodeOptions options;
    options.resolution = {16, 16};
    options.frame_rate = Rational{30, 1};
    options.codec = "mpeg4";
    options.bitrate = 400000;
    auto encoder = VideoEncoder::open(path, options);
    ASSERT_TRUE(encoder.ok()) << encoder.status().message();
    for (FrameNumber frame = 0; frame < 4; ++frame) {
        FrameData data;
        data.desc = PortDesc{MediaType::Video, PixelFormat::RGBA8Unorm, {16, 16},
                             Timebase{Rational{30, 1}}};
        data.source_frame = frame;
        data.bytes.assign(16 * 16 * 4, 0);
        for (std::size_t index = 0; index < data.bytes.size(); index += 4) {
            data.bytes[index] = static_cast<std::uint8_t>(40 + frame * 30);
            data.bytes[index + 1] = static_cast<std::uint8_t>(60 + frame * 20);
            data.bytes[index + 2] = 120;
            data.bytes[index + 3] = 255;
        }
        ASSERT_TRUE(encoder.value().write_frame(data).ok());
    }
    ASSERT_TRUE(encoder.value().finish().ok());
}

template <typename Predicate>
bool wait_until(NleSession& session, Predicate predicate,
                std::chrono::milliseconds timeout = std::chrono::milliseconds(3000)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        session.events().poll_events();
        session.events().poll_job_events();
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    session.events().poll_events();
    session.events().poll_job_events();
    return predicate();
}

std::unique_ptr<NleSession> open_empty_session() {
    auto opened = NleSession::open(SessionOptions{});
    EXPECT_TRUE(opened.ok()) << opened.status().message();
    return opened.ok() ? std::move(opened).value() : nullptr;
}

TrackId add_video_track(NleSession& session, const std::string& name) {
    AddTrackCommand command;
    command.kind = TrackKind::Video;
    command.name = name;
    auto result = session.edit().submit(command);
    EXPECT_TRUE(result.ok()) << result.status().message();
    return result.ok() ? TrackId{result.value().affected.front()} : TrackId{};
}

ClipId insert_clip(NleSession& session, const TrackId& track, MediaId media) {
    InsertClipCommand command;
    command.track = track;
    command.media = media;
    command.timeline_range = FrameRange{0, 4};
    command.source_range = FrameRange{0, 4};
    command.link_audio = false;
    auto result = session.edit().submit(command);
    EXPECT_TRUE(result.ok()) << result.status().message();
    return result.ok() ? ClipId{result.value().affected.front()} : ClipId{};
}

MediaId import_dummy_media(NleSession& session, const std::filesystem::path& path) {
    const base::Status status = session.media().import_media({path});
    EXPECT_TRUE(status.ok()) << status.message();
    MediaId id{};
    EXPECT_TRUE(wait_until(session, [&]() {
        auto assets = session.media().assets();
        if (!assets.ok() || assets.value().empty()) {
            return false;
        }
        id = assets.value().front().id;
        return true;
    }));
    return id;
}

const NodeGroupNodeSnapshot* find_node(const NodeGroupSnapshot& group,
                                       const std::string& type) {
    for (const NodeGroupNodeSnapshot& node : group.nodes) {
        if (node.type == type) {
            return &node;
        }
    }
    return nullptr;
}

TEST(EditorBasicTest, FoldersCommandsHierarchyAndPersistence) {
    auto session = open_empty_session();
    ASSERT_NE(session, nullptr);
    const TrackId track = add_video_track(*session, "V1");

    CreateFolderCommand root_command;
    root_command.name = "主视频组";
    auto root_result = session->edit().submit(root_command);
    ASSERT_TRUE(root_result.ok()) << root_result.status().message();
    const FolderId root_folder = root_result.value().affected.front();

    CreateFolderCommand child_command;
    child_command.parent = root_folder;
    child_command.name = "子组";
    auto child_result = session->edit().submit(child_command);
    ASSERT_TRUE(child_result.ok()) << child_result.status().message();
    const FolderId child_folder = child_result.value().affected.front();

    MoveTrackToFolderCommand move_track;
    move_track.track = track;
    move_track.folder = root_folder;
    ASSERT_TRUE(session->edit().submit(move_track).ok());
    ASSERT_TRUE(session->edit()
                    .submit(SetFolderExpandedCommand{root_folder, false})
                    .ok());

    auto snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok()) << snapshot.status().message();
    ASSERT_EQ(snapshot.value().folders.size(), 1U);
    EXPECT_EQ(snapshot.value().folders.front().name, "主视频组");
    EXPECT_FALSE(snapshot.value().folders.front().expanded);
    ASSERT_EQ(snapshot.value().folders.front().children.size(), 1U);
    EXPECT_EQ(snapshot.value().folders.front().children.front().id, child_folder);
    ASSERT_EQ(snapshot.value().folders.front().track_ids.size(), 1U);
    EXPECT_EQ(snapshot.value().folders.front().track_ids.front(), track);

    auto hierarchy = session->timeline().hierarchy();
    ASSERT_TRUE(hierarchy.ok()) << hierarchy.status().message();
    ASSERT_GE(hierarchy.value().rows.size(), 3U);
    EXPECT_EQ(hierarchy.value().rows[0].kind, "folder");
    EXPECT_EQ(hierarchy.value().rows[0].name, "主视频组");
    EXPECT_TRUE(hierarchy.value().rows[0].expandable);
    EXPECT_EQ(hierarchy.value().rows[1].kind, "folder");
    EXPECT_EQ(hierarchy.value().rows[1].depth, 1);
    const auto track_row = std::find_if(
        hierarchy.value().rows.begin(), hierarchy.value().rows.end(),
        [&track](const TimelineHierarchyRow& row) { return row.id == track; });
    ASSERT_NE(track_row, hierarchy.value().rows.end());
    EXPECT_EQ(track_row->depth, 1);
    EXPECT_EQ(track_row->parent_id, root_folder);

    MoveFolderCommand move_child;
    move_child.folder = child_folder;
    move_child.new_parent = child_folder;
    EXPECT_FALSE(session->edit().submit(move_child).ok());
    move_child.new_parent = std::nullopt;
    ASSERT_TRUE(session->edit().submit(move_child).ok());
    hierarchy = session->timeline().hierarchy();
    ASSERT_TRUE(hierarchy.ok());
    int folder_roots = 0;
    for (const TimelineHierarchyNode& node : hierarchy.value().roots) {
        if (node.kind == "folder") {
            ++folder_roots;
        }
    }
    EXPECT_EQ(folder_roots, 2);

    RenameFolderCommand rename_child;
    rename_child.folder = child_folder;
    rename_child.name = "新子组";
    ASSERT_TRUE(session->edit().submit(rename_child).ok());
    snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok());
    const auto renamed = std::find_if(
        snapshot.value().folders.begin(), snapshot.value().folders.end(),
        [&child_folder](const FolderSnapshot& folder) { return folder.id == child_folder; });
    ASSERT_NE(renamed, snapshot.value().folders.end());
    EXPECT_EQ(renamed->name, "新子组");

    ASSERT_TRUE(session->edit().submit(RemoveFolderCommand{root_folder, true}).ok());
    snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok());
    EXPECT_EQ(snapshot.value().folders.size(), 1U);
    EXPECT_EQ(snapshot.value().folders.front().id, child_folder);
    ASSERT_TRUE(session->edit().undo().ok());
    snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok());
    EXPECT_EQ(snapshot.value().folders.size(), 2U);

}

TEST(EditorBasicTest, NodeGroupsFieldsModifiersAndCatalog) {
    auto session = open_empty_session();
    ASSERT_NE(session, nullptr);
    TempDir directory;
    const auto media_path = directory.path() / "clip.mp4";
    write_dummy_file(media_path);
    const MediaId media = import_dummy_media(*session, media_path);
    ASSERT_FALSE(media.is_nil());
    const TrackId track = add_video_track(*session, "V1");
    const ClipId clip = insert_clip(*session, track, media);
    ASSERT_FALSE(clip.is_nil());

    AddEffectCommand add_effect;
    add_effect.clip = clip;
    add_effect.type = EffectType::Brightness;
    auto effect_result = session->edit().submit(add_effect);
    ASSERT_TRUE(effect_result.ok()) << effect_result.status().message();
    const EffectId effect_id = effect_result.value().affected.front();

    auto snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok());
    ASSERT_EQ(snapshot.value().tracks.size(), 1U);
    ASSERT_EQ(snapshot.value().tracks.front().clips.size(), 1U);
    const ClipSnapshot& clip_snapshot = snapshot.value().tracks.front().clips.front();
    ASSERT_EQ(clip_snapshot.modifiers.size(), 1U);
    EXPECT_FALSE(clip_snapshot.modifiers.front().node_group_id.empty());
    const std::string group_id_text = clip_snapshot.modifiers.front().node_group_id;
    auto parsed_group = UUID128::from_string(group_id_text);
    ASSERT_TRUE(parsed_group.has_value());
    const NodeGroupId group_id = *parsed_group;

    auto group_result = session->timeline().node_group(group_id);
    ASSERT_TRUE(group_result.ok()) << group_result.status().message();
    const NodeGroupSnapshot& group = group_result.value();
    ASSERT_NE(find_node(group, "group_input"), nullptr);
    ASSERT_NE(find_node(group, "effect"), nullptr);
    ASSERT_NE(find_node(group, "group_output"), nullptr);

    const auto catalog = session->edit().node_catalog();
    EXPECT_FALSE(catalog.empty());
    EXPECT_NE(std::find_if(catalog.begin(), catalog.end(),
                           [](const NodeCatalogEntry& entry) {
                               return entry.type == "transform";
                           }),
              catalog.end());
    const auto fields = session->edit().field_catalog();
    EXPECT_FALSE(fields.empty());
    auto attributes = session->timeline().attributes();
    ASSERT_TRUE(attributes.ok());
    EXPECT_FALSE(attributes.value().empty());

    AddNodeCommand add_transform;
    add_transform.group = group_id;
    add_transform.type = "transform";
    add_transform.x = 10.0F;
    add_transform.y = 20.0F;
    auto transform_result = session->edit().submit(add_transform);
    ASSERT_TRUE(transform_result.ok()) << transform_result.status().message();
    const NodeId transform_id = transform_result.value().affected.front();

    AddNodeCommand add_field;
    add_field.group = group_id;
    add_field.type = "field.math";
    auto field_result = session->edit().submit(add_field);
    ASSERT_TRUE(field_result.ok()) << field_result.status().message();
    const NodeId field_id = field_result.value().affected.front();

    AddNodeCommand add_switch;
    add_switch.group = group_id;
    add_switch.type = "switch";
    auto switch_result = session->edit().submit(add_switch);
    ASSERT_TRUE(switch_result.ok()) << switch_result.status().message();
    const NodeId switch_id = switch_result.value().affected.front();

    group_result = session->timeline().node_group(group_id);
    ASSERT_TRUE(group_result.ok());
    const NodeId input_id = find_node(group_result.value(), "group_input")->id;
    const NodeId output_id = find_node(group_result.value(), "group_output")->id;
    ASSERT_TRUE(session->edit()
                    .submit(ConnectSocketsCommand{group_id, input_id, 0, transform_id, 0})
                    .ok());
    ASSERT_TRUE(session->edit()
                    .submit(ConnectSocketsCommand{group_id, transform_id, 0, output_id, 0})
                    .ok());
    EXPECT_FALSE(session->edit()
                     .submit(ConnectSocketsCommand{group_id, transform_id, 0, switch_id, 2})
                     .ok());
    group_result = session->timeline().node_group(group_id);
    ASSERT_TRUE(group_result.ok());
    ASSERT_FALSE(find_node(group_result.value(), "transform")->outputs.front().connected ==
                 false);
    EXPECT_TRUE(find_node(group_result.value(), "transform")->outputs.front().connected);
    ASSERT_TRUE(session->edit()
                    .submit(DisconnectSocketsCommand{group_id, transform_id, 0, output_id, 0})
                    .ok());
    group_result = session->timeline().node_group(group_id);
    EXPECT_FALSE(find_node(group_result.value(), "transform")->outputs.front().connected);

    EXPECT_FALSE(session->edit()
                     .submit(SetNodeFieldLinkCommand{group_id, transform_id, "amount",
                                                     field_id, 0, FieldDomain::Pixel})
                     .ok());
    ASSERT_TRUE(session->edit()
                    .submit(SetNodeFieldLinkCommand{group_id, transform_id, "scale",
                                                    field_id, 0, FieldDomain::Pixel})
                    .ok());
    group_result = session->timeline().node_group(group_id);
    ASSERT_TRUE(group_result.ok());
    const NodeGroupNodeSnapshot* transform = find_node(group_result.value(), "transform");
    ASSERT_NE(transform, nullptr);
    const auto scale_param = std::find_if(
        transform->params.begin(), transform->params.end(),
        [](const NodeParamSnapshot& param) { return param.id == "scale"; });
    ASSERT_NE(scale_param, transform->params.end());
    EXPECT_EQ(scale_param->mode, "field");
    ASSERT_TRUE(scale_param->field_node.has_value());
    EXPECT_EQ(*scale_param->field_node, field_id);
    ASSERT_TRUE(scale_param->domain.has_value());
    EXPECT_EQ(*scale_param->domain, FieldDomain::Pixel);

    ASSERT_TRUE(session->edit()
                    .submit(SetNodeParamCommand{group_id, transform_id, "scale", 2.0F})
                    .ok());
    group_result = session->timeline().node_group(group_id);
    ASSERT_TRUE(group_result.ok());
    transform = find_node(group_result.value(), "transform");
    const auto constant_param = std::find_if(
        transform->params.begin(), transform->params.end(),
        [](const NodeParamSnapshot& param) { return param.id == "scale"; });
    ASSERT_NE(constant_param, transform->params.end());
    EXPECT_EQ(constant_param->mode, "constant");

    ASSERT_TRUE(session->edit()
                    .submit(SetNodeFieldLinkCommand{group_id, transform_id, "scale",
                                                    field_id, 0, FieldDomain::Pixel})
                    .ok());
    ASSERT_TRUE(session->edit()
                    .submit(ClearNodeFieldLinkCommand{group_id, transform_id, "scale"})
                    .ok());
    ASSERT_TRUE(session->edit()
                    .submit(MoveNodeCommand{group_id, transform_id, 30.0F, 40.0F})
                    .ok());
    EXPECT_FALSE(session->edit().submit(RemoveNodeCommand{group_id, input_id}).ok());
    ASSERT_TRUE(session->edit().submit(RemoveNodeCommand{group_id, switch_id}).ok());

    CopyModifierCommand copy;
    copy.clip = clip;
    copy.modifier = effect_id;
    auto copy_result = session->edit().submit(copy);
    ASSERT_TRUE(copy_result.ok()) << copy_result.status().message();
    const EffectId copied_id = copy_result.value().affected[0];
    snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok());
    const ClipSnapshot& updated_clip = snapshot.value().tracks.front().clips.front();
    ASSERT_EQ(updated_clip.modifiers.size(), 2U);
    EXPECT_NE(updated_clip.modifiers[0].node_group_id, updated_clip.modifiers[1].node_group_id);
    EXPECT_NE(updated_clip.modifiers[0].id, copied_id);
    auto groups = session->timeline().node_groups();
    ASSERT_TRUE(groups.ok());
    EXPECT_EQ(groups.value().size(), 2U);
    EXPECT_NE(groups.value()[0].id, groups.value()[1].id);

    ASSERT_TRUE(session->edit()
                    .submit(SetModifierEnabledCommand{clip, effect_id, false})
                    .ok());
    snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok());
    EXPECT_FALSE(snapshot.value().tracks.front().clips.front().modifiers[0].enabled);
    ASSERT_TRUE(session->edit().undo().ok());
    snapshot = session->timeline().snapshot();
    ASSERT_TRUE(snapshot.ok());
    EXPECT_TRUE(snapshot.value().tracks.front().clips.front().modifiers[0].enabled);

}

TEST(EditorBasicTest, SelectionCommitsMediaMetadataRoundTrip) {
    auto session = open_empty_session();
    ASSERT_NE(session, nullptr);
    CreateFolderCommand folder_command;
    folder_command.name = "精选";
    auto folder_result = session->edit().submit(folder_command);
    ASSERT_TRUE(folder_result.ok());
    const FolderId folder = folder_result.value().affected.front();

    TimelineSelection selection;
    selection.folder = folder;
    ASSERT_TRUE(session->edit().set_selection(selection).ok());
    auto state = session->state();
    ASSERT_TRUE(state.selection.folder.has_value());
    EXPECT_EQ(*state.selection.folder, folder);

    auto commits = session->project().commits();
    ASSERT_TRUE(commits.ok()) << commits.status().message();
    ASSERT_GE(commits.value().size(), 1U);
    const std::string initial_hash = commits.value().front().hash;
    ASSERT_TRUE(session->edit().submit(RenameFolderCommand{folder, "精选 2"}).ok());
    commits = session->project().commits();
    ASSERT_TRUE(commits.ok());
    ASSERT_GE(commits.value().size(), 2U);
    const CommitSnapshot& latest = commits.value().back();
    EXPECT_FALSE(latest.hash.empty());
    EXPECT_EQ(latest.message, "Rename Folder");
    EXPECT_FALSE(latest.changes.empty());
    EXPECT_FALSE(latest.diff.empty());
    EXPECT_EQ(latest.status, "current");
    auto preview = session->project().preview_commit(latest.hash);
    ASSERT_TRUE(preview.ok());
    EXPECT_EQ(preview.value().full_hash, latest.full_hash);
    auto diff = session->project().compare_commits(initial_hash, latest.hash);
    ASSERT_TRUE(diff.ok());
    EXPECT_FALSE(diff.value().empty());
    auto branches = session->project().branches();
    ASSERT_TRUE(branches.ok());
    ASSERT_FALSE(branches.value().empty());
    EXPECT_EQ(branches.value().front().name, "main");
    EXPECT_TRUE(branches.value().front().current);
    EXPECT_EQ(branches.value().front().head_hash, latest.hash);

    ASSERT_TRUE(session->edit().set_ui_state({{"timeline.expanded", "1"}}).ok());
    auto ui_state = session->edit().ui_state();
    ASSERT_TRUE(ui_state.ok());
    EXPECT_EQ(ui_state.value().at("timeline.expanded"), "1");

    TempDir temp;
    auto store_result = SqliteStore::open(temp.path() / "metadata.db");
    ASSERT_TRUE(store_result.ok()) << store_result.status().message();
    auto store = std::move(store_result).value();
    StoredMediaAsset asset;
    asset.id = generate_uuid_v7();
    asset.display_name = "hero.mp4";
    asset.media.path = "hero.mp4";
    asset.ai_generated = true;
    asset.tags.push_back(MediaTagSnapshot{"highlight", "高光", 0.9F});
    SemanticSegmentSnapshot segment;
    segment.id = "seg-1";
    segment.range = FrameRange{0, 10};
    segment.label = "开场";
    segment.confidence = 0.8F;
    segment.keywords.push_back("intro");
    asset.segments.push_back(segment);
    asset.semantic_index.indexed_segments = 1;
    asset.semantic_index.status = "ready";
    asset.thumbnail_path = "thumbs/hero.jpg";
    ASSERT_TRUE(store->save_media_assets({asset}).ok());
    auto loaded_assets = store->load_media_assets();
    ASSERT_TRUE(loaded_assets.ok()) << loaded_assets.status().message();
    ASSERT_EQ(loaded_assets.value().size(), 1U);
    EXPECT_EQ(loaded_assets.value().front(), asset);
}


TEST(EditorBasicTest, TimelineV4MetadataRoundTrips) {
    Timeline timeline;
    timeline.id = generate_uuid_v7();
    timeline.project_name = "Round Trip";
    Track track;
    track.id = generate_uuid_v7();
    track.kind = TrackKind::Video;
    track.name = "V1";
    Clip clip;
    clip.id = generate_uuid_v7();
    clip.name = "Clip";
    clip.timeline_range = FrameRange{0, 10};
    clip.source_range = FrameRange{0, 10};
    clip.variant = "v2";
    clip.color_rgb = 0x33AAFF;
    Effect effect;
    effect.id = generate_uuid_v7();
    effect.type = EffectType::Brightness;
    effect.enabled = false;
    effect.node_group_id = generate_uuid_v7().to_string();
    clip.effects.push_back(effect);
    track.clips.push_back(clip);
    timeline.tracks.push_back(track);

    Folder folder;
    folder.id = generate_uuid_v7();
    folder.name = "主视频组";
    folder.icon = "folder-star";
    folder.expanded = false;
    folder.tracks.push_back(track.id);
    folder.props["color"] = "purple";
    timeline.folders.push_back(folder);

    NodeGroup group;
    group.id = generate_uuid_v7();
    group.name = "Brightness Group";
    group.asset_id = "brightness";
    const std::string effect_group_id = effect.node_group_id;
    group.id = *UUID128::from_string(effect_group_id);
    GraphNode input;
    input.id = generate_uuid_v7();
    input.type = "group_input";
    input.name = "Group Input";
    input.outputs.push_back(GraphSocket{"Media", SocketType::Media, false});
    GraphNode node;
    node.id = generate_uuid_v7();
    node.type = "effect";
    node.name = "Brightness";
    node.inputs.push_back(GraphSocket{"Media", SocketType::Media, false});
    node.outputs.push_back(GraphSocket{"Media", SocketType::Media, false});
    GraphParam param;
    param.id = "amount";
    param.label = "Amount";
    param.mode = "field";
    param.field_node = input.id;
    param.field_socket = 0;
    param.domain = FieldDomain::Pixel;
    node.params.push_back(param);
    GraphNode output;
    output.id = generate_uuid_v7();
    output.type = "group_output";
    output.name = "Group Output";
    output.inputs.push_back(GraphSocket{"Media", SocketType::Media, false});
    group.nodes = {input, node, output};
    group.links.push_back(GraphLink{input.id, 0, node.id, 0, SocketType::Media});
    group.links.push_back(GraphLink{node.id, 0, output.id, 0, SocketType::Media});
    timeline.node_groups.push_back(group);
    timeline.ui_state["timeline.cursor"] = "dashed";
    ASSERT_TRUE(timeline.validate().ok());

    auto bytes = serialize_timeline(timeline);
    ASSERT_TRUE(bytes.ok()) << bytes.status().message();
    auto decoded = deserialize_timeline(bytes.value());
    ASSERT_TRUE(decoded.ok()) << decoded.status().message();
    EXPECT_EQ(decoded.value(), timeline);
    ASSERT_EQ(decoded.value().folders.size(), 1U);
    EXPECT_EQ(decoded.value().folders.front().name, "主视频组");
    ASSERT_EQ(decoded.value().node_groups.size(), 1U);
    EXPECT_EQ(decoded.value().node_groups.front().nodes.size(), 3U);
    ASSERT_EQ(decoded.value().tracks.front().clips.front().effects.size(), 1U);
    EXPECT_FALSE(decoded.value().tracks.front().clips.front().effects.front().enabled);
    EXPECT_EQ(decoded.value().tracks.front().clips.front().variant, "v2");
    EXPECT_EQ(decoded.value().ui_state.at("timeline.cursor"), "dashed");
}

}  // namespace
}  // namespace rookie::nle
