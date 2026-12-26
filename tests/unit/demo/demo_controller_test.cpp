#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <thread>

#include "demo/demo_controller.h"
#include "media/video_encoder.h"

namespace rookie::nle {
namespace {

using demo::DemoController;

class TempDir {
public:
    TempDir() {
        path_ = std::filesystem::temp_directory_path() /
                ("rookie_nle_demo_test_" + generate_uuid_v7().to_string());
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

void encode_test_clip(const std::filesystem::path& path, std::size_t frame_count) {
    VideoEncodeOptions options;
    options.resolution = {16, 16};
    options.frame_rate = Rational{30, 1};
    options.codec = "mpeg4";
    options.bitrate = 800000;
    auto encoder = VideoEncoder::open(path, options);
    ASSERT_TRUE(encoder.ok()) << encoder.status().message();
    for (std::size_t index = 0; index < frame_count; ++index) {
        FrameData frame;
        frame.desc = PortDesc{MediaType::Video, PixelFormat::RGBA8Unorm, {16, 16},
                              Timebase{Rational{30, 1}}};
        frame.source_frame = static_cast<FrameNumber>(index);
        frame.bytes.resize(16 * 16 * 4);
        for (std::size_t pixel = 0; pixel < frame.bytes.size(); pixel += 4) {
            frame.bytes[pixel] = static_cast<std::uint8_t>((index * 47) % 256);
            frame.bytes[pixel + 1] = static_cast<std::uint8_t>((index * 29) % 256);
            frame.bytes[pixel + 2] = static_cast<std::uint8_t>((index * 71) % 256);
            frame.bytes[pixel + 3] = 255;
        }
        ASSERT_TRUE(encoder.value().write_frame(frame).ok());
    }
    ASSERT_TRUE(encoder.value().finish().ok());
}

template <typename Predicate>
bool wait_until(DemoController& controller, Predicate predicate,
                std::chrono::milliseconds timeout = std::chrono::milliseconds(5000)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        controller.poll();
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    controller.poll();
    return predicate();
}

std::unique_ptr<DemoController> open_ready_controller(const std::filesystem::path& path) {
    auto created = DemoController::create(path);
    EXPECT_TRUE(created.ok()) << created.status().message();
    if (!created.ok()) {
        return nullptr;
    }
    auto controller = std::move(created).value();
    const bool ready = wait_until(*controller, [&]() {
        return controller->failed() ||
               (controller->ready() && controller->latest_frame().has_value());
    });
    EXPECT_TRUE(ready);
    EXPECT_FALSE(controller->failed()) << controller->error();
    return controller;
}

TEST(DemoControllerTest, LoadsMediaAndRendersInitialPreviewFrame) {
    TempDir directory;
    const auto media_path = directory.path() / "clip.mp4";
    encode_test_clip(media_path, 5);

    auto controller = open_ready_controller(media_path);
    ASSERT_NE(controller, nullptr);
    EXPECT_TRUE(controller->ready());
    EXPECT_FALSE(controller->failed());
    EXPECT_EQ(controller->duration(), 5);
    EXPECT_EQ(controller->resolution(), (Resolution{16, 16}));
    EXPECT_EQ(controller->frame_rate(), (Rational{30, 1}));
    EXPECT_EQ(controller->current_frame(), 0);
    EXPECT_FALSE(controller->playing());

    const auto frame = controller->latest_frame();
    ASSERT_TRUE(frame.has_value());
    EXPECT_EQ(frame->frame, 0);
    EXPECT_EQ(frame->resolution, (Resolution{16, 16}));
    ASSERT_NE(frame->image, nullptr);
    EXPECT_EQ(frame->image->bytes.size(), 16U * 16U * 4U);

    const auto pipeline = controller->pipeline_snapshot();
    ASSERT_TRUE(pipeline.has_value());
    EXPECT_FALSE(pipeline->nodes.empty());
    EXPECT_FALSE(pipeline->edges.empty());
    EXPECT_EQ(pipeline->frame, 0);
    const bool has_render_ports = std::any_of(
        pipeline->nodes.begin(), pipeline->nodes.end(), [](const PipelineNodeSnapshot& node) {
            return node.domain == "render" && !node.outputs.empty() &&
                   node.outputs.front().data_type == "video";
        });
    EXPECT_TRUE(has_render_ports);
    for (const auto& edge : pipeline->edges) {
        EXPECT_FALSE(edge.data_type.empty());
    }
}

TEST(DemoControllerTest, SeeksStepsClampsAndTogglesPlayback) {
    TempDir directory;
    const auto media_path = directory.path() / "clip.mp4";
    encode_test_clip(media_path, 8);

    auto controller = open_ready_controller(media_path);
    ASSERT_NE(controller, nullptr);

    ASSERT_TRUE(controller->seek(3).ok());
    ASSERT_TRUE(wait_until(*controller, [&]() {
        const auto frame = controller->latest_frame();
        return frame.has_value() && frame->frame == 3;
    }));
    EXPECT_EQ(controller->current_frame(), 3);

    ASSERT_TRUE(controller->step(1).ok());
    ASSERT_TRUE(wait_until(*controller, [&]() {
        const auto frame = controller->latest_frame();
        return frame.has_value() && frame->frame == 4;
    }));
    EXPECT_EQ(controller->current_frame(), 4);

    ASSERT_TRUE(controller->step(-10).ok());
    ASSERT_TRUE(wait_until(*controller, [&]() {
        const auto frame = controller->latest_frame();
        return frame.has_value() && frame->frame == 0;
    }));
    EXPECT_EQ(controller->current_frame(), 0);

    ASSERT_TRUE(controller->seek(1000).ok());
    ASSERT_TRUE(wait_until(*controller, [&]() {
        const auto frame = controller->latest_frame();
        return frame.has_value() && frame->frame == 7;
    }));
    EXPECT_EQ(controller->current_frame(), 7);

    ASSERT_TRUE(controller->set_loop(true).ok());
    EXPECT_TRUE(controller->loop());
    ASSERT_TRUE(controller->play().ok());
    EXPECT_TRUE(controller->playing());
    ASSERT_TRUE(controller->pause().ok());
    EXPECT_FALSE(controller->playing());
}

TEST(DemoControllerTest, RejectsMissingMediaFile) {
    TempDir directory;
    const auto missing = directory.path() / "missing.mp4";
    const auto created = DemoController::create(missing);
    ASSERT_FALSE(created.ok());
    EXPECT_EQ(created.status().code(), base::ErrorCode::kNotFound);
}

}  // namespace
}  // namespace rookie::nle
