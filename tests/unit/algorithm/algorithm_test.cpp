#include <gtest/gtest.h>

#include <algorithm>
#include <any>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <variant>

#include "algorithm/algorithm_registry.h"
#include "algorithm/compositor.h"
#include "algorithm/cpu_image_effect.h"
#include "algorithm/image_effect.h"
#include "algorithm/motion_tracker.h"
#include "algorithm/sticker_renderer.h"
#include "graph/composite_node.h"
#include "graph/effect_node.h"
#include "graph/sticker_node.h"
#include "media/video_encoder.h"
#include "ops/analysis_nodes.h"

namespace rookie::nle {
namespace {

FrameData solid_frame(Resolution resolution, std::uint8_t r, std::uint8_t g, std::uint8_t b,
                      FrameNumber source_frame = 0) {
    FrameData frame;
    frame.desc = PortDesc{MediaType::Video, PixelFormat::RGBA8Unorm, resolution,
                          Timebase{Rational{30, 1}}};
    frame.source_frame = source_frame;
    frame.bytes.resize(static_cast<std::size_t>(resolution.width) *
                       static_cast<std::size_t>(resolution.height) * 4);
    for (std::size_t index = 0; index < frame.bytes.size(); index += 4) {
        frame.bytes[index] = r;
        frame.bytes[index + 1] = g;
        frame.bytes[index + 2] = b;
        frame.bytes[index + 3] = 255;
    }
    frame.content_signature = hash_string("solid:" + std::to_string(source_frame));
    return frame;
}

struct NodeRunResult {
    FrameData output{};
    RenderReport report{};
};

NodeRunResult run_node(INode& node, const FrameData& input) {
    const ResourceSlot input_slot{generate_uuid_v7(), 0};
    EXPECT_TRUE(node.bind_input(0, input_slot).ok());
    FrameContext context;
    context.frame = 0;
    context.timebase = Rational{30, 1};
    context.slots[input_slot] = input;
    context.report = nullptr;
    RenderReport report;
    context.report = &report;
    node.execute(context);
    NodeRunResult result;
    result.report = report;
    const auto iterator = context.slots.find(ResourceSlot{node.id(), 0});
    if (iterator != context.slots.end()) {
        result.output = iterator->second;
    }
    return result;
}

class CustomEffectBackend final : public ImageEffectBackend {
public:
    std::string_view type_name() const noexcept override {
        return "custom-effect";
    }
    base::Status apply(const ImageEffectRequest& request, FrameData& output) override {
        called = true;
        output = *request.input;
        for (std::size_t index = 0; index < output.bytes.size(); index += 4) {
            output.bytes[index] = 7;
        }
        return base::Status::success();
    }
    bool called{false};
};

TEST(AlgorithmCapabilityTest, EffectNodeDelegatesToRegisteredBackend) {
    auto state = std::make_shared<CustomEffectBackend>();
    ASSERT_TRUE(register_image_effect_backend(
                    EffectType::Custom, AlgorithmBackendKind::ThirdParty,
                    [state]() -> std::unique_ptr<ImageEffectBackend> {
                        struct Forward final : ImageEffectBackend {
                            explicit Forward(std::shared_ptr<CustomEffectBackend> target)
                                : target(std::move(target)) {}
                            std::string_view type_name() const noexcept override {
                                return target->type_name();
                            }
                            base::Status apply(const ImageEffectRequest& request,
                                               FrameData& output) override {
                                return target->apply(request, output);
                            }
                            std::shared_ptr<CustomEffectBackend> target;
                        };
                        return std::make_unique<Forward>(state);
                    })
                    .ok());

    Effect effect;
    effect.id = generate_uuid_v7();
    effect.type = EffectType::Custom;
    const FrameData input = solid_frame({4, 4}, 1, 2, 3);
    PortDesc desc = input.desc;
    EffectNode node(generate_uuid_v7(), effect, FrameRange{0, 10}, desc, FrameMapper{},
                    AlgorithmBackendKind::ThirdParty);
    auto result = run_node(node, input);
    EXPECT_TRUE(result.report.errors.empty());
    EXPECT_TRUE(state->called);
    ASSERT_GE(result.output.bytes.size(), 4U);
    EXPECT_EQ(result.output.bytes[0], 7);
    unregister_image_effect_backend(EffectType::Custom, AlgorithmBackendKind::ThirdParty);
}

class CustomCompositorBackend final : public CompositorBackend {
public:
    std::string_view type_name() const noexcept override {
        return "custom-compositor";
    }
    base::Status composite(const CompositorRequest& request, FrameData& output) override {
        called = true;
        output = FrameData{};
        output.desc = request.output_desc;
        output.bytes.assign(static_cast<std::size_t>(request.output_desc.resolution.width) *
                                static_cast<std::size_t>(request.output_desc.resolution.height) *
                                4,
                            0);
        output.transparent = false;
        return base::Status::success();
    }
    bool called{false};
};

TEST(AlgorithmCapabilityTest, CompositeNodeDelegatesToRegisteredBackend) {
    auto state = std::make_shared<CustomCompositorBackend>();
    ASSERT_TRUE(register_compositor_backend(
                    AlgorithmBackendKind::ThirdParty,
                    [state]() -> std::unique_ptr<CompositorBackend> {
                        struct Forward final : CompositorBackend {
                            explicit Forward(std::shared_ptr<CustomCompositorBackend> target)
                                : target(std::move(target)) {}
                            std::string_view type_name() const noexcept override {
                                return target->type_name();
                            }
                            base::Status composite(const CompositorRequest& request,
                                                   FrameData& output) override {
                                return target->composite(request, output);
                            }
                            std::shared_ptr<CustomCompositorBackend> target;
                        };
                        return std::make_unique<Forward>(state);
                    })
                    .ok());
    const FrameData input = solid_frame({4, 4}, 10, 20, 30);
    CompositeNode node(generate_uuid_v7(), input.desc, FrameMapper{}, 1,
                       AlgorithmBackendKind::ThirdParty);
    auto result = run_node(node, input);
    EXPECT_TRUE(result.report.errors.empty());
    EXPECT_TRUE(state->called);
    EXPECT_EQ(result.output.bytes[0], 0);
    unregister_compositor_backend(AlgorithmBackendKind::ThirdParty);
}

TEST(AlgorithmCapabilityTest, MotionTrackerProvidesSamplesThroughCapability) {
    std::vector<FrameData> frames;
    frames.push_back(solid_frame({8, 8}, 10, 10, 10, 0));
    frames.push_back(solid_frame({8, 8}, 20, 20, 20, 1));
    frames.push_back(solid_frame({8, 8}, 30, 30, 30, 2));
    auto tracker = MotionTracker::create();
    ASSERT_TRUE(tracker.ok()) << tracker.status().message();
    TrackData data;
    const base::Status status = tracker.value().track(frames, data);
    ASSERT_TRUE(status.ok()) << status.message();
    EXPECT_EQ(data.samples.size(), 3U);
    EXPECT_EQ(data.samples[0].frame, 0);
    EXPECT_EQ(data.samples[2].frame, 2);
}

TEST(AlgorithmCapabilityTest, StickerRendererBlendsOverlayAndStickerNodeUsesIt) {
    const FrameData input = solid_frame({8, 8}, 0, 0, 0);
    StickerRenderer renderer;
    auto created = StickerRenderer::create();
    ASSERT_TRUE(created.ok());
    StickerParams params;
    params.x = 0.5F;
    params.y = 0.5F;
    params.scale = 0.5F;
    params.opacity = 1.0F;
    params.color = "#ff0000";
    FrameData output;
    ASSERT_TRUE(created.value().render(input, params, output).ok());
    const std::size_t center = (4U * 8U + 4U) * 4U;
    EXPECT_EQ(output.bytes[center], 255);
    EXPECT_EQ(output.bytes[center + 1], 0);
    EXPECT_EQ(output.bytes[center + 2], 0);
    (void)renderer;

    Effect effect;
    effect.id = generate_uuid_v7();
    effect.type = EffectType::Sticker;
    effect.params.set("x", 0.5F);
    effect.params.set("y", 0.5F);
    effect.params.set("scale", 0.5F);
    effect.params.set("opacity", 1.0F);
    effect.params.set("color", std::string("#ff0000"));
    StickerNode node(generate_uuid_v7(), effect, FrameRange{0, 10}, input.desc,
                     FrameMapper{});
    auto result = run_node(node, input);
    EXPECT_TRUE(result.report.errors.empty());
    ASSERT_GE(result.output.bytes.size(), 4U);
    const std::size_t center2 = (4U * 8U + 4U) * 4U;
    EXPECT_EQ(result.output.bytes[center2], 255);
}

TEST(AlgorithmCapabilityTest, NewEffectDescriptorsExposeParams) {
    for (const EffectType type :
         {EffectType::Scale, EffectType::Rotate, EffectType::Grayscale,
          EffectType::Starlight}) {
        auto descriptor = effect_descriptor(type);
        ASSERT_TRUE(descriptor.ok()) << descriptor.status().message();
        EXPECT_EQ(descriptor.value().type, type);
        EXPECT_FALSE(descriptor.value().name.empty());
        EXPECT_FALSE(descriptor.value().params.empty());
        EXPECT_FALSE(descriptor.value().tags.empty());
    }

    auto starlight = effect_descriptor(EffectType::Starlight);
    ASSERT_TRUE(starlight.ok());
    const std::vector<ParamDescriptor>& params = starlight.value().params;
    const auto seed = std::find_if(params.begin(), params.end(),
                                   [](const ParamDescriptor& param) {
                                       return param.id == "seed";
                                   });
    ASSERT_NE(seed, params.end());
    EXPECT_EQ(seed->type, ParamValueType::Int);
    const auto* seed_default = std::get_if<std::int64_t>(&seed->default_value);
    ASSERT_NE(seed_default, nullptr);
    EXPECT_EQ(*seed_default, 0);
    EXPECT_FALSE(seed->animatable);

    const auto color = std::find_if(params.begin(), params.end(),
                                    [](const ParamDescriptor& param) {
                                        return param.id == "color";
                                    });
    ASSERT_NE(color, params.end());
    EXPECT_EQ(color->type, ParamValueType::String);
    EXPECT_EQ(std::get<std::string>(color->default_value), "#fff4c2");
    EXPECT_FALSE(color->animatable);
}

TEST(AlgorithmCapabilityTest, GpuOnlyEffectsReportUnsupportedOnCpuBackend) {
    const FrameData input = solid_frame({4, 4}, 20, 40, 60);
    for (const EffectType type :
         {EffectType::Rotate, EffectType::Grayscale, EffectType::Starlight}) {
        CPUImageEffectBackend backend(type);
        ImageEffectRequest request;
        request.input = &input;
        request.output_desc = input.desc;
        request.timeline_frame = 0;
        request.effect.type = type;
        FrameData output;
        const base::Status status = backend.apply(request, output);
        EXPECT_FALSE(status.ok());
        EXPECT_EQ(status.code(), base::ErrorCode::kNotSupported);
    }
}

TEST(AlgorithmCapabilityTest, MotionTrackNodeRunsAnalysisNode) {
    // No media: the node should fail cleanly rather than emit fake data.
    const NodeId id = generate_uuid_v7();
    MotionTrackNode node(id, "/tmp/rookie_nle_missing_video.mp4", FrameRange{0, 2});
    OperationContext context;
    const base::Status status = node.execute(context);
    EXPECT_FALSE(status.ok());

    const std::filesystem::path clip_path =
        std::filesystem::temp_directory_path() /
        ("rookie_nle_analysis_" + generate_uuid_v7().to_string() + ".mp4");
    VideoEncodeOptions options;
    options.resolution = {16, 16};
    options.frame_rate = Rational{30, 1};
    options.codec = "mpeg4";
    options.bitrate = 400000;
    auto encoder = VideoEncoder::open(clip_path, options);
    ASSERT_TRUE(encoder.ok()) << encoder.status().message();
    for (FrameNumber frame = 0; frame < 3; ++frame) {
        FrameData data = solid_frame({16, 16}, static_cast<std::uint8_t>(20 + frame * 40),
                                     static_cast<std::uint8_t>(40 + frame * 30), 80, frame);
        ASSERT_TRUE(encoder.value().write_frame(data).ok());
    }
    ASSERT_TRUE(encoder.value().finish().ok());

    MotionTrackNode real_node(generate_uuid_v7(), clip_path, FrameRange{0, 3});
    OperationContext real_context;
    const base::Status real_status = real_node.execute(real_context);
    ASSERT_TRUE(real_status.ok()) << real_status.message();
    ASSERT_TRUE(real_context.outputs.contains("track"));
    const auto& track = std::any_cast<const TrackData&>(real_context.outputs.at("track"));
    EXPECT_EQ(track.samples.size(), 3U);
    std::error_code error;
    std::filesystem::remove(clip_path, error);
}

}  // namespace
}  // namespace rookie::nle
