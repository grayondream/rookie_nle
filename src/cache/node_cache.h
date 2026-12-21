#pragma once

#include <cstddef>
#include <list>
#include <unordered_map>

#include "core/frame.h"
#include "core/signature.h"
#include "graph/node.h"

namespace rookie::nle {

struct NodeCacheKey {
    ContentSignature content{};
    FrameNumber frame{0};

    bool operator==(const NodeCacheKey&) const noexcept = default;
};

struct NodeCacheKeyHash {
    [[nodiscard]] std::size_t operator()(const NodeCacheKey& key) const noexcept {
        ContentHasher hasher;
        hasher.add_u64(key.content.hi);
        hasher.add_u64(key.content.lo);
        hasher.add_i64(key.frame);
        return static_cast<std::size_t>(hasher.finish().hi);
    }
};

class NodeCache {
public:
    explicit NodeCache(std::size_t capacity = 128) : capacity_(capacity) {}

    void put(const ContentSignature& content, FrameNumber frame, FrameData data);
    [[nodiscard]] const FrameData* get(const ContentSignature& content, FrameNumber frame);
    [[nodiscard]] bool contains(const ContentSignature& content, FrameNumber frame) const;
    void set_capacity(std::size_t capacity);
    void clear();

    [[nodiscard]] std::size_t size() const noexcept {
        return entries_.size();
    }
    [[nodiscard]] std::size_t capacity() const noexcept {
        return capacity_;
    }

private:
    struct Entry {
        FrameData data{};
        std::list<NodeCacheKey>::iterator order{};
    };

    void touch(NodeCacheKey key, Entry& entry);
    void evict();

    std::size_t capacity_{128};
    std::list<NodeCacheKey> order_{};
    std::unordered_map<NodeCacheKey, Entry, NodeCacheKeyHash> entries_{};
};

}  // namespace rookie::nle
