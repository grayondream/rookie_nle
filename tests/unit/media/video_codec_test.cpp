#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "graph/nodes.h"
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

TEST(VideoCodecTest, EncodesAndDecodesVideoFrames) {
    TempDir directory;
    const auto path = directory.path() / "roundtrip.mp4";
    encode_test_clip(path, 5);

    ASSERT_TRUE(std::filesystem::exists(path));
    EXPECT_GT(std::filesystem::file_size(path), 0U);

    auto decoder = VideoDecoder::open(path);
    ASSERT_TRUE(decoder.ok()) << decoder.status().message();
    EXPECT_TRUE(decoder.value().is_open());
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

}  // namespace
}  // namespace rookie::nle
