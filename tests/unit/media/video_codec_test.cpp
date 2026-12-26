#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "graph/nodes.h"
#include "media/video_codec_backend.h"
#include "nle/nle.h"
#include "media/video_decoder.h"
#include "media/video_encoder.h"

namespace rookie::nle {
namespace {

class TempDir {
public:
    TempDir() {
        path_ = std::filesystem::temp_directory_path() /
                ("rookie_nle_video_test_" + generate_uuid_v7().to_string());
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

struct Rgb {
    std::uint8_t r{0};
    std::uint8_t g{0};
    std::uint8_t b{0};
};

FrameData make_solid_frame(const Resolution& resolution, const Rgb& color,
                           FrameNumber source_frame) {
    FrameData frame;
    frame.desc = PortDesc{MediaType::Video, PixelFormat::RGBA8Unorm, resolution,
                          Timebase{Rational{30, 1}}};
    frame.source_frame = source_frame;
    frame.bytes.resize(static_cast<std::size_t>(resolution.width) *
                       static_cast<std::size_t>(resolution.height) * 4);
    for (std::size_t index = 0; index < frame.bytes.size(); index += 4) {
        frame.bytes[index] = color.r;
        frame.bytes[index + 1] = color.g;
        frame.bytes[index + 2] = color.b;
        frame.bytes[index + 3] = 255;
    }
    return frame;
}

Rgb pixel_at(const FrameData& frame, int x, int y) {
    const std::size_t index =
        (static_cast<std::size_t>(y) * static_cast<std::size_t>(frame.desc.resolution.width) +
         static_cast<std::size_t>(x)) *
        4;
    return Rgb{frame.bytes[index], frame.bytes[index + 1], frame.bytes[index + 2]};
}

void expect_color_near(const Rgb& actual, const Rgb& expected, int tolerance = 80) {
    EXPECT_NEAR(static_cast<int>(actual.r), static_cast<int>(expected.r), tolerance);
    EXPECT_NEAR(static_cast<int>(actual.g), static_cast<int>(expected.g), tolerance);
    EXPECT_NEAR(static_cast<int>(actual.b), static_cast<int>(expected.b), tolerance);
}

constexpr std::array<Rgb, 6> kFrameColors = {{
    {255, 0, 0},
    {0, 255, 0},
    {0, 0, 255},
    {255, 255, 0},
    {0, 255, 255},
    {255, 0, 255},
}};

void encode_test_clip(const std::filesystem::path& path, std::size_t frame_count) {
    VideoEncodeOptions options;
    options.resolution = {16, 16};
    options.frame_rate = Rational{30, 1};
    options.codec = "mpeg4";
    options.bitrate = 800000;
    auto encoder = VideoEncoder::open(path, options);
    ASSERT_TRUE(encoder.ok());
    for (std::size_t index = 0; index < frame_count; ++index) {
        const auto status = encoder.value().write_frame(
            make_solid_frame(options.resolution, kFrameColors[index % kFrameColors.size()],
                             static_cast<FrameNumber>(index)));
        ASSERT_TRUE(status.ok()) << status.message();
    }
    const auto finish = encoder.value().finish();
    ASSERT_TRUE(finish.ok()) << finish.message();
}

struct FakeDecoderState {
    int open_calls{0};
    int decode_calls{0};
    int seek_calls{0};
    int close_calls{0};
    bool open{false};
    std::filesystem::path opened_path{};
    VideoDecodeOptions opened_options{};
    VideoStreamInfo info{};
    FrameNumber seek_target{-1};
};

class FakeVideoDecoderBackend final : public VideoDecoderBackend {
public:
    explicit FakeVideoDecoderBackend(std::shared_ptr<FakeDecoderState> state)
        : state_(std::move(state)) {}

    base::Status open(const std::filesystem::path& path,
                      const VideoDecodeOptions& options) override {
        ++state_->open_calls;
        state_->opened_path = path;
        state_->opened_options = options;
        state_->open = true;
        state_->info.stream_index = 2;
        state_->info.codec_name = "fake-vt";
        state_->info.resolution = {16, 16};
        state_->info.frame_rate = Rational{30, 1};
        return base::Status::success();
    }

    [[nodiscard]] bool is_open() const noexcept override {
        return state_->open;
    }

    [[nodiscard]] const VideoStreamInfo& info() const noexcept override {
        return state_->info;
    }

    [[nodiscard]] base::Result<std::optional<FrameData>> decode_next() override {
        ++state_->decode_calls;
        if (state_->decode_calls != 1) {
            return std::optional<FrameData>{};
        }
        FrameData frame;
        frame.desc = PortDesc{MediaType::Video, PixelFormat::RGBA8Unorm, {16, 16},
                              Timebase{Rational{30, 1}}};
        frame.bytes.assign(16 * 16 * 4, 9);
        frame.source_frame = 7;
        return std::optional<FrameData>{std::move(frame)};
    }

    base::Status seek(FrameNumber frame) override {
        ++state_->seek_calls;
        state_->seek_target = frame;
        return base::Status::success();
    }

    void close() noexcept override {
        ++state_->close_calls;
        state_->open = false;
    }

    [[nodiscard]] VideoCodecBackendKind kind() const noexcept override {
        return VideoCodecBackendKind::VideoToolbox;
    }

private:
    std::shared_ptr<FakeDecoderState> state_;
};

struct FakeEncoderState {
    int open_calls{0};
    int write_calls{0};
    int finish_calls{0};
    int close_calls{0};
    bool open{false};
    bool finished{false};
    std::filesystem::path opened_path{};
    VideoEncodeOptions opened_options{};
    FrameNumber last_source_frame{-1};
};

class FakeVideoEncoderBackend final : public VideoEncoderBackend {
public:
    explicit FakeVideoEncoderBackend(std::shared_ptr<FakeEncoderState> state)
        : state_(std::move(state)) {}

    base::Status open(const std::filesystem::path& path,
                      const VideoEncodeOptions& options) override {
        ++state_->open_calls;
        state_->opened_path = path;
        state_->opened_options = options;
        state_->open = true;
        state_->finished = false;
        return base::Status::success();
    }

    [[nodiscard]] bool is_open() const noexcept override {
        return state_->open;
    }

    base::Status write_frame(const FrameData& frame) override {
        ++state_->write_calls;
        state_->last_source_frame = frame.source_frame;
        return base::Status::success();
    }

    base::Status finish() override {
        ++state_->finish_calls;
        state_->finished = true;
        state_->open = false;
        return base::Status::success();
    }

    void close() noexcept override {
        ++state_->close_calls;
        state_->open = false;
    }

    [[nodiscard]] VideoCodecBackendKind kind() const noexcept override {
        return VideoCodecBackendKind::VideoToolbox;
    }

private:
    std::shared_ptr<FakeEncoderState> state_;
};

struct SequentialDecoderState {
    int decode_calls{0};
    int seek_calls{0};
    FrameNumber next_frame{0};
    FrameNumber seek_target{-1};
    bool open{false};
    VideoStreamInfo info{};
};

class SequentialVideoDecoderBackend final : public VideoDecoderBackend {
public:
    explicit SequentialVideoDecoderBackend(std::shared_ptr<SequentialDecoderState> state)
        : state_(std::move(state)) {}

    base::Status open(const std::filesystem::path& path,
                      const VideoDecodeOptions& options) override {
        (void)path;
        (void)options;
        state_->open = true;
        state_->next_frame = 0;
        state_->info.stream_index = 0;
        state_->info.codec_name = "sequential-fake";
        state_->info.resolution = {16, 16};
        state_->info.frame_rate = Rational{30, 1};
        state_->info.frame_count = 8;
        return base::Status::success();
    }

    [[nodiscard]] bool is_open() const noexcept override {
        return state_->open;
    }

    [[nodiscard]] const VideoStreamInfo& info() const noexcept override {
        return state_->info;
    }

    [[nodiscard]] base::Result<std::optional<FrameData>> decode_next() override {
        ++state_->decode_calls;
        if (state_->next_frame >= state_->info.frame_count) {
            return std::optional<FrameData>{};
        }
        FrameData frame;
        frame.desc = PortDesc{MediaType::Video, PixelFormat::RGBA8Unorm, {16, 16},
                              Timebase{Rational{30, 1}}};
        frame.source_frame = state_->next_frame;
        frame.bytes.assign(16 * 16 * 4,
                           static_cast<std::uint8_t>(state_->next_frame));
        ++state_->next_frame;
        return std::optional<FrameData>{std::move(frame)};
    }

    base::Status seek(FrameNumber frame) override {
        ++state_->seek_calls;
        state_->seek_target = frame;
        if (frame < 0 || frame >= state_->info.frame_count) {
            return base::Status::error(base::ErrorCode::kOutOfRange,
                                       "sequential fake seek out of range");
        }
        state_->next_frame = frame;
        return base::Status::success();
    }

    void close() noexcept override {
        state_->open = false;
    }

    [[nodiscard]] VideoCodecBackendKind kind() const noexcept override {
        return VideoCodecBackendKind::VideoToolbox;
    }

private:
    std::shared_ptr<SequentialDecoderState> state_;
};

class ScopedVideoToolboxRegistration {
public:
    ScopedVideoToolboxRegistration() {
        unregister_video_decoder_backend(VideoCodecBackendKind::VideoToolbox);
        unregister_video_encoder_backend(VideoCodecBackendKind::VideoToolbox);
    }
    ~ScopedVideoToolboxRegistration() {
        unregister_video_decoder_backend(VideoCodecBackendKind::VideoToolbox);
        unregister_video_encoder_backend(VideoCodecBackendKind::VideoToolbox);
    }
    ScopedVideoToolboxRegistration(const ScopedVideoToolboxRegistration&) = delete;
    ScopedVideoToolboxRegistration& operator=(const ScopedVideoToolboxRegistration&) = delete;
};

TEST(VideoCodecTest, EncodesAndDecodesVideoFrames) {
    TempDir directory;
    const auto path = directory.path() / "roundtrip.mp4";
    encode_test_clip(path, 5);

    ASSERT_TRUE(std::filesystem::exists(path));
    EXPECT_GT(std::filesystem::file_size(path), 0U);

    auto decoder = VideoDecoder::open(path);
    ASSERT_TRUE(decoder.ok()) << decoder.status().message();
    EXPECT_TRUE(decoder.value().is_open());
    EXPECT_EQ(decoder.value().backend_kind(), VideoCodecBackendKind::FFmpeg);
    EXPECT_EQ(decoder.value().info().resolution, (Resolution{16, 16}));
    EXPECT_EQ(decoder.value().info().frame_rate, (Rational{30, 1}));
    EXPECT_FALSE(decoder.value().info().codec_name.empty());

    for (std::size_t index = 0; index < 5; ++index) {
        auto decoded = decoder.value().decode_next();
        ASSERT_TRUE(decoded.ok()) << decoded.status().message();
        ASSERT_TRUE(decoded.value().has_value());
        const FrameData& frame = *decoded.value();
        EXPECT_EQ(frame.source_frame, static_cast<FrameNumber>(index));
        EXPECT_EQ(frame.desc.media, MediaType::Video);
        EXPECT_EQ(frame.desc.format, PixelFormat::RGBA8Unorm);
        EXPECT_EQ(frame.desc.resolution, (Resolution{16, 16}));
        expect_color_near(pixel_at(frame, 8, 8), kFrameColors[index]);
    }

    auto end = decoder.value().decode_next();
    ASSERT_TRUE(end.ok()) << end.status().message();
    EXPECT_FALSE(end.value().has_value());
}

TEST(VideoCodecTest, AutoHardwareDecodeFallsBackToSoftware) {
    TempDir directory;
    const auto path = directory.path() / "hardware-fallback.mp4";
    encode_test_clip(path, 5);

    VideoDecodeOptions default_options;
    EXPECT_TRUE(default_options.prefer_hardware);
    auto automatic = VideoDecoder::open(path, default_options);
    ASSERT_TRUE(automatic.ok()) << automatic.status().message();
    EXPECT_EQ(automatic.value().backend_kind(), VideoCodecBackendKind::FFmpeg);
    EXPECT_EQ(automatic.value().info().hardware_decode,
              !automatic.value().info().hardware_device.empty());
    for (std::size_t index = 0; index < 5; ++index) {
        auto decoded = automatic.value().decode_next();
        ASSERT_TRUE(decoded.ok()) << decoded.status().message();
        ASSERT_TRUE(decoded.value().has_value());
        expect_color_near(pixel_at(*decoded.value(), 8, 8), kFrameColors[index]);
    }

    VideoDecodeOptions software_options;
    software_options.prefer_hardware = false;
    auto software = VideoDecoder::open(path, software_options);
    ASSERT_TRUE(software.ok()) << software.status().message();
    EXPECT_FALSE(software.value().info().hardware_decode);
    EXPECT_TRUE(software.value().info().hardware_device.empty());
    auto first = software.value().decode_next();
    ASSERT_TRUE(first.ok()) << first.status().message();
    ASSERT_TRUE(first.value().has_value());
    expect_color_near(pixel_at(*first.value(), 8, 8), kFrameColors[0]);
}

TEST(VideoCodecTest, ReportsFFmpegHardwareDecodeCapabilities) {
    const std::vector<std::string> devices = available_video_hardware_decode_devices();
    std::unordered_set<std::string> seen;
    for (const std::string& device : devices) {
        EXPECT_FALSE(device.empty());
        EXPECT_TRUE(seen.insert(device).second);
    }

    auto opened = NleSession::open(SessionOptions{});
    ASSERT_TRUE(opened.ok()) << opened.status().message();
    const Capabilities capabilities = opened.value()->capabilities();
    bool has_software_decoder = false;
    std::size_t hardware_decoders = 0;
    for (const CodecCapability& capability : capabilities.video_decoders) {
        if (capability.hardware) {
            ++hardware_decoders;
            EXPECT_EQ(capability.backend, VideoCodecBackendKind::FFmpeg);
            EXPECT_FALSE(capability.codec.empty());
            EXPECT_TRUE(seen.contains(capability.codec));
        } else if (capability.codec == "video") {
            has_software_decoder = true;
            EXPECT_EQ(capability.backend, VideoCodecBackendKind::FFmpeg);
        }
    }
    EXPECT_TRUE(has_software_decoder);
    EXPECT_EQ(hardware_decoders, devices.size());
}

TEST(VideoCodecTest, SeeksToRequestedFrameThenDecodesSequentially) {
    TempDir directory;
    const auto path = directory.path() / "seek.mp4";
    encode_test_clip(path, 6);

    auto decoder = VideoDecoder::open(path);
    ASSERT_TRUE(decoder.ok()) << decoder.status().message();
    const auto seek = decoder.value().seek(4);
    ASSERT_TRUE(seek.ok()) << seek.message();

    auto fourth = decoder.value().decode_next();
    ASSERT_TRUE(fourth.ok());
    ASSERT_TRUE(fourth.value().has_value());
    EXPECT_EQ(fourth.value()->source_frame, 4);
    expect_color_near(pixel_at(*fourth.value(), 8, 8), kFrameColors[4]);

    auto fifth = decoder.value().decode_next();
    ASSERT_TRUE(fifth.ok());
    ASSERT_TRUE(fifth.value().has_value());
    EXPECT_EQ(fifth.value()->source_frame, 5);
    expect_color_near(pixel_at(*fifth.value(), 8, 8), kFrameColors[5]);

    const auto negative = decoder.value().seek(-1);
    EXPECT_FALSE(negative.ok());
    EXPECT_EQ(negative.code(), base::ErrorCode::kInvalidArgument);
}

TEST(VideoCodecTest, DecodesFramesThroughNumberCacheAndClearsOnSeek) {
    ScopedVideoToolboxRegistration registration_guard;
    auto state = std::make_shared<SequentialDecoderState>();
    const auto registered = register_video_decoder_backend(
        VideoCodecBackendKind::VideoToolbox,
        [state]() -> std::unique_ptr<VideoDecoderBackend> {
            return std::make_unique<SequentialVideoDecoderBackend>(state);
        });
    ASSERT_TRUE(registered.ok()) << registered.message();

    VideoDecodeOptions options;
    options.backend = VideoCodecBackendKind::VideoToolbox;
    auto decoder = VideoDecoder::open("/virtual/sequential.mov", options);
    ASSERT_TRUE(decoder.ok()) << decoder.status().message();

    auto second = decoder.value().decode_frame(2);
    ASSERT_TRUE(second.ok()) << second.status().message();
    EXPECT_EQ(second.value().source_frame, 2);
    EXPECT_EQ(second.value().bytes.front(), 2);
    EXPECT_EQ(state->seek_calls, 1);
    EXPECT_EQ(state->seek_target, 2);
    EXPECT_EQ(state->decode_calls, 1);
    EXPECT_EQ(decoder.value().cached_frame_count(), 1U);

    auto second_again = decoder.value().decode_frame(2);
    ASSERT_TRUE(second_again.ok()) << second_again.status().message();
    EXPECT_EQ(second_again.value().bytes.front(), 2);
    EXPECT_EQ(state->decode_calls, 1);

    auto first = decoder.value().decode_frame(1);
    ASSERT_TRUE(first.ok()) << first.status().message();
    EXPECT_EQ(first.value().bytes.front(), 1);
    EXPECT_EQ(state->seek_calls, 2);
    EXPECT_EQ(state->seek_target, 1);
    EXPECT_EQ(state->decode_calls, 2);

    auto fifth = decoder.value().decode_frame(5);
    ASSERT_TRUE(fifth.ok()) << fifth.status().message();
    EXPECT_EQ(fifth.value().bytes.front(), 5);
    EXPECT_EQ(state->seek_calls, 2);
    EXPECT_EQ(state->decode_calls, 6);
    EXPECT_EQ(decoder.value().cached_frame_count(), 5U);

    const auto seek = decoder.value().seek(1);
    ASSERT_TRUE(seek.ok()) << seek.message();
    EXPECT_EQ(state->seek_calls, 3);
    EXPECT_EQ(decoder.value().cached_frame_count(), 0U);

    auto after_seek = decoder.value().decode_frame(1);
    ASSERT_TRUE(after_seek.ok()) << after_seek.status().message();
    EXPECT_EQ(after_seek.value().source_frame, 1);
    EXPECT_EQ(after_seek.value().bytes.front(), 1);
    EXPECT_EQ(state->decode_calls, 7);
    EXPECT_EQ(decoder.value().cached_frame_count(), 1U);

    auto backward = decoder.value().decode_frame(0);
    ASSERT_TRUE(backward.ok()) << backward.status().message();
    EXPECT_EQ(backward.value().source_frame, 0);
    EXPECT_EQ(backward.value().bytes.front(), 0);
    EXPECT_EQ(state->seek_calls, 4);
    EXPECT_EQ(state->decode_calls, 8);
    EXPECT_EQ(decoder.value().cached_frame_count(), 1U);
}

TEST(VideoCodecTest, FirstDecodeFrameSeeksInsteadOfDecodingFromStart) {
    ScopedVideoToolboxRegistration registration_guard;
    auto state = std::make_shared<SequentialDecoderState>();
    const auto registered = register_video_decoder_backend(
        VideoCodecBackendKind::VideoToolbox,
        [state]() -> std::unique_ptr<VideoDecoderBackend> {
            return std::make_unique<SequentialVideoDecoderBackend>(state);
        });
    ASSERT_TRUE(registered.ok()) << registered.message();

    VideoDecodeOptions options;
    options.backend = VideoCodecBackendKind::VideoToolbox;
    auto decoder = VideoDecoder::open("/virtual/sequential.mov", options);
    ASSERT_TRUE(decoder.ok()) << decoder.status().message();

    auto fifth = decoder.value().decode_frame(5);
    ASSERT_TRUE(fifth.ok()) << fifth.status().message();
    EXPECT_EQ(fifth.value().source_frame, 5);
    EXPECT_EQ(fifth.value().bytes.front(), 5);
    EXPECT_EQ(state->seek_calls, 1);
    EXPECT_EQ(state->seek_target, 5);
    EXPECT_EQ(state->decode_calls, 1);
    EXPECT_EQ(decoder.value().cached_frame_count(), 1U);
}

TEST(VideoCodecTest, ReportsMissingVideoFile) {
    TempDir directory;
    const auto missing = directory.path() / "missing.mp4";
    auto decoder = VideoDecoder::open(missing);
    EXPECT_FALSE(decoder.ok());
    EXPECT_EQ(decoder.status().code(), base::ErrorCode::kNotFound);
}

TEST(VideoCodecTest, RejectsInvalidEncoderConfiguration) {
    TempDir directory;
    const auto path = directory.path() / "invalid.mp4";
    VideoEncodeOptions options;
    auto encoder = VideoEncoder::open(path, options);
    EXPECT_FALSE(encoder.ok());
    EXPECT_EQ(encoder.status().code(), base::ErrorCode::kInvalidArgument);
}

TEST(VideoCodecTest, DecoderNodeReadsEncodedMediaFrame) {
    TempDir directory;
    const auto path = directory.path() / "source.mp4";
    encode_test_clip(path, 3);

    MediaRef media;
    media.path = path.string();
    media.resolution = {16, 16};
    media.pixel_format = PixelFormat::RGBA8Unorm;
    media.stream_index = 0;

    Clip clip;
    clip.id = generate_uuid_v7();
    clip.source = media;
    clip.source_frame_rate = Rational{30, 1};
    clip.source_range = FrameRange{0, 3};
    clip.timeline_range = FrameRange{0, 3};

    ClipSourceNode source(generate_uuid_v7(), clip, FrameMapper{});
    DecoderNode decoder(generate_uuid_v7(), media, source.output_desc(0));
    ASSERT_TRUE(decoder.bind_input(0, ResourceSlot{source.id(), 0}).ok());

    FrameContext context;
    context.frame = 2;
    source.execute(context);
    decoder.execute(context);

    const FrameData* output = context.input(ResourceSlot{decoder.id(), 0});
    ASSERT_NE(output, nullptr);
    EXPECT_FALSE(output->transparent);
    EXPECT_EQ(output->source_frame, 2);
    EXPECT_EQ(output->desc.resolution, (Resolution{16, 16}));
    expect_color_near(pixel_at(*output, 8, 8), kFrameColors[2]);
}

TEST(VideoCodecTest, DecoderNodeReusesCachedFramesBySourceFrame) {
    TempDir directory;
    const auto path = directory.path() / "cached-source.mp4";
    encode_test_clip(path, 6);

    MediaRef media;
    media.path = path.string();
    media.resolution = {16, 16};
    media.pixel_format = PixelFormat::RGBA8Unorm;
    media.stream_index = 0;

    Clip clip;
    clip.id = generate_uuid_v7();
    clip.source = media;
    clip.source_frame_rate = Rational{30, 1};
    clip.source_range = FrameRange{0, 6};
    clip.timeline_range = FrameRange{0, 6};

    ClipSourceNode source(generate_uuid_v7(), clip, FrameMapper{});
    DecoderNode decoder(generate_uuid_v7(), media, source.output_desc(0));
    ASSERT_TRUE(decoder.bind_input(0, ResourceSlot{source.id(), 0}).ok());

    const auto render_frame = [&](FrameNumber frame) -> FrameData {
        FrameContext context;
        context.frame = frame;
        source.execute(context);
        decoder.execute(context);
        const FrameData* output = context.input(ResourceSlot{decoder.id(), 0});
        EXPECT_NE(output, nullptr);
        return output != nullptr ? *output : FrameData{};
    };

    const FrameData second = render_frame(2);
    expect_color_near(pixel_at(second, 8, 8), kFrameColors[2]);
    const FrameData fifth = render_frame(5);
    expect_color_near(pixel_at(fifth, 8, 8), kFrameColors[5]);
    const FrameData cached_second = render_frame(2);
    EXPECT_EQ(cached_second.source_frame, 2);
    expect_color_near(pixel_at(cached_second, 8, 8), kFrameColors[2]);
}

TEST(VideoCodecTest, EncoderNodeWritesEncodedVideoFrames) {
    TempDir directory;
    const auto path = directory.path() / "node-output.mp4";
    OutputSpec spec;
    spec.resolution = {16, 16};
    spec.pixel_format = PixelFormat::RGBA8Unorm;
    spec.frame_rate = Rational{30, 1};

    VideoEncodeOptions options;
    options.codec = "mpeg4";
    options.bitrate = 800000;
    EncoderNode encoder(generate_uuid_v7(), spec, path, options);
    const ResourceSlot input_slot{generate_uuid_v7(), 0};
    ASSERT_TRUE(encoder.bind_input(0, input_slot).ok());
    EXPECT_EQ(encoder.type(), NodeType::Encoder);
    EXPECT_EQ(encoder.gpu_work().kind, GpuWorkKind::EncodeReadback);

    for (std::size_t index = 0; index < 3; ++index) {
        FrameContext context;
        context.frame = static_cast<FrameNumber>(index);
        context.first_frame = index == 0;
        context.final_frame = index == 2;
        context.slots.emplace(
            input_slot,
            make_solid_frame(spec.resolution, kFrameColors[index],
                             static_cast<FrameNumber>(index)));
        RenderReport report;
        context.report = &report;
        encoder.execute(context);
        ASSERT_TRUE(report.errors.empty());
        const FrameData* passthrough = context.input(ResourceSlot{encoder.id(), 0});
        ASSERT_NE(passthrough, nullptr);
    }

    ASSERT_TRUE(std::filesystem::exists(path));
    auto decoder = VideoDecoder::open(path);
    ASSERT_TRUE(decoder.ok()) << decoder.status().message();
    for (std::size_t index = 0; index < 3; ++index) {
        auto decoded = decoder.value().decode_next();
        ASSERT_TRUE(decoded.ok());
        ASSERT_TRUE(decoded.value().has_value());
        expect_color_near(pixel_at(*decoded.value(), 8, 8), kFrameColors[index]);
    }
}

TEST(VideoCodecTest, DispatchesDecoderToRegisteredBackend) {
    ScopedVideoToolboxRegistration registration_guard;
    auto state = std::make_shared<FakeDecoderState>();
    const auto registered = register_video_decoder_backend(
        VideoCodecBackendKind::VideoToolbox,
        [state]() -> std::unique_ptr<VideoDecoderBackend> {
            return std::make_unique<FakeVideoDecoderBackend>(state);
        });
    ASSERT_TRUE(registered.ok()) << registered.message();

    VideoDecodeOptions options;
    options.backend = VideoCodecBackendKind::VideoToolbox;
    const std::filesystem::path virtual_path = "/virtual/videotoolbox-input.mov";
    auto decoder = VideoDecoder::open(virtual_path, options);
    ASSERT_TRUE(decoder.ok()) << decoder.status().message();
    EXPECT_TRUE(decoder.value().is_open());
    EXPECT_EQ(decoder.value().backend_kind(), VideoCodecBackendKind::VideoToolbox);
    EXPECT_EQ(state->open_calls, 1);
    EXPECT_EQ(state->opened_path, virtual_path);
    EXPECT_EQ(state->opened_options.backend, VideoCodecBackendKind::VideoToolbox);
    EXPECT_EQ(decoder.value().info().codec_name, "fake-vt");
    EXPECT_EQ(decoder.value().info().resolution, (Resolution{16, 16}));

    auto first = decoder.value().decode_next();
    ASSERT_TRUE(first.ok());
    ASSERT_TRUE(first.value().has_value());
    EXPECT_EQ(first.value()->source_frame, 7);
    auto eof = decoder.value().decode_next();
    ASSERT_TRUE(eof.ok());
    EXPECT_FALSE(eof.value().has_value());
    EXPECT_EQ(state->decode_calls, 2);

    const auto seek = decoder.value().seek(3);
    ASSERT_TRUE(seek.ok());
    EXPECT_EQ(state->seek_calls, 1);
    EXPECT_EQ(state->seek_target, 3);

    decoder.value().close();
    EXPECT_FALSE(decoder.value().is_open());
    EXPECT_EQ(state->close_calls, 1);
}

TEST(VideoCodecTest, DispatchesEncoderToRegisteredBackend) {
    ScopedVideoToolboxRegistration registration_guard;
    auto state = std::make_shared<FakeEncoderState>();
    const auto registered = register_video_encoder_backend(
        VideoCodecBackendKind::VideoToolbox,
        [state]() -> std::unique_ptr<VideoEncoderBackend> {
            return std::make_unique<FakeVideoEncoderBackend>(state);
        });
    ASSERT_TRUE(registered.ok()) << registered.message();

    VideoEncodeOptions options;
    options.resolution = {16, 16};
    options.frame_rate = Rational{30, 1};
    options.backend = VideoCodecBackendKind::VideoToolbox;
    const std::filesystem::path virtual_path = "/virtual/videotoolbox-output.mov";
    auto encoder = VideoEncoder::open(virtual_path, options);
    ASSERT_TRUE(encoder.ok()) << encoder.status().message();
    EXPECT_TRUE(encoder.value().is_open());
    EXPECT_EQ(encoder.value().backend_kind(), VideoCodecBackendKind::VideoToolbox);
    EXPECT_EQ(state->open_calls, 1);
    EXPECT_EQ(state->opened_path, virtual_path);
    EXPECT_EQ(state->opened_options.backend, VideoCodecBackendKind::VideoToolbox);

    const FrameData frame = make_solid_frame({16, 16}, Rgb{10, 20, 30}, 5);
    const auto written = encoder.value().write_frame(frame);
    ASSERT_TRUE(written.ok()) << written.message();
    EXPECT_EQ(state->write_calls, 1);
    EXPECT_EQ(state->last_source_frame, 5);

    const auto finished = encoder.value().finish();
    ASSERT_TRUE(finished.ok()) << finished.message();
    EXPECT_EQ(state->finish_calls, 1);
    EXPECT_TRUE(state->finished);
    EXPECT_FALSE(encoder.value().is_open());

    encoder.value().close();
    EXPECT_EQ(state->close_calls, 1);
}

TEST(VideoCodecTest, ReportsUnavailableConfiguredBackend) {
    ScopedVideoToolboxRegistration registration_guard;
    if (has_video_decoder_backend(VideoCodecBackendKind::VideoToolbox) ||
        has_video_encoder_backend(VideoCodecBackendKind::VideoToolbox)) {
        GTEST_SKIP() << "VideoToolbox backend is available on this platform";
    }

    VideoDecodeOptions decode_options;
    decode_options.backend = VideoCodecBackendKind::VideoToolbox;
    auto decoder = VideoDecoder::open("/virtual/missing.mov", decode_options);
    ASSERT_FALSE(decoder.ok());
    EXPECT_EQ(decoder.status().code(), base::ErrorCode::kNotSupported);
    EXPECT_NE(decoder.status().message().find("videotoolbox"), std::string::npos);

    VideoEncodeOptions encode_options;
    encode_options.resolution = {16, 16};
    encode_options.backend = VideoCodecBackendKind::VideoToolbox;
    auto encoder = VideoEncoder::open("/virtual/missing.mov", encode_options);
    ASSERT_FALSE(encoder.ok());
    EXPECT_EQ(encoder.status().code(), base::ErrorCode::kNotSupported);
    EXPECT_NE(encoder.status().message().find("videotoolbox"), std::string::npos);
}

TEST(VideoCodecTest, RejectsAutoAsConcreteBackendRegistration) {
    const auto decoder_status = register_video_decoder_backend(
        VideoCodecBackendKind::Auto,
        []() -> std::unique_ptr<VideoDecoderBackend> { return nullptr; });
    EXPECT_FALSE(decoder_status.ok());
    EXPECT_EQ(decoder_status.code(), base::ErrorCode::kInvalidArgument);
    const auto encoder_status = register_video_encoder_backend(
        VideoCodecBackendKind::Auto,
        []() -> std::unique_ptr<VideoEncoderBackend> { return nullptr; });
    EXPECT_FALSE(encoder_status.ok());
    EXPECT_EQ(encoder_status.code(), base::ErrorCode::kInvalidArgument);
}

}  // namespace
}  // namespace rookie::nle
