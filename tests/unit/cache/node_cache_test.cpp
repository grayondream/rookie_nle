#include <gtest/gtest.h>

#include "cache/node_cache.h"

namespace rookie::nle {
namespace {

FrameData frame_with_byte(std::uint8_t value) {
    FrameData data;
    data.bytes = {value};
    return data;
}

TEST(NodeCacheTest, ReusesEntriesByContentSignatureAndFrame) {
    NodeCache cache(4);
    const ContentSignature content = hash_string("effect");
    cache.put(content, 10, frame_with_byte(7));
    const FrameData* found = cache.get(content, 10);
    ASSERT_NE(found, nullptr);
    EXPECT_EQ(found->bytes[0], 7U);
    EXPECT_EQ(cache.get(content, 11), nullptr);
    EXPECT_EQ(cache.get(hash_string("other"), 10), nullptr);
    EXPECT_EQ(cache.size(), 1U);
}

TEST(NodeCacheTest, EvictsLeastRecentlyUsedEntry) {
    NodeCache cache(2);
    const ContentSignature content = hash_string("effect");
    cache.put(content, 0, frame_with_byte(0));
    cache.put(content, 1, frame_with_byte(1));
    ASSERT_NE(cache.get(content, 0), nullptr);
    cache.put(content, 2, frame_with_byte(2));
    EXPECT_NE(cache.get(content, 0), nullptr);
    EXPECT_EQ(cache.get(content, 1), nullptr);
    EXPECT_NE(cache.get(content, 2), nullptr);
    cache.set_capacity(1);
    EXPECT_EQ(cache.size(), 1U);
}

}  // namespace
}  // namespace rookie::nle
