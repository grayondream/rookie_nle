#include <algorithm>
#include <chrono>
#include <ctime>
#include <format>
#include <iomanip>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "nle/session_impl.h"

namespace rookie::nle {
namespace {

std::string entity_key(const UUID128& id) {
    return id.to_string();
}

std::string clip_summary(const Clip& clip) {
    std::ostringstream out;
    out << "track=" << clip.name << " range=" << clip.timeline_range.start << "+"
        << clip.timeline_range.duration << " effects=" << clip.effects.size()
        << " variant=" << clip.variant;
    return out.str();
}

std::string track_summary(const Track& track) {
    std::ostringstream out;
    out << "name=" << track.name << " kind=" << static_cast<int>(track.kind)
        << " layer=" << track.layer << " clips=" << track.clips.size()
        << " enabled=" << (track.enabled ? "1" : "0");
    return out.str();
}

std::string effect_summary(const Effect& effect) {
    std::ostringstream out;
    out << "type=" << static_cast<int>(effect.type)
        << " enabled=" << (effect.enabled ? "1" : "0")
        << " group=" << effect.node_group_id;
    return out.str();
}

std::string now_utc_string() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t timestamp = std::chrono::system_clock::to_time_t(now);
    std::tm utc{};
    gmtime_r(&timestamp, &utc);
    std::ostringstream out;
    out << std::put_time(&utc, "%Y-%m-%dT%H:%M:%SZ");
    return out.str();
}

void diff_entity(std::vector<DiffEntry>& diff, const std::string& type, const UUID128& id,
                 const std::string& path, const std::string& before, const std::string& after) {
    if (before == after) {
        return;
    }
    DiffEntry entry;
    entry.entity_type = type;
    entry.entity_id = id;
    entry.path = path;
    entry.before = before;
    entry.after = after;
    diff.push_back(std::move(entry));
}

}  // namespace

std::vector<DiffEntry> compute_timeline_diff(const Timeline& before, const Timeline& after) {
    std::vector<DiffEntry> diff;
    std::unordered_map<std::string, const Track*> before_tracks;
    for (const Track& track : before.tracks) {
        before_tracks[entity_key(track.id)] = &track;
    }
    for (const Track& track : after.tracks) {
        const std::string key = entity_key(track.id);
        auto iterator = before_tracks.find(key);
        const std::string after_summary = track_summary(track);
        const std::string before_summary = iterator == before_tracks.end()
                                               ? std::string{}
                                               : track_summary(*iterator->second);
        diff_entity(diff, "track", track.id, "track/" + key, before_summary, after_summary);
        if (iterator != before_tracks.end()) {
            before_tracks.erase(iterator);
        }
    }
    for (const auto& [key, track] : before_tracks) {
        diff_entity(diff, "track", track->id, "track/" + key, track_summary(*track), {});
    }

    std::unordered_map<std::string, const Clip*> before_clips;
    for (const Track& track : before.tracks) {
        for (const Clip& clip : track.clips) {
            before_clips[entity_key(clip.id)] = &clip;
        }
    }
    for (const Track& track : after.tracks) {
        for (const Clip& clip : track.clips) {
            const std::string key = entity_key(clip.id);
            auto iterator = before_clips.find(key);
            const std::string after_summary = clip_summary(clip);
            const std::string before_summary = iterator == before_clips.end()
                                                   ? std::string{}
                                                   : clip_summary(*iterator->second);
            diff_entity(diff, "clip", clip.id, "clip/" + key, before_summary, after_summary);
            if (iterator != before_clips.end()) {
                before_clips.erase(iterator);
            }
            std::unordered_map<std::string, const Effect*> before_effects;
            if (iterator != before_clips.end()) {
            }
            const Clip* previous_clip = nullptr;
            for (const Track& previous_track : before.tracks) {
                for (const Clip& candidate : previous_track.clips) {
                    if (candidate.id == clip.id) {
                        previous_clip = &candidate;
                    }
                }
            }
            if (previous_clip != nullptr) {
                for (const Effect& effect : previous_clip->effects) {
                    before_effects[entity_key(effect.id)] = &effect;
                }
            }
            for (const Effect& effect : clip.effects) {
                const std::string effect_key = entity_key(effect.id);
                auto effect_iterator = before_effects.find(effect_key);
                const std::string effect_after = effect_summary(effect);
                const std::string effect_before =
                    effect_iterator == before_effects.end()
                        ? std::string{}
                        : effect_summary(*effect_iterator->second);
                diff_entity(diff, "modifier", effect.id,
                            "clip/" + key + "/modifier/" + effect_key, effect_before,
                            effect_after);
                if (effect_iterator != before_effects.end()) {
                    before_effects.erase(effect_iterator);
                }
            }
            for (const auto& [effect_key, effect] : before_effects) {
                diff_entity(diff, "modifier", effect->id,
                            "clip/" + key + "/modifier/" + effect_key,
                            effect_summary(*effect), {});
            }
        }
    }
    for (const auto& [key, clip] : before_clips) {
        diff_entity(diff, "clip", clip->id, "clip/" + key, clip_summary(*clip), {});
    }

    std::unordered_map<std::string, const Folder*> before_folders;
    for (const Folder& folder : before.folders) {
        before_folders[entity_key(folder.id)] = &folder;
    }
    auto folder_summary = [](const Folder& folder) {
        return "name=" + folder.name + " tracks=" + std::to_string(folder.tracks.size()) +
               " children=" + std::to_string(folder.children.size());
    };
    for (const Folder& folder : after.folders) {
        const std::string key = entity_key(folder.id);
        auto iterator = before_folders.find(key);
        diff_entity(diff, "folder", folder.id, "folder/" + key,
                    iterator == before_folders.end() ? std::string{}
                                                     : folder_summary(*iterator->second),
                    folder_summary(folder));
        if (iterator != before_folders.end()) {
            before_folders.erase(iterator);
        }
    }
    for (const auto& [key, folder] : before_folders) {
        diff_entity(diff, "folder", folder->id, "folder/" + key, folder_summary(*folder), {});
    }

    std::unordered_map<std::string, const NodeGroup*> before_groups;
    for (const NodeGroup& group : before.node_groups) {
        before_groups[entity_key(group.id)] = &group;
    }
    auto group_summary = [](const NodeGroup& group) {
        return "name=" + group.name + " nodes=" + std::to_string(group.nodes.size()) +
               " links=" + std::to_string(group.links.size());
    };
    for (const NodeGroup& group : after.node_groups) {
        const std::string key = entity_key(group.id);
        auto iterator = before_groups.find(key);
        diff_entity(diff, "node_group", group.id, "node_group/" + key,
                    iterator == before_groups.end() ? std::string{}
                                                    : group_summary(*iterator->second),
                    group_summary(group));
        if (iterator != before_groups.end()) {
            before_groups.erase(iterator);
        }
    }
    for (const auto& [key, group] : before_groups) {
        diff_entity(diff, "node_group", group->id, "node_group/" + key,
                    group_summary(*group), {});
    }
    diff_entity(diff, "project", before.id, "project/name", before.project_name,
                after.project_name);
    return diff;
}

std::vector<ChangeChip> make_change_chips(const std::vector<DiffEntry>& diff) {
    int added_tracks = 0;
    int added_clips = 0;
    int removed_clips = 0;
    int modifiers = 0;
    int folders = 0;
    int node_groups = 0;
    for (const DiffEntry& entry : diff) {
        const bool added = entry.before.empty() && !entry.after.empty();
        const bool removed = !entry.before.empty() && entry.after.empty();
        if (entry.entity_type == "track" && added) {
            ++added_tracks;
        } else if (entry.entity_type == "clip" && added) {
            ++added_clips;
        } else if (entry.entity_type == "clip" && removed) {
            ++removed_clips;
        } else if (entry.entity_type == "modifier") {
            ++modifiers;
        } else if (entry.entity_type == "folder") {
            ++folders;
        } else if (entry.entity_type == "node_group") {
            ++node_groups;
        }
    }
    std::vector<ChangeChip> chips;
    if (added_tracks > 0) {
        chips.push_back(ChangeChip{"+" + std::to_string(added_tracks) + " 轨道", "track"});
    }
    if (added_clips > 0) {
        chips.push_back(ChangeChip{"+" + std::to_string(added_clips) + " Clip", "clip"});
    }
    if (removed_clips > 0) {
        chips.push_back(ChangeChip{"-" + std::to_string(removed_clips) + " Clip", "clip"});
    }
    if (modifiers > 0) {
        chips.push_back(ChangeChip{std::to_string(modifiers) + " 修改器变更", "modifier"});
    }
    if (folders > 0) {
        chips.push_back(ChangeChip{std::to_string(folders) + " 文件夹变更", "folder"});
    }
    if (node_groups > 0) {
        chips.push_back(ChangeChip{std::to_string(node_groups) + " 节点组变更", "node_group"});
    }
    if (chips.empty()) {
        chips.push_back(ChangeChip{"无结构变更", "other"});
    }
    return chips;
}

void record_commit(NleSessionImpl& session, const Timeline& before, const std::string& message) {
    const Timeline& after = session.formal_timeline();
    const UUID128 id = generate_uuid_v7();
    std::string full = id.to_string();
    full.erase(std::remove(full.begin(), full.end(), '-'), full.end());
    CommitRecord record;
    record.full_hash = full;
    record.hash = full;
    record.message = message.empty() ? "编辑" : message;
    record.time = now_utc_string();
    record.author = "用户";
    record.branch = session.current_branch_;
    record.diff = compute_timeline_diff(before, after);
    record.changes = make_change_chips(record.diff);
    record.snapshot = after;
    const std::lock_guard<std::mutex> lock(session.state_mutex);
    record.hash = std::format("{:07x}", session.commit_history_.size() + 1);
    session.commit_history_.push_back(std::move(record));
}

}  // namespace rookie::nle
