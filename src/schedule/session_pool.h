#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string_view>
#include <unordered_map>

#include "graph/node.h"
#include "graph/resource_lease.h"

namespace rookie::nle {

struct DecoderSessionKey {
    MediaRef media{};
    PixelFormat target_format{PixelFormat::RGBA8Unorm};
    Resolution target_resolution{};
    ProxyMode proxy_mode{ProxyMode::Original};

    bool operator==(const DecoderSessionKey&) const noexcept = default;
};

struct DecoderSessionKeyHash {
    [[nodiscard]] std::size_t operator()(const DecoderSessionKey& key) const noexcept;
};

[[nodiscard]] DecoderSessionKey session_key_from_lease(const ResourceLease& lease);

class DecoderFrameCache {
public:
    void insert(FrameNumber frame, FrameData data, bool keyframe = false);
    [[nodiscard]] const FrameData* find(FrameNumber frame) const;
    void touch(FrameNumber frame);
    void set_budget(std::size_t max_frames);
    void clear();

    [[nodiscard]] bool contains(FrameNumber frame) const {
        return entries_.contains(frame);
    }
    [[nodiscard]] std::size_t size() const noexcept {
        return entries_.size();
    }
    [[nodiscard]] std::size_t budget() const noexcept {
        return budget_;
    }

private:
    struct Entry {
        FrameData data{};
        std::uint64_t last_used{0};
        bool keyframe{false};
    };

    [[nodiscard]] bool protected_frame(FrameNumber frame) const;
    void evict_to_budget();

    std::map<FrameNumber, Entry> entries_{};
    std::uint64_t tick_{0};
    std::size_t budget_{32};
};

struct DecoderSession {
    DecoderSessionKey key{};
    int ref_count{1};
    DecoderFrameCache cache{};
};

class DecoderSessionPool {
public:
    DecoderSessionPool() = default;

    [[nodiscard]] DecoderSession& acquire(const DecoderSessionKey& key);
    void release(const DecoderSessionKey& key);
    void invalidate(const DecoderSessionKey& key);
    void invalidate_media(std::string_view media_path);

    void set_frame_budget(std::size_t max_frames);

    [[nodiscard]] std::size_t session_count() const;
    [[nodiscard]] int total_consumers() const;
    [[nodiscard]] std::size_t cached_frames() const;

private:
    mutable std::mutex mutex_{};
    std::unordered_map<DecoderSessionKey, std::unique_ptr<DecoderSession>,
                       DecoderSessionKeyHash>
        sessions_{};
    std::size_t frame_budget_{32};
};

}  // namespace rookie::nle
