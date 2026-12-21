#include "cache/node_cache.h"

namespace rookie::nle {

void NodeCache::touch(NodeCacheKey key, Entry& entry) {
    order_.splice(order_.begin(), order_, entry.order);
    entry.order = order_.begin();
    (void)key;
}

void NodeCache::evict() {
    while (entries_.size() > capacity_ && !order_.empty()) {
        const NodeCacheKey key = order_.back();
        order_.pop_back();
        entries_.erase(key);
    }
}

void NodeCache::put(const ContentSignature& content, FrameNumber frame, FrameData data) {
    if (capacity_ == 0) {
        return;
    }
    const NodeCacheKey key{content, frame};
    const auto iterator = entries_.find(key);
    if (iterator != entries_.end()) {
        iterator->second.data = std::move(data);
        touch(key, iterator->second);
        return;
    }
    order_.push_front(key);
    entries_.emplace(key, Entry{std::move(data), order_.begin()});
    evict();
}

const FrameData* NodeCache::get(const ContentSignature& content, FrameNumber frame) {
    const NodeCacheKey key{content, frame};
    const auto iterator = entries_.find(key);
    if (iterator == entries_.end()) {
        return nullptr;
    }
    touch(key, iterator->second);
    return &iterator->second.data;
}

bool NodeCache::contains(const ContentSignature& content, FrameNumber frame) const {
    return entries_.contains(NodeCacheKey{content, frame});
}

void NodeCache::set_capacity(std::size_t capacity) {
    capacity_ = capacity;
    evict();
}

void NodeCache::clear() {
    entries_.clear();
    order_.clear();
}

}  // namespace rookie::nle
