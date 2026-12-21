#include <gtest/gtest.h>

#include "schedule/session_pool.h"

namespace rookie::nle {
namespace {

DecoderSessionKey sample_key(std::string path) {
    DecoderSessionKey key;
    key.media.path = std::move(path);
    key.media.resolution = {64, 36};
    key.target_format = PixelFormat::RGBA8Unorm;
    key.target_resolution = {64, 36};
    key.proxy_mode = ProxyMode::Original;
    return key;
}

FrameData frame_with_byte(std::uint8_t value) {
    FrameData data;
    data.desc = PortDesc{MediaType::Video, PixelFormat::RGBA8Unorm, {2, 2},
                         Timebase{Rational{30, 1}}};
    data.bytes = {value, value, value, 255, value, value, value, 255, value, value, value, 255,
                  value, value, value, 255};
    return data;
}

TEST(DecoderFrameCacheTest, RetainsKeyframesAndFollowingTwoFrames) {
    DecoderFrameCache cache;
    cache.set_budget(3);
    cache.insert(10, frame_with_byte(10), true);
    cache.insert(11, frame_with_byte(11), false);
    cache.insert(12, frame_with_byte(12), false);
    cache.insert(13, frame_with_byte(13), false);
    cache.insert(14, frame_with_byte(14), false);
    EXPECT_TRUE(cache.contains(10));
    EXPECT_TRUE(cache.contains(11));
    EXPECT_TRUE(cache.contains(12));
    EXPECT_FALSE(cache.contains(13));
    EXPECT_FALSE(cache.contains(14));
    EXPECT_EQ(cache.size(), 3U);
}

TEST(DecoderFrameCacheTest, TouchedFramesSurviveLruEviction) {
    DecoderFrameCache cache;
    cache.set_budget(2);
    cache.insert(0, frame_with_byte(0), false);
    cache.insert(1, frame_with_byte(1), false);
    ASSERT_NE(cache.find(0), nullptr);
    cache.touch(0);
    cache.insert(2, frame_with_byte(2), false);
    EXPECT_TRUE(cache.contains(0));
    EXPECT_FALSE(cache.contains(1));
    EXPECT_TRUE(cache.contains(2));

    cache.set_budget(1);
    EXPECT_EQ(cache.size(), 1U);
}

TEST(DecoderSessionPoolTest, SharesSessionAcrossConsumersAndReleasesOnLast) {
    DecoderSessionPool pool;
    const DecoderSessionKey key = sample_key("a.mp4");
    DecoderSession& first = pool.acquire(key);
    DecoderSession& second = pool.acquire(key);
    EXPECT_EQ(&first, &second);
    EXPECT_EQ(first.ref_count, 2);
    EXPECT_EQ(pool.session_count(), 1U);
    EXPECT_EQ(pool.total_consumers(), 2);

    pool.release(key);
    EXPECT_EQ(pool.session_count(), 1U);
    EXPECT_EQ(pool.total_consumers(), 1);
    pool.release(key);
    EXPECT_EQ(pool.session_count(), 0U);
    EXPECT_EQ(pool.total_consumers(), 0);
}

TEST(DecoderSessionPoolTest, InvalidatesByKeyAndByMedia) {
    DecoderSessionPool pool;
    const DecoderSessionKey a = sample_key("a.mp4");
    const DecoderSessionKey b = sample_key("b.mp4");
    (void)pool.acquire(a);
    (void)pool.acquire(b);
    pool.invalidate(a);
    EXPECT_EQ(pool.session_count(), 1U);
    pool.invalidate_media("b.mp4");
    EXPECT_EQ(pool.session_count(), 0U);
    pool.release(a);
    pool.release(b);
}

TEST(DecoderSessionPoolTest, DistinguishesProxyModes) {
    DecoderSessionPool pool;
    DecoderSessionKey original = sample_key("a.mp4");
    DecoderSessionKey proxy = original;
    proxy.proxy_mode = ProxyMode::Proxy;
    (void)pool.acquire(original);
    (void)pool.acquire(proxy);
    EXPECT_EQ(pool.session_count(), 2U);
    pool.release(original);
    pool.release(proxy);
}

}  // namespace
}  // namespace rookie::nle
