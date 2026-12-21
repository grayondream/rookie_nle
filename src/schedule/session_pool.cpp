#include "schedule/session_pool.h"

#include <algorithm>
#include <limits>

#include "core/signature.h"
#include "media/media_validation.h"

namespace rookie::nle {

std::size_t DecoderSessionKeyHash::operator()(const DecoderSessionKey& key) const noexcept {
    ContentHasher hasher;
    hasher.add_string(key.media.path);
    hasher.add_i64(key.media.stream_index);
    hasher.add_u64(key.media.file_size);
    hasher.add_i64(key.media.mtime_ns);
    hasher.add_u64(key.media.hash_prefix);
    hasher.add_bool(key.media.offline);
    hasher.add_i64(key.media.resolution.width);
    hasher.add_i64(key.media.resolution.height);
    hasher.add_u64(static_cast<std::uint64_t>(key.media.pixel_format));
    hasher.add_u64(static_cast<std::uint64_t>(key.target_format));
    hasher.add_i64(key.target_resolution.width);
    hasher.add_i64(key.target_resolution.height);
    hasher.add_u64(static_cast<std::uint64_t>(key.proxy_mode));
    return static_cast<std::size_t>(hasher.finish().hi);
}

DecoderSessionKey session_key_from_lease(const ResourceLease& lease) {
    DecoderSessionKey key;
    key.media = lease.media;
    key.target_format = lease.target_format;
    key.target_resolution = lease.target_resolution;
    key.proxy_mode = lease.proxy_mode;
    return key;
}

bool DecoderFrameCache::protected_frame(FrameNumber frame) const {
    for (const auto& [keyframe_frame, entry] : entries_) {
        if (!entry.keyframe) {
            continue;
        }
        if (frame >= keyframe_frame && frame <= keyframe_frame + 2) {
            return true;
        }
    }
    return false;
}

void DecoderFrameCache::evict_to_budget() {
    while (entries_.size() > budget_) {
        auto victim = entries_.end();
        std::uint64_t oldest_tick = std::numeric_limits<std::uint64_t>::max();
        for (auto iterator = entries_.begin(); iterator != entries_.end(); ++iterator) {
            if (protected_frame(iterator->first)) {
                continue;
            }
            if (iterator->second.last_used <= oldest_tick) {
                oldest_tick = iterator->second.last_used;
                victim = iterator;
            }
        }
        if (victim == entries_.end()) {
            break;
        }
        entries_.erase(victim);
    }
}

void DecoderFrameCache::insert(FrameNumber frame, FrameData data, bool keyframe) {
    const auto existing = entries_.find(frame);
    if (existing != entries_.end()) {
        existing->second.data = std::move(data);
        existing->second.last_used = ++tick_;
        existing->second.keyframe = existing->second.keyframe || keyframe;
    } else {
        entries_.emplace(frame, Entry{std::move(data), ++tick_, keyframe});
    }
    evict_to_budget();
}

const FrameData* DecoderFrameCache::find(FrameNumber frame) const {
    const auto iterator = entries_.find(frame);
    return iterator == entries_.end() ? nullptr : &iterator->second.data;
}

void DecoderFrameCache::touch(FrameNumber frame) {
    const auto iterator = entries_.find(frame);
    if (iterator != entries_.end()) {
        iterator->second.last_used = ++tick_;
    }
}

void DecoderFrameCache::set_budget(std::size_t max_frames) {
    budget_ = max_frames;
    evict_to_budget();
}

void DecoderFrameCache::clear() {
    entries_.clear();
}

DecoderSession& DecoderSessionPool::acquire(const DecoderSessionKey& key) {
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto iterator = sessions_.find(key);
    if (iterator != sessions_.end()) {
        ++iterator->second->ref_count;
        return *iterator->second;
    }
    auto session = std::make_unique<DecoderSession>();
    session->key = key;
    session->ref_count = 1;
    session->cache.set_budget(frame_budget_);
    DecoderSession& reference = *session;
    sessions_.emplace(key, std::move(session));
    return reference;
}

void DecoderSessionPool::release(const DecoderSessionKey& key) {
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto iterator = sessions_.find(key);
    if (iterator == sessions_.end()) {
        return;
    }
    --iterator->second->ref_count;
    if (iterator->second->ref_count <= 0) {
        sessions_.erase(iterator);
    }
}

void DecoderSessionPool::invalidate(const DecoderSessionKey& key) {
    const std::lock_guard<std::mutex> lock(mutex_);
    sessions_.erase(key);
}

void DecoderSessionPool::invalidate_media(std::string_view media_path) {
    const std::lock_guard<std::mutex> lock(mutex_);
    for (auto iterator = sessions_.begin(); iterator != sessions_.end();) {
        if (path_equals_case_insensitive(iterator->first.media.path, media_path)) {
            iterator = sessions_.erase(iterator);
        } else {
            ++iterator;
        }
    }
}

void DecoderSessionPool::set_frame_budget(std::size_t max_frames) {
    const std::lock_guard<std::mutex> lock(mutex_);
    frame_budget_ = max_frames;
    for (auto& [key, session] : sessions_) {
        (void)key;
        session->cache.set_budget(max_frames);
    }
}

std::size_t DecoderSessionPool::session_count() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return sessions_.size();
}

int DecoderSessionPool::total_consumers() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    int total = 0;
    for (const auto& [key, session] : sessions_) {
        (void)key;
        total += session->ref_count;
    }
    return total;
}

std::size_t DecoderSessionPool::cached_frames() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    std::size_t total = 0;
    for (const auto& [key, session] : sessions_) {
        (void)key;
        total += session->cache.size();
    }
    return total;
}

}  // namespace rookie::nle
