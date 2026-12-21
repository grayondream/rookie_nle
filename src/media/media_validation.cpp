#include "media/media_validation.h"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <fstream>
#include <vector>

namespace rookie::nle {
namespace {

std::string lower_copy(std::string_view text) {
    std::string result(text);
    for (char& character : result) {
        character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
    }
    return result;
}

std::int64_t mtime_ns(const std::filesystem::path& path) {
    std::error_code error;
    const auto time = std::filesystem::last_write_time(path, error);
    if (error) {
        return 0;
    }
    const auto duration = time.time_since_epoch();
    return std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count();
}

}  // namespace

std::string to_project_relative_path(const std::filesystem::path& path,
                                     const std::filesystem::path& project_dir) {
    std::error_code error;
    const auto absolute_file = std::filesystem::weakly_canonical(path, error);
    if (error) {
        return path.lexically_normal().generic_string();
    }
    const auto absolute_dir = std::filesystem::weakly_canonical(project_dir, error);
    if (error) {
        return absolute_file.generic_string();
    }
    const auto relative = std::filesystem::relative(absolute_file, absolute_dir, error);
    if (error || relative.empty() || relative.native().rfind("..", 0) == 0) {
        return absolute_file.generic_string();
    }
    return relative.generic_string();
}

std::filesystem::path resolve_project_path(std::string_view stored_path,
                                           const std::filesystem::path& project_dir) {
    const std::filesystem::path path{std::string(stored_path)};
    if (path.is_absolute()) {
        return path;
    }
    return (project_dir / path).lexically_normal();
}

bool path_equals_case_insensitive(std::string_view lhs, std::string_view rhs) {
    return lower_copy(lhs) == lower_copy(rhs);
}

base::Result<MediaFingerprint> fingerprint_media_file(const std::filesystem::path& path,
                                                      std::size_t prefix_bytes) {
    if (path.empty()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "media path is empty");
    }
    std::error_code error;
    if (!std::filesystem::exists(path, error) || error) {
        return base::Status::errorf(base::ErrorCode::kNotFound,
                                    "media file does not exist: {}", path.string());
    }
    const auto size = std::filesystem::file_size(path, error);
    if (error) {
        return base::Status::errorf(base::ErrorCode::kIoError,
                                    "failed to query media size: {}", path.string());
    }
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        return base::Status::errorf(base::ErrorCode::kIoError,
                                    "failed to open media file: {}", path.string());
    }
    const std::size_t to_read =
        static_cast<std::size_t>(std::min<std::uintmax_t>(size, prefix_bytes));
    std::vector<char> bytes(to_read);
    if (to_read > 0) {
        stream.read(bytes.data(), static_cast<std::streamsize>(to_read));
        if (static_cast<std::size_t>(stream.gcount()) != to_read) {
            return base::Status::errorf(base::ErrorCode::kIoError,
                                        "failed to read media prefix: {}", path.string());
        }
    }
    std::uint64_t hash = 14695981039346656037ULL;
    for (const char byte : bytes) {
        hash ^= static_cast<std::uint8_t>(byte);
        hash *= 0x100000001b3ULL;
    }
    return MediaFingerprint{static_cast<std::uint64_t>(size), mtime_ns(path), hash};
}

base::Result<MediaRef> make_media_ref(const std::filesystem::path& path,
                                      const std::filesystem::path& project_dir,
                                      int stream_index, Resolution resolution, PixelFormat format,
                                      int sample_rate) {
    auto fingerprint = fingerprint_media_file(path);
    if (!fingerprint.ok()) {
        return fingerprint.status();
    }
    MediaRef media;
    media.path = to_project_relative_path(path, project_dir);
    media.file_size = fingerprint.value().file_size;
    media.mtime_ns = fingerprint.value().mtime_ns;
    media.hash_prefix = fingerprint.value().hash_prefix;
    media.stream_index = stream_index;
    media.resolution = resolution;
    media.pixel_format = format;
    media.sample_rate = sample_rate;
    return media;
}

base::Result<MediaFingerprint> validate_media_ref(const MediaRef& media,
                                                  const std::filesystem::path& project_dir,
                                                  std::size_t prefix_bytes) {
    const auto path = resolve_project_path(media.path, project_dir);
    auto fingerprint = fingerprint_media_file(path, prefix_bytes);
    if (!fingerprint.ok()) {
        return fingerprint.status();
    }
    if (fingerprint.value().file_size != media.file_size ||
        fingerprint.value().mtime_ns != media.mtime_ns ||
        fingerprint.value().hash_prefix != media.hash_prefix) {
        return base::Status::errorf(base::ErrorCode::kInvalidArgument,
                                    "media fingerprint mismatch: '{}'", media.path);
    }
    return fingerprint;
}

}  // namespace rookie::nle
