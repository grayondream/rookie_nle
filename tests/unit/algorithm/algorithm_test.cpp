#include <gtest/gtest.h>

#include <algorithm>
#include <any>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "algorithm/algorithm_registry.h"
#include "algorithm/compositor.h"
#include "algorithm/gpu/rhi_gpu_runtime.h"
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
                      FrameNumber source_frame = 0, std::uint8_t alpha = 255) {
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
        frame.bytes[index + 3] = alpha;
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

class ScopedEnvironmentVariable {
public:
    explicit ScopedEnvironmentVariable(const char* name) : name_(name) {
        const char* current = std::getenv(name_);
        if (current != nullptr) {
            saved_ = std::string(current);
        }
    }
    ~ScopedEnvironmentVariable() { (void)restore(); }
    ScopedEnvironmentVariable(const ScopedEnvironmentVariable&) = delete;
    ScopedEnvironmentVariable& operator=(const ScopedEnvironmentVariable&) = delete;

    [[nodiscard]] bool set(const char* value) const {
        return setenv(name_, value, 1) == 0;
    }

    [[nodiscard]] bool restore() {
        if (restored_) {
            return true;
        }
        restored_ = true;
        if (saved_.has_value()) {
            return setenv(name_, saved_->c_str(), 1) == 0;
        }
        return unsetenv(name_) == 0;
    }

private:
    const char* name_;
    std::optional<std::string> saved_;
    bool restored_{false};
};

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
    if (!gpu_runtime_available()) {
        GTEST_SKIP() << "GPU runtime is unavailable";
    }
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

base::Result<FrameData> apply_gpu_effect(EffectType type, const FrameData& input,
                                         const ParamSet& params = {},
                                         FrameNumber timeline_frame = 0) {
    auto created = ImageEffect::create(type);
    if (!created.ok()) {
        return created.status();
    }
    EXPECT_EQ(created.value().backend_kind(), AlgorithmBackendKind::GPU);
    Effect effect;
    effect.id = generate_uuid_v7();
    effect.type = type;
    effect.params = params;
    ImageEffectRequest request;
    request.input = &input;
    request.output_desc = input.desc;
    request.effect = effect;
    request.timeline_frame = timeline_frame;
    FrameData output;
    const base::Status status = created.value().apply(request, output);
    if (!status.ok()) {
        return status;
    }
    return output;
}

std::uint8_t pixel_channel(const FrameData& frame, int width, int x, int y, int channel) {
    const std::size_t index =
        (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
         static_cast<std::size_t>(x)) *
            4 +
        static_cast<std::size_t>(channel);
    return frame.bytes.at(index);
}

FrameData quad_frame() {
    FrameData frame;
    frame.desc = PortDesc{MediaType::Video, PixelFormat::RGBA8Unorm, Resolution{2, 2},
                          Timebase{Rational{30, 1}}};
    frame.bytes.assign(2U * 2U * 4U, 0);
    const auto set_pixel = [&frame](int x, int y, std::uint8_t r, std::uint8_t g,
                                    std::uint8_t b) {
        const std::size_t index = (static_cast<std::size_t>(y) * 2U +
                                   static_cast<std::size_t>(x)) *
                                  4U;
        frame.bytes[index] = r;
        frame.bytes[index + 1] = g;
        frame.bytes[index + 2] = b;
        frame.bytes[index + 3] = 255;
    };
    set_pixel(0, 0, 10, 0, 0);
    set_pixel(1, 0, 0, 20, 0);
    set_pixel(0, 1, 0, 0, 30);
    set_pixel(1, 1, 40, 40, 0);
    return frame;
}

TEST(AlgorithmCapabilityTest, ResolvesGpuShaderInCandidateDirectories) {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() /
        ("rookie_nle_shader_paths_" + generate_uuid_v7().to_string());
    const std::filesystem::path first = root / "first";
    const std::filesystem::path second = root / "second";
    std::filesystem::create_directories(first);
    std::filesystem::create_directories(second);
    {
        std::ofstream stream(first / "probe.hlsl");
        stream << "// probe\n";
    }
    auto found = resolve_gpu_shader_in_directories(
        "probe.hlsl", {first.string(), (root / "missing").string(), second.string()});
    ASSERT_TRUE(found.ok()) << found.status().message();
    EXPECT_EQ(std::filesystem::path(found.value()),
              std::filesystem::absolute(first / "probe.hlsl").lexically_normal());

    auto missing = resolve_gpu_shader_in_directories("absent.hlsl",
                                                     {first.string(), second.string()});
    ASSERT_FALSE(missing.ok());
    EXPECT_EQ(missing.status().code(), base::ErrorCode::kNotFound);
    const std::string message = missing.status().message();
    const std::string first_tried = (first / "absent.hlsl").string();
    const std::string second_tried = (second / "absent.hlsl").string();
    EXPECT_NE(message.find(first_tried), std::string::npos);
    EXPECT_NE(message.find(second_tried), std::string::npos);
    EXPECT_LT(message.find(first_tried), message.find(second_tried));

    const auto empty_name = resolve_gpu_shader_in_directories("", {first.string()});
    ASSERT_FALSE(empty_name.ok());
    EXPECT_EQ(empty_name.status().code(), base::ErrorCode::kInvalidArgument);

    ScopedEnvironmentVariable shader_env("ROOKIE_NLE_SHADER_DIR");
    ASSERT_TRUE(shader_env.set(first.string().c_str()));
    auto env_found = resolve_gpu_shader_path("probe.hlsl");
    ASSERT_TRUE(env_found.ok()) << env_found.status().message();
    EXPECT_EQ(std::filesystem::path(env_found.value()),
              std::filesystem::absolute(first / "probe.hlsl").lexically_normal());
    auto env_missing = resolve_gpu_shader_path("absent.hlsl");
    ASSERT_FALSE(env_missing.ok());
    EXPECT_EQ(env_missing.status().code(), base::ErrorCode::kNotFound);
    ASSERT_TRUE(shader_env.restore());

    std::error_code error;
    std::filesystem::remove_all(root, error);
}

TEST(AlgorithmCapabilityTest, ForcedGpuImageEffectsRejectCpuFallback) {
    ScopedEnvironmentVariable gpu_env("ROOKIE_NLE_DISABLE_GPU");
    ASSERT_TRUE(gpu_env.set("1"));

    const auto grayscale = ImageEffect::create(EffectType::Grayscale);
    EXPECT_FALSE(grayscale.ok());
    if (!grayscale.ok()) {
        EXPECT_EQ(grayscale.status().code(), base::ErrorCode::kNotSupported);
    }
    const auto brightness = ImageEffect::create(EffectType::Brightness);
    EXPECT_FALSE(brightness.ok());
    if (!brightness.ok()) {
        EXPECT_EQ(brightness.status().code(), base::ErrorCode::kNotSupported);
    }
    EXPECT_FALSE(has_image_effect_backend(EffectType::Grayscale));
    EXPECT_FALSE(has_image_effect_backend(EffectType::Grayscale, AlgorithmBackendKind::GPU));
    EXPECT_FALSE(has_image_effect_backend(EffectType::Grayscale, AlgorithmBackendKind::CPU));
    EXPECT_FALSE(has_image_effect_backend(EffectType::Brightness));
    EXPECT_TRUE(has_image_effect_backend(EffectType::Brightness, AlgorithmBackendKind::CPU));

    for (const EffectDescriptor& descriptor : effect_catalog()) {
        if (descriptor.type == EffectType::Grayscale ||
            descriptor.type == EffectType::Scale ||
            descriptor.type == EffectType::Rotate ||
            descriptor.type == EffectType::Starlight ||
            descriptor.type == EffectType::ColorConvert) {
            EXPECT_FALSE(descriptor.available);
        }
    }

    auto cpu_brightness = ImageEffect::create(EffectType::Brightness, AlgorithmBackendKind::CPU);
    ASSERT_TRUE(cpu_brightness.ok()) << cpu_brightness.status().message();
    EXPECT_EQ(cpu_brightness.value().backend_kind(), AlgorithmBackendKind::CPU);
    for (const EffectType type :
         {EffectType::Scale, EffectType::Rotate, EffectType::Grayscale,
          EffectType::Starlight, EffectType::ColorConvert}) {
        auto cpu_effect = ImageEffect::create(type, AlgorithmBackendKind::CPU);
        EXPECT_FALSE(cpu_effect.ok()) << static_cast<int>(type);
        if (!cpu_effect.ok()) {
            EXPECT_EQ(cpu_effect.status().code(), base::ErrorCode::kNotSupported);
        }
    }

    ASSERT_TRUE(gpu_env.restore());
    if (!gpu_runtime_available()) {
        GTEST_SKIP() << "GPU runtime is unavailable";
    }
    auto restored = ImageEffect::create(EffectType::Brightness);
    ASSERT_TRUE(restored.ok()) << restored.status().message();
    EXPECT_EQ(restored.value().backend_kind(), AlgorithmBackendKind::GPU);
    EXPECT_TRUE(has_image_effect_backend(EffectType::Grayscale));
    EXPECT_TRUE(has_image_effect_backend(EffectType::Starlight, AlgorithmBackendKind::GPU));
    for (const EffectDescriptor& descriptor : effect_catalog()) {
        if (descriptor.type == EffectType::Grayscale ||
            descriptor.type == EffectType::Scale ||
            descriptor.type == EffectType::Rotate ||
            descriptor.type == EffectType::Starlight) {
            EXPECT_TRUE(descriptor.available);
        }
    }

    ScopedEnvironmentVariable shader_env("ROOKIE_NLE_SHADER_DIR");
    ASSERT_TRUE(shader_env.set("/nonexistent/rookie_nle_task2_shaders"));
    EXPECT_FALSE(has_image_effect_backend(EffectType::Grayscale));
    EXPECT_FALSE(has_image_effect_backend(EffectType::Grayscale,
                                          AlgorithmBackendKind::GPU));
    const auto missing_shader = ImageEffect::create(EffectType::Brightness);
    ASSERT_FALSE(missing_shader.ok());
    EXPECT_EQ(missing_shader.status().code(), base::ErrorCode::kNotSupported);
    const auto missing_shader_gpu =
        ImageEffect::create(EffectType::Grayscale, AlgorithmBackendKind::GPU);
    ASSERT_FALSE(missing_shader_gpu.ok());
    EXPECT_EQ(missing_shader_gpu.status().code(), base::ErrorCode::kNotSupported);
    ASSERT_TRUE(shader_env.restore());
    EXPECT_TRUE(has_image_effect_backend(EffectType::Grayscale));
    const auto restored_after_shader = ImageEffect::create(EffectType::Brightness);
    ASSERT_TRUE(restored_after_shader.ok());
    EXPECT_EQ(restored_after_shader.value().backend_kind(), AlgorithmBackendKind::GPU);
}

TEST(AlgorithmCapabilityTest, GpuImageEffectsProduceExpectedPixels) {
    if (!gpu_runtime_available()) {
        GTEST_SKIP() << "GPU runtime is unavailable";
    }
    for (const EffectType type :
         {EffectType::Brightness, EffectType::Contrast, EffectType::Saturation,
          EffectType::Invert, EffectType::Blur, EffectType::Scale,
          EffectType::Rotate, EffectType::Grayscale, EffectType::Starlight,
          EffectType::ColorConvert}) {
        auto created = ImageEffect::create(type);
        ASSERT_TRUE(created.ok()) << created.status().message() << " type "
                                  << static_cast<int>(type);
        EXPECT_EQ(created.value().backend_kind(), AlgorithmBackendKind::GPU);
    }

    const FrameData gray_source = solid_frame({4, 4}, 200, 100, 50);
    auto gray = apply_gpu_effect(EffectType::Grayscale, gray_source);
    ASSERT_TRUE(gray.ok()) << gray.status().message();
    ASSERT_EQ(gray.value().bytes.size(), 4U * 4U * 4U);
    EXPECT_EQ(gray.value().desc, gray_source.desc);
    for (std::size_t index = 0; index < gray.value().bytes.size(); index += 4) {
        EXPECT_EQ(gray.value().bytes[index], 124U);
        EXPECT_EQ(gray.value().bytes[index + 1], 124U);
        EXPECT_EQ(gray.value().bytes[index + 2], 124U);
        EXPECT_EQ(gray.value().bytes[index + 3], 255U);
    }
    ParamSet half_amount;
    half_amount.set("amount", 0.5F);
    auto gray_half = apply_gpu_effect(EffectType::Grayscale, gray_source, half_amount);
    ASSERT_TRUE(gray_half.ok()) << gray_half.status().message();
    EXPECT_EQ(gray_half.value().bytes[0], 162U);
    EXPECT_EQ(gray_half.value().bytes[1], 112U);
    EXPECT_EQ(gray_half.value().bytes[2], 87U);

    ParamSet gray_keys;
    KeyframeTrack amount_track;
    amount_track.keys = {{0, 0.0F, InterpType::Linear}, {10, 1.0F, InterpType::Linear}};
    gray_keys.set_track("amount", amount_track);
    auto keyed_gray = apply_gpu_effect(EffectType::Grayscale, gray_source, gray_keys, 5);
    ASSERT_TRUE(keyed_gray.ok()) << keyed_gray.status().message();
    EXPECT_EQ(keyed_gray.value().bytes[0], 162U);
    EXPECT_EQ(keyed_gray.value().bytes[1], 112U);
    EXPECT_EQ(keyed_gray.value().bytes[2], 87U);

    const FrameData invert_source = solid_frame({4, 4}, 10, 20, 30);
    auto inverted = apply_gpu_effect(EffectType::Invert, invert_source);
    ASSERT_TRUE(inverted.ok()) << inverted.status().message();
    EXPECT_EQ(inverted.value().bytes[0], 245U);
    EXPECT_EQ(inverted.value().bytes[1], 235U);
    EXPECT_EQ(inverted.value().bytes[2], 225U);
    EXPECT_EQ(inverted.value().bytes[3], 255U);

    const FrameData color_source = solid_frame({4, 4}, 100, 150, 250);
    ParamSet bright_params;
    bright_params.set("brightness", 0.5F);
    auto bright = apply_gpu_effect(EffectType::Brightness, color_source, bright_params);
    ASSERT_TRUE(bright.ok()) << bright.status().message();
    EXPECT_EQ(bright.value().bytes[0], 227U);
    EXPECT_EQ(bright.value().bytes[1], 255U);
    EXPECT_EQ(bright.value().bytes[2], 255U);

    ParamSet contrast_params;
    contrast_params.set("contrast", 1.5F);
    auto contrasted = apply_gpu_effect(EffectType::Contrast, color_source, contrast_params);
    ASSERT_TRUE(contrasted.ok()) << contrasted.status().message();
    EXPECT_EQ(contrasted.value().bytes[0], 86U);
    EXPECT_EQ(contrasted.value().bytes[1], 161U);
    EXPECT_EQ(contrasted.value().bytes[2], 255U);

    const FrameData saturation_source = solid_frame({4, 4}, 100, 150, 200);
    ParamSet desaturate;
    desaturate.set("saturation", 0.0F);
    auto desaturated =
        apply_gpu_effect(EffectType::Saturation, saturation_source, desaturate);
    ASSERT_TRUE(desaturated.ok()) << desaturated.status().message();
    EXPECT_EQ(desaturated.value().bytes[0], 140U);
    EXPECT_EQ(desaturated.value().bytes[1], 140U);
    EXPECT_EQ(desaturated.value().bytes[2], 140U);
    ParamSet oversaturate;
    oversaturate.set("saturation", 2.0F);
    auto oversaturated =
        apply_gpu_effect(EffectType::Saturation, saturation_source, oversaturate);
    ASSERT_TRUE(oversaturated.ok()) << oversaturated.status().message();
    EXPECT_EQ(oversaturated.value().bytes[0], 59U);
    EXPECT_EQ(oversaturated.value().bytes[1], 159U);
    EXPECT_EQ(oversaturated.value().bytes[2], 255U);

    FrameData impulse = solid_frame({3, 3}, 0, 0, 0);
    impulse.bytes[(1U * 3U + 1U) * 4U] = 100;
    auto blurred = apply_gpu_effect(EffectType::Blur, impulse);
    ASSERT_TRUE(blurred.ok()) << blurred.status().message();
    for (std::size_t index = 0; index < blurred.value().bytes.size(); index += 4) {
        EXPECT_EQ(blurred.value().bytes[index], 11U);
        EXPECT_EQ(blurred.value().bytes[index + 1], 0U);
        EXPECT_EQ(blurred.value().bytes[index + 2], 0U);
        EXPECT_EQ(blurred.value().bytes[index + 3], 255U);
    }

    const FrameData scale_source = solid_frame({4, 4}, 200, 100, 50);
    auto identity_scale = apply_gpu_effect(EffectType::Scale, scale_source);
    ASSERT_TRUE(identity_scale.ok()) << identity_scale.status().message();
    EXPECT_EQ(identity_scale.value().bytes, scale_source.bytes);

    ParamSet shrink;
    shrink.set("scale_x", 0.5F);
    shrink.set("scale_y", 0.5F);
    shrink.set("center_x", 0.5F);
    shrink.set("center_y", 0.5F);
    auto shrunk = apply_gpu_effect(EffectType::Scale, scale_source, shrink);
    ASSERT_TRUE(shrunk.ok()) << shrunk.status().message();
    for (const auto& [x, y] : {std::pair<int, int>{0, 0}, {3, 0}, {0, 3}, {3, 3}}) {
        EXPECT_EQ(pixel_channel(shrunk.value(), 4, x, y, 0), 0U) << x << "," << y;
        EXPECT_EQ(pixel_channel(shrunk.value(), 4, x, y, 3), 0U) << x << "," << y;
    }
    EXPECT_EQ(pixel_channel(shrunk.value(), 4, 2, 2, 0), 200U);
    EXPECT_EQ(pixel_channel(shrunk.value(), 4, 2, 2, 3), 255U);
    EXPECT_EQ(pixel_channel(shrunk.value(), 4, 1, 1, 0), 200U);
    EXPECT_EQ(pixel_channel(shrunk.value(), 4, 1, 1, 3), 255U);

    ParamSet grow;
    grow.set("scale_x", 2.0F);
    grow.set("scale_y", 2.0F);
    grow.set("center_x", 0.5F);
    grow.set("center_y", 0.5F);
    auto grown = apply_gpu_effect(EffectType::Scale, scale_source, grow);
    ASSERT_TRUE(grown.ok()) << grown.status().message();
    for (std::size_t index = 0; index < grown.value().bytes.size(); index += 4) {
        EXPECT_EQ(grown.value().bytes[index], 200U);
        EXPECT_EQ(grown.value().bytes[index + 3], 255U);
    }

    const FrameData quad = quad_frame();
    ParamSet rotate_right;
    rotate_right.set("angle", 90.0F);
    auto rotated = apply_gpu_effect(EffectType::Rotate, quad, rotate_right);
    ASSERT_TRUE(rotated.ok()) << rotated.status().message();
    EXPECT_EQ(pixel_channel(rotated.value(), 2, 0, 0, 2), 30U);
    EXPECT_EQ(pixel_channel(rotated.value(), 2, 1, 0, 0), 10U);
    EXPECT_EQ(pixel_channel(rotated.value(), 2, 0, 1, 0), 40U);
    EXPECT_EQ(pixel_channel(rotated.value(), 2, 1, 1, 1), 20U);
    for (int y = 0; y < 2; ++y) {
        for (int x = 0; x < 2; ++x) {
            EXPECT_EQ(pixel_channel(rotated.value(), 2, x, y, 3), 255U) << x << "," << y;
        }
    }
    ParamSet rotate_left;
    rotate_left.set("angle", -90.0F);
    auto rotated_left = apply_gpu_effect(EffectType::Rotate, quad, rotate_left);
    ASSERT_TRUE(rotated_left.ok()) << rotated_left.status().message();
    EXPECT_EQ(pixel_channel(rotated_left.value(), 2, 0, 0, 1), 20U);
    EXPECT_EQ(pixel_channel(rotated_left.value(), 2, 1, 0, 0), 40U);
    EXPECT_EQ(pixel_channel(rotated_left.value(), 2, 0, 1, 0), 10U);
    EXPECT_EQ(pixel_channel(rotated_left.value(), 2, 1, 1, 2), 30U);

    const FrameData star_source = solid_frame({32, 32}, 0, 0, 0, 0, 77);
    ParamSet star_params;
    star_params.set("density", 0.8F);
    star_params.set("size", 0.1F);
    star_params.set("intensity", 1.5F);
    star_params.set("twinkle_speed", 2.0F);
    star_params.set("color", std::string("#fff4c2"));
    star_params.set("seed", std::int64_t{7});
    auto stars = apply_gpu_effect(EffectType::Starlight, star_source, star_params, 0);
    ASSERT_TRUE(stars.ok()) << stars.status().message();
    ASSERT_EQ(stars.value().bytes.size(), star_source.bytes.size());
    std::size_t changed_pixels = 0;
    for (std::size_t index = 0; index < stars.value().bytes.size(); index += 4) {
        EXPECT_EQ(stars.value().bytes[index + 3], 77U);
        if (stars.value().bytes[index] != 0 || stars.value().bytes[index + 1] != 0 ||
            stars.value().bytes[index + 2] != 0) {
            ++changed_pixels;
        }
    }
    EXPECT_GT(changed_pixels, 0U);
    auto stars_again = apply_gpu_effect(EffectType::Starlight, star_source, star_params, 0);
    ASSERT_TRUE(stars_again.ok());
    EXPECT_EQ(stars_again.value().bytes, stars.value().bytes);
    ParamSet other_seed = star_params;
    other_seed.set("seed", std::int64_t{8});
    auto seeded = apply_gpu_effect(EffectType::Starlight, star_source, other_seed, 0);
    ASSERT_TRUE(seeded.ok());
    EXPECT_NE(seeded.value().bytes, stars.value().bytes);
    auto next_frame = apply_gpu_effect(EffectType::Starlight, star_source, star_params, 1);
    ASSERT_TRUE(next_frame.ok());
    EXPECT_NE(next_frame.value().bytes, stars.value().bytes);
    ParamSet static_twinkle = star_params;
    static_twinkle.set("twinkle_speed", 0.0F);
    auto still_zero = apply_gpu_effect(EffectType::Starlight, star_source, static_twinkle, 0);
    auto still_later = apply_gpu_effect(EffectType::Starlight, star_source, static_twinkle, 5);
    ASSERT_TRUE(still_zero.ok());
    ASSERT_TRUE(still_later.ok());
    EXPECT_EQ(still_later.value().bytes, still_zero.value().bytes);

    ParamSet star_off = star_params;
    star_off.set("intensity", 0.0F);
    auto off = apply_gpu_effect(EffectType::Starlight, star_source, star_off, 3);
    ASSERT_TRUE(off.ok()) << off.status().message();
    EXPECT_EQ(off.value().bytes, star_source.bytes);

    ParamSet bad_color;
    bad_color.set("color", std::string("#zzzzzz"));
    auto bad = apply_gpu_effect(EffectType::Starlight, star_source, bad_color);
    EXPECT_FALSE(bad.ok());
    if (!bad.ok()) {
        EXPECT_EQ(bad.status().code(), base::ErrorCode::kInvalidArgument);
    }
    FrameData wrong_format = star_source;
    wrong_format.desc.format = PixelFormat::YUV420P;
    auto unsupported = apply_gpu_effect(EffectType::Grayscale, wrong_format);
    EXPECT_FALSE(unsupported.ok());
    if (!unsupported.ok()) {
        EXPECT_EQ(unsupported.status().code(), base::ErrorCode::kNotSupported);
    }
    FrameData short_frame = star_source;
    short_frame.bytes.resize(3);
    auto incomplete = apply_gpu_effect(EffectType::Grayscale, short_frame);
    EXPECT_FALSE(incomplete.ok());
    if (!incomplete.ok()) {
        EXPECT_EQ(incomplete.status().code(), base::ErrorCode::kInvalidArgument);
    }
}

TEST(AlgorithmCapabilityTest, ForcedGpuCompositorTransitionSticker) {
    ScopedEnvironmentVariable gpu_env("ROOKIE_NLE_DISABLE_GPU");
    ASSERT_TRUE(gpu_env.set("1"));

    const auto blocked_compositor = Compositor::create();
    ASSERT_FALSE(blocked_compositor.ok());
    EXPECT_EQ(blocked_compositor.status().code(), base::ErrorCode::kNotSupported);
    const auto blocked_compositor_gpu = Compositor::create(AlgorithmBackendKind::GPU);
    ASSERT_FALSE(blocked_compositor_gpu.ok());
    EXPECT_EQ(blocked_compositor_gpu.status().code(), base::ErrorCode::kNotSupported);
    const auto blocked_transition = TransitionRenderer::create();
    ASSERT_FALSE(blocked_transition.ok());
    EXPECT_EQ(blocked_transition.status().code(), base::ErrorCode::kNotSupported);
    const auto blocked_transition_gpu =
        TransitionRenderer::create(AlgorithmBackendKind::GPU);
    ASSERT_FALSE(blocked_transition_gpu.ok());
    EXPECT_EQ(blocked_transition_gpu.status().code(), base::ErrorCode::kNotSupported);
    const auto blocked_sticker = StickerRenderer::create();
    ASSERT_FALSE(blocked_sticker.ok());
    EXPECT_EQ(blocked_sticker.status().code(), base::ErrorCode::kNotSupported);
    const auto blocked_sticker_gpu = StickerRenderer::create(AlgorithmBackendKind::GPU);
    ASSERT_FALSE(blocked_sticker_gpu.ok());
    EXPECT_EQ(blocked_sticker_gpu.status().code(), base::ErrorCode::kNotSupported);

    const auto cpu_compositor = Compositor::create(AlgorithmBackendKind::CPU);
    ASSERT_TRUE(cpu_compositor.ok()) << cpu_compositor.status().message();
    EXPECT_EQ(cpu_compositor.value().backend_kind(), AlgorithmBackendKind::CPU);
    const auto cpu_transition =
        TransitionRenderer::create(AlgorithmBackendKind::CPU);
    ASSERT_TRUE(cpu_transition.ok()) << cpu_transition.status().message();
    EXPECT_EQ(cpu_transition.value().backend_kind(), AlgorithmBackendKind::CPU);
    const auto cpu_sticker = StickerRenderer::create(AlgorithmBackendKind::CPU);
    ASSERT_TRUE(cpu_sticker.ok()) << cpu_sticker.status().message();
    EXPECT_EQ(cpu_sticker.value().backend_kind(), AlgorithmBackendKind::CPU);

    EXPECT_FALSE(has_compositor_backend());
    EXPECT_FALSE(has_compositor_backend(AlgorithmBackendKind::GPU));
    EXPECT_TRUE(has_compositor_backend(AlgorithmBackendKind::CPU));
    EXPECT_FALSE(has_transition_renderer_backend());
    EXPECT_FALSE(has_transition_renderer_backend(AlgorithmBackendKind::GPU));
    EXPECT_TRUE(has_transition_renderer_backend(AlgorithmBackendKind::CPU));
    EXPECT_FALSE(has_sticker_renderer_backend());
    EXPECT_FALSE(has_sticker_renderer_backend(AlgorithmBackendKind::GPU));
    EXPECT_TRUE(has_sticker_renderer_backend(AlgorithmBackendKind::CPU));
    for (const TransitionDescriptor& descriptor : transition_catalog()) {
        EXPECT_FALSE(descriptor.available);
    }
    for (const EffectDescriptor& descriptor : effect_catalog()) {
        if (descriptor.type == EffectType::Sticker) {
            EXPECT_FALSE(descriptor.available);
        }
    }

    ASSERT_TRUE(gpu_env.restore());
    if (!gpu_runtime_available()) {
        GTEST_SKIP() << "GPU runtime is unavailable";
    }

    auto gpu_compositor = Compositor::create();
    ASSERT_TRUE(gpu_compositor.ok()) << gpu_compositor.status().message();
    EXPECT_EQ(gpu_compositor.value().backend_kind(), AlgorithmBackendKind::GPU);
    auto gpu_transition = TransitionRenderer::create();
    ASSERT_TRUE(gpu_transition.ok()) << gpu_transition.status().message();
    EXPECT_EQ(gpu_transition.value().backend_kind(), AlgorithmBackendKind::GPU);
    auto gpu_sticker = StickerRenderer::create();
    ASSERT_TRUE(gpu_sticker.ok()) << gpu_sticker.status().message();
    EXPECT_EQ(gpu_sticker.value().backend_kind(), AlgorithmBackendKind::GPU);
    EXPECT_TRUE(has_compositor_backend());
    EXPECT_TRUE(has_compositor_backend(AlgorithmBackendKind::GPU));
    EXPECT_TRUE(has_compositor_backend(AlgorithmBackendKind::CPU));
    EXPECT_TRUE(has_transition_renderer_backend());
    EXPECT_TRUE(has_transition_renderer_backend(AlgorithmBackendKind::GPU));
    EXPECT_TRUE(has_transition_renderer_backend(AlgorithmBackendKind::CPU));
    EXPECT_TRUE(has_sticker_renderer_backend());
    EXPECT_TRUE(has_sticker_renderer_backend(AlgorithmBackendKind::GPU));
    EXPECT_TRUE(has_sticker_renderer_backend(AlgorithmBackendKind::CPU));
    for (const TransitionDescriptor& descriptor : transition_catalog()) {
        if (descriptor.kind != TransKind::Custom) {
            EXPECT_TRUE(descriptor.available);
        }
    }

    auto cpu_compositor_ref = Compositor::create(AlgorithmBackendKind::CPU);
    ASSERT_TRUE(cpu_compositor_ref.ok());
    auto cpu_transition_ref = TransitionRenderer::create(AlgorithmBackendKind::CPU);
    ASSERT_TRUE(cpu_transition_ref.ok());
    auto cpu_sticker_ref = StickerRenderer::create(AlgorithmBackendKind::CPU);
    ASSERT_TRUE(cpu_sticker_ref.ok());

    FrameData bottom = solid_frame({4, 4}, 10, 20, 30);
    bottom.source_frame = 2;
    FrameData top = solid_frame({4, 4}, 200, 100, 50);
    top.source_frame = 7;
    FrameData semi = solid_frame({4, 4}, 200, 100, 50, 0, 128);
    FrameData transparent_top = top;
    transparent_top.transparent = true;
    FrameData empty_layer = solid_frame({4, 4}, 255, 255, 255, 0, 255);
    empty_layer.transparent = true;
    const PortDesc out_desc = bottom.desc;

    auto expect_composite_matches =
        [&](const std::vector<CompositorLayer>& layers) -> FrameData {
        CompositorRequest request;
        request.output_desc = out_desc;
        request.layers = layers;
        FrameData gpu_out;
        FrameData cpu_out;
        const base::Status cpu_status =
            cpu_compositor_ref.value().composite(request, cpu_out);
        if (!cpu_status.ok()) {
            ADD_FAILURE() << cpu_status.message();
            return FrameData{};
        }
        const base::Status gpu_status =
            gpu_compositor.value().composite(request, gpu_out);
        if (!gpu_status.ok()) {
            ADD_FAILURE() << gpu_status.message();
            return FrameData{};
        }
        EXPECT_EQ(gpu_out.desc, out_desc);
        EXPECT_EQ(gpu_out.desc, cpu_out.desc);
        EXPECT_EQ(gpu_out.bytes, cpu_out.bytes);
        EXPECT_EQ(gpu_out.transparent, cpu_out.transparent);
        EXPECT_EQ(gpu_out.source_frame, cpu_out.source_frame);
        return gpu_out;
    };

    const FrameData empty_out = expect_composite_matches({});
    EXPECT_TRUE(empty_out.transparent);
    ASSERT_EQ(empty_out.bytes.size(), 4U * 4U * 4U);
    EXPECT_TRUE(std::all_of(empty_out.bytes.begin(), empty_out.bytes.end(),
                            [](std::uint8_t byte) { return byte == 0; }));
    const FrameData null_out =
        expect_composite_matches({CompositorLayer{nullptr, 1.0F}});
    EXPECT_EQ(null_out.bytes, empty_out.bytes);
    EXPECT_TRUE(null_out.transparent);

    const FrameData single_out =
        expect_composite_matches({CompositorLayer{&top, 1.0F}});
    EXPECT_EQ(single_out.bytes, top.bytes);
    const FrameData scaled_out =
        expect_composite_matches({CompositorLayer{&top, 0.5F}});
    EXPECT_EQ(scaled_out.bytes[0], 100U);
    EXPECT_EQ(scaled_out.bytes[1], 50U);
    EXPECT_EQ(scaled_out.bytes[2], 25U);
    EXPECT_EQ(scaled_out.bytes[3], 127U);
    EXPECT_FALSE(scaled_out.transparent);

    const FrameData flagged_top_out =
        expect_composite_matches({CompositorLayer{&transparent_top, 1.0F}});
    EXPECT_EQ(flagged_top_out.bytes, top.bytes);
    EXPECT_TRUE(flagged_top_out.transparent);
    const FrameData flagged_black_out =
        expect_composite_matches({CompositorLayer{&transparent_top, 0.5F}});
    EXPECT_EQ(flagged_black_out.bytes, empty_out.bytes);
    EXPECT_TRUE(flagged_black_out.transparent);

    const FrameData normal_out = expect_composite_matches(
        {CompositorLayer{&bottom, 1.0F}, CompositorLayer{&top, 0.5F}});
    EXPECT_EQ(normal_out.bytes[0], 105U);
    EXPECT_EQ(normal_out.bytes[1], 60U);
    EXPECT_EQ(normal_out.bytes[2], 40U);
    EXPECT_EQ(normal_out.bytes[3], 255U);
    EXPECT_FALSE(normal_out.transparent);
    expect_composite_matches(
        {CompositorLayer{&bottom, 1.0F}, CompositorLayer{&top, 1.0F}});
    expect_composite_matches(
        {CompositorLayer{&bottom, 1.0F}, CompositorLayer{&semi, 1.0F}});
    expect_composite_matches({CompositorLayer{&bottom, 1.0F},
                              CompositorLayer{&transparent_top, 0.5F}});
    expect_composite_matches({CompositorLayer{&transparent_top, 1.0F},
                              CompositorLayer{&top, 1.0F}});
    expect_composite_matches({CompositorLayer{&transparent_top, 0.5F},
                              CompositorLayer{&top, 0.5F}});
    expect_composite_matches({CompositorLayer{&transparent_top, 0.5F},
                              CompositorLayer{&top, 1.0F}});
    expect_composite_matches({CompositorLayer{&empty_layer, 1.0F},
                              CompositorLayer{&bottom, 0.75F}});
    expect_composite_matches({CompositorLayer{&bottom, 0.5F},
                              CompositorLayer{&semi, 0.75F}});

    FrameData previous = solid_frame({4, 4}, 200, 100, 50, 3);
    FrameData next = solid_frame({4, 4}, 40, 20, 10, 9);
    auto expect_transition_matches = [&](TransKind kind, float progress,
                                         const FrameData& prev_frame,
                                         const FrameData& next_frame) -> FrameData {
        TransitionRequest request;
        request.previous = &prev_frame;
        request.next = &next_frame;
        request.kind = kind;
        request.progress = progress;
        FrameData gpu_out;
        FrameData cpu_out;
        const base::Status cpu_status =
            cpu_transition_ref.value().render(request, cpu_out);
        if (!cpu_status.ok()) {
            ADD_FAILURE() << cpu_status.message();
            return FrameData{};
        }
        const base::Status gpu_status =
            gpu_transition.value().render(request, gpu_out);
        if (!gpu_status.ok()) {
            ADD_FAILURE() << gpu_status.message();
            return FrameData{};
        }
        EXPECT_EQ(gpu_out.desc, cpu_out.desc);
        EXPECT_EQ(gpu_out.bytes, cpu_out.bytes);
        EXPECT_EQ(gpu_out.transparent, cpu_out.transparent);
        EXPECT_EQ(gpu_out.source_frame, cpu_out.source_frame);
        return gpu_out;
    };

    expect_transition_matches(TransKind::CrossDissolve, 0.0F, previous, next);
    expect_transition_matches(TransKind::CrossDissolve, 1.0F, previous, next);
    expect_transition_matches(TransKind::CrossDissolve, -1.0F, previous, next);
    expect_transition_matches(TransKind::CrossDissolve, 2.0F, previous, next);
    expect_transition_matches(TransKind::CrossDissolve, 0.25F, previous, next);
    expect_transition_matches(TransKind::Custom, 0.25F, previous, next);
    const FrameData wipe_out =
        expect_transition_matches(TransKind::Wipe, 0.5F, previous, next);
    EXPECT_EQ(pixel_channel(wipe_out, 4, 0, 0, 0), 40U);
    EXPECT_EQ(pixel_channel(wipe_out, 4, 1, 0, 0), 40U);
    EXPECT_EQ(pixel_channel(wipe_out, 4, 2, 0, 0), 200U);
    EXPECT_EQ(pixel_channel(wipe_out, 4, 3, 0, 0), 200U);
    const FrameData dip_low =
        expect_transition_matches(TransKind::DipToBlack, 0.25F, previous, next);
    EXPECT_EQ(dip_low.bytes[0], 100U);
    EXPECT_EQ(dip_low.bytes[1], 50U);
    EXPECT_EQ(dip_low.bytes[2], 25U);
    EXPECT_EQ(dip_low.bytes[3], 127U);
    const FrameData dip_high =
        expect_transition_matches(TransKind::DipToBlack, 0.75F, previous, next);
    EXPECT_EQ(dip_high.bytes[0], 20U);
    EXPECT_EQ(dip_high.bytes[1], 10U);
    EXPECT_EQ(dip_high.bytes[2], 5U);
    EXPECT_EQ(dip_high.bytes[3], 127U);
    expect_transition_matches(TransKind::DipToBlack, 0.5F, previous, next);
    FrameData previous_transparent = previous;
    previous_transparent.transparent = true;
    FrameData next_transparent = next;
    next_transparent.transparent = true;
    expect_transition_matches(TransKind::CrossDissolve, 0.5F, previous_transparent,
                              next);
    expect_transition_matches(TransKind::CrossDissolve, 0.5F, previous,
                              next_transparent);
    expect_transition_matches(TransKind::Wipe, 0.5F, previous_transparent,
                              next_transparent);
    TransitionRequest missing_transition;
    missing_transition.next = &next;
    FrameData missing_out;
    const base::Status missing_status =
        gpu_transition.value().render(missing_transition, missing_out);
    EXPECT_FALSE(missing_status.ok());
    EXPECT_EQ(missing_status.code(), base::ErrorCode::kInvalidArgument);

    FrameData next_wrong_format = next;
    next_wrong_format.desc.format = PixelFormat::YUV420P;
    const base::Status next_wrong_format_status =
        gpu_transition.value().render(
            TransitionRequest{&previous, &next_wrong_format, TransKind::CrossDissolve, 0.5F},
            missing_out);
    EXPECT_FALSE(next_wrong_format_status.ok());
    EXPECT_EQ(next_wrong_format_status.code(), base::ErrorCode::kNotSupported);
    FrameData next_bad_resolution = next;
    next_bad_resolution.desc.resolution = Resolution{0, 0};
    const base::Status next_bad_resolution_status =
        gpu_transition.value().render(
            TransitionRequest{&previous, &next_bad_resolution, TransKind::CrossDissolve,
                              0.5F},
            missing_out);
    EXPECT_FALSE(next_bad_resolution_status.ok());
    EXPECT_EQ(next_bad_resolution_status.code(), base::ErrorCode::kNotSupported);
    FrameData mismatched_next = next;
    mismatched_next.desc.resolution = Resolution{2, 2};
    mismatched_next.bytes.resize(2U * 2U * 4U);
    const base::Status mismatched_next_status =
        gpu_transition.value().render(
            TransitionRequest{&previous, &mismatched_next, TransKind::CrossDissolve, 0.5F},
            missing_out);
    EXPECT_FALSE(mismatched_next_status.ok());
    EXPECT_EQ(mismatched_next_status.code(), base::ErrorCode::kNotSupported);

    const FrameData black = solid_frame({8, 8}, 0, 0, 0);
    auto expect_sticker_matches = [&](const FrameData& input,
                                      const StickerParams& params) -> FrameData {
        FrameData gpu_out;
        FrameData cpu_out;
        const base::Status cpu_status =
            cpu_sticker_ref.value().render(input, params, cpu_out);
        if (!cpu_status.ok()) {
            ADD_FAILURE() << cpu_status.message();
            return FrameData{};
        }
        const base::Status gpu_status =
            gpu_sticker.value().render(input, params, gpu_out);
        if (!gpu_status.ok()) {
            ADD_FAILURE() << gpu_status.message();
            return FrameData{};
        }
        EXPECT_EQ(gpu_out.desc, input.desc);
        EXPECT_EQ(gpu_out.desc, cpu_out.desc);
        EXPECT_EQ(gpu_out.bytes, cpu_out.bytes);
        EXPECT_EQ(gpu_out.transparent, cpu_out.transparent);
        return gpu_out;
    };

    StickerParams center;
    center.x = 0.5F;
    center.y = 0.5F;
    center.scale = 0.5F;
    center.opacity = 1.0F;
    center.color = "#ff0000";
    const FrameData center_out = expect_sticker_matches(black, center);
    const std::size_t center_index = (4U * 8U + 4U) * 4U;
    EXPECT_EQ(center_out.bytes[center_index], 255U);
    EXPECT_EQ(center_out.bytes[center_index + 1], 0U);
    EXPECT_EQ(center_out.bytes[center_index + 2], 0U);
    EXPECT_EQ(center_out.bytes[center_index + 3], 255U);

    const FrameData dark = solid_frame({8, 8}, 10, 20, 30, 0, 100);
    StickerParams offset;
    offset.x = 0.25F;
    offset.y = 0.75F;
    offset.scale = 0.3F;
    offset.opacity = 0.5F;
    offset.color = "#2040ff";
    const FrameData offset_out = expect_sticker_matches(dark, offset);
    const std::size_t offset_index = (4U * 8U + 2U) * 4U;
    EXPECT_EQ(offset_out.bytes[offset_index + 2], 143U);
    EXPECT_EQ(offset_out.bytes[offset_index + 3], 128U);

    StickerParams clamped;
    clamped.x = -1.0F;
    clamped.y = 2.0F;
    clamped.scale = 0.001F;
    clamped.opacity = 2.0F;
    clamped.color = "00ff00";
    const FrameData clamped_out = expect_sticker_matches(black, clamped);
    const std::size_t clamped_index = (7U * 8U) * 4U;
    EXPECT_EQ(clamped_out.bytes[clamped_index], 0U);
    EXPECT_EQ(clamped_out.bytes[clamped_index + 1], 255U);
    EXPECT_EQ(clamped_out.bytes[clamped_index + 2], 0U);

    StickerParams zero_opacity = center;
    zero_opacity.opacity = 0.0F;
    const FrameData zero_out = expect_sticker_matches(dark, zero_opacity);
    EXPECT_EQ(zero_out.bytes, dark.bytes);

    StickerParams bad_color = center;
    bad_color.color = "#zzzzzz";
    FrameData bad_out;
    const base::Status bad_color_status =
        gpu_sticker.value().render(black, bad_color, bad_out);
    EXPECT_FALSE(bad_color_status.ok());
    EXPECT_EQ(bad_color_status.code(), base::ErrorCode::kInvalidArgument);
    FrameData wrong_format = black;
    wrong_format.desc.format = PixelFormat::YUV420P;
    const base::Status wrong_format_status =
        gpu_sticker.value().render(wrong_format, center, bad_out);
    EXPECT_FALSE(wrong_format_status.ok());
    EXPECT_EQ(wrong_format_status.code(), base::ErrorCode::kNotSupported);
    FrameData short_frame = black;
    short_frame.bytes.resize(3);
    const base::Status short_status =
        gpu_sticker.value().render(short_frame, center, bad_out);
    EXPECT_FALSE(short_status.ok());
    EXPECT_EQ(short_status.code(), base::ErrorCode::kInvalidArgument);

    ScopedEnvironmentVariable shader_env("ROOKIE_NLE_SHADER_DIR");
    ASSERT_TRUE(shader_env.set("/nonexistent/rookie_nle_task3_shaders"));
    EXPECT_FALSE(has_compositor_backend());
    EXPECT_FALSE(has_compositor_backend(AlgorithmBackendKind::GPU));
    EXPECT_FALSE(has_transition_renderer_backend());
    EXPECT_FALSE(has_transition_renderer_backend(AlgorithmBackendKind::GPU));
    EXPECT_FALSE(has_sticker_renderer_backend());
    EXPECT_FALSE(has_sticker_renderer_backend(AlgorithmBackendKind::GPU));
    const auto missing_shader_compositor = Compositor::create();
    ASSERT_FALSE(missing_shader_compositor.ok());
    EXPECT_EQ(missing_shader_compositor.status().code(),
              base::ErrorCode::kNotSupported);
    const auto missing_shader_transition = TransitionRenderer::create();
    ASSERT_FALSE(missing_shader_transition.ok());
    EXPECT_EQ(missing_shader_transition.status().code(),
              base::ErrorCode::kNotSupported);
    const auto missing_shader_sticker = StickerRenderer::create();
    ASSERT_FALSE(missing_shader_sticker.ok());
    EXPECT_EQ(missing_shader_sticker.status().code(),
              base::ErrorCode::kNotSupported);
    const auto missing_shader_effect = ImageEffect::create(EffectType::Brightness);
    ASSERT_FALSE(missing_shader_effect.ok());
    EXPECT_EQ(missing_shader_effect.status().code(),
              base::ErrorCode::kNotSupported);
    ASSERT_TRUE(shader_env.restore());
    EXPECT_TRUE(has_compositor_backend());
    EXPECT_TRUE(has_transition_renderer_backend());
    EXPECT_TRUE(has_sticker_renderer_backend());
}

TEST(AlgorithmCapabilityTest, DefaultCompositeAndStickerNodesRequireGpu) {
    ScopedEnvironmentVariable gpu_env("ROOKIE_NLE_DISABLE_GPU");
    ASSERT_TRUE(gpu_env.set("1"));
    const FrameData input = solid_frame({8, 8}, 10, 20, 30);
    CompositeNode composite(generate_uuid_v7(), input.desc, FrameMapper{}, 1);
    auto composite_result = run_node(composite, input);
    EXPECT_FALSE(composite_result.report.errors.empty());
    EXPECT_TRUE(composite_result.output.bytes.empty());

    Effect effect;
    effect.id = generate_uuid_v7();
    effect.type = EffectType::Sticker;
    effect.params.set("x", 0.5F);
    effect.params.set("y", 0.5F);
    effect.params.set("scale", 0.5F);
    effect.params.set("opacity", 1.0F);
    effect.params.set("color", std::string("#ff0000"));
    StickerNode sticker(generate_uuid_v7(), effect, FrameRange{0, 10}, input.desc,
                        FrameMapper{});
    auto sticker_result = run_node(sticker, input);
    EXPECT_FALSE(sticker_result.report.errors.empty());
    EXPECT_TRUE(sticker_result.output.bytes.empty());

    const FrameData first = solid_frame({8, 8}, 200, 0, 0);
    const FrameData second = solid_frame({8, 8}, 0, 200, 0);
    CompositeNode transition_composite(generate_uuid_v7(), input.desc, FrameMapper{}, 2);
    transition_composite.set_layer(0, CompositeLayer{FrameRange{0, 10}, 0, 1.0F});
    transition_composite.set_layer(1, CompositeLayer{FrameRange{0, 10}, 0, 1.0F});
    CompositeTransition transition;
    transition.from_port = 0;
    transition.to_port = 1;
    transition.kind = TransKind::CrossDissolve;
    transition.mix_range = FrameRange{0, 10};
    transition_composite.add_transition(transition);
    const ResourceSlot first_slot{generate_uuid_v7(), 0};
    const ResourceSlot second_slot{generate_uuid_v7(), 0};
    ASSERT_TRUE(transition_composite.bind_input(0, first_slot).ok());
    ASSERT_TRUE(transition_composite.bind_input(1, second_slot).ok());
    FrameContext context;
    context.frame = 5;
    context.timebase = Rational{30, 1};
    context.slots[first_slot] = first;
    context.slots[second_slot] = second;
    RenderReport report;
    context.report = &report;
    transition_composite.execute(context);
    EXPECT_FALSE(report.errors.empty());
    EXPECT_TRUE(context.slots.find(ResourceSlot{transition_composite.id(), 0}) ==
                context.slots.end());
}

TEST(AlgorithmCapabilityTest, EffectNodeUsesGpuBackendForNewEffects) {
    if (!gpu_runtime_available()) {
        GTEST_SKIP() << "GPU runtime is unavailable";
    }
    const FrameData gray_source = solid_frame({4, 4}, 100, 200, 50);
    Effect grayscale;
    grayscale.id = generate_uuid_v7();
    grayscale.type = EffectType::Grayscale;
    EffectNode gray_node(generate_uuid_v7(), grayscale, FrameRange{0, 10},
                         gray_source.desc, FrameMapper{});
    auto gray_result = run_node(gray_node, gray_source);
    EXPECT_TRUE(gray_result.report.errors.empty());
    ASSERT_EQ(gray_result.output.bytes.size(), gray_source.bytes.size());
    for (std::size_t index = 0; index < gray_result.output.bytes.size(); index += 4) {
        EXPECT_EQ(gray_result.output.bytes[index], 153U);
        EXPECT_EQ(gray_result.output.bytes[index + 1], 153U);
        EXPECT_EQ(gray_result.output.bytes[index + 2], 153U);
        EXPECT_EQ(gray_result.output.bytes[index + 3], 255U);
    }

    const FrameData quad = quad_frame();
    Effect rotate;
    rotate.id = generate_uuid_v7();
    rotate.type = EffectType::Rotate;
    rotate.params.set("angle", 90.0F);
    EffectNode rotate_node(generate_uuid_v7(), rotate, FrameRange{0, 10}, quad.desc,
                           FrameMapper{});
    auto rotate_result = run_node(rotate_node, quad);
    EXPECT_TRUE(rotate_result.report.errors.empty());
    ASSERT_EQ(rotate_result.output.bytes.size(), quad.bytes.size());
    EXPECT_EQ(pixel_channel(rotate_result.output, 2, 0, 0, 2), 30U);
    EXPECT_EQ(pixel_channel(rotate_result.output, 2, 1, 0, 0), 10U);

    const FrameData star_source = solid_frame({32, 32}, 0, 0, 0);
    Effect starlight;
    starlight.id = generate_uuid_v7();
    starlight.type = EffectType::Starlight;
    starlight.params.set("density", 0.8F);
    starlight.params.set("intensity", 1.2F);
    starlight.params.set("color", std::string("#ffffff"));
    starlight.params.set("seed", std::int64_t{3});
    EffectNode star_node(generate_uuid_v7(), starlight, FrameRange{0, 10},
                         star_source.desc, FrameMapper{});
    auto star_result = run_node(star_node, star_source);
    EXPECT_TRUE(star_result.report.errors.empty());
    ASSERT_EQ(star_result.output.bytes.size(), star_source.bytes.size());
    EXPECT_NE(star_result.output.bytes, star_source.bytes);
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
