#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

#include "error/result.h"
#include "timeline/media.h"

namespace rookie::nle {

struct MediaFingerprint {
    std::uint64_t file_size{0};
    std::int64_t mtime_ns{0};
    std::uint64_t hash_prefix{0};

    bool operator==(const MediaFingerprint&) const noexcept = default;
};

[[nodiscard]] base::Result<MediaFingerprint> fingerprint_media_file(
    const std::filesystem::path& path, std::size_t prefix_bytes = 4096);

[[nodiscard]] base::Result<MediaRef> make_media_ref(
    const std::filesystem::path& path, const std::filesystem::path& project_dir,
    int stream_index = 0, Resolution resolution = {1920, 1080},
    PixelFormat format = PixelFormat::RGBA8Unorm, int sample_rate = 48000);

[[nodiscard]] base::Result<MediaFingerprint> validate_media_ref(
    const MediaRef& media, const std::filesystem::path& project_dir,
    std::size_t prefix_bytes = 4096);

[[nodiscard]] std::string to_project_relative_path(const std::filesystem::path& path,
                                                   const std::filesystem::path& project_dir);
[[nodiscard]] std::filesystem::path resolve_project_path(std::string_view stored_path,
                                                         const std::filesystem::path& project_dir);
[[nodiscard]] bool path_equals_case_insensitive(std::string_view lhs, std::string_view rhs);

}  // namespace rookie::nle
