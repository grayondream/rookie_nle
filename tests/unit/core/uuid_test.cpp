#include <gtest/gtest.h>

#include <string>
#include <unordered_set>

#include "core/uuid.h"

namespace rookie::nle {
namespace {

TEST(UUIDTest, GeneratesVersion7Identifiers) {
    const UUID128 first = generate_uuid_v7();
    const UUID128 second = generate_uuid_v7();
    EXPECT_FALSE(first.is_nil());
    EXPECT_NE(first, second);
    EXPECT_EQ((first.hi >> 12) & 0xF, 7U);
    EXPECT_EQ((first.lo >> 62) & 0x3, 2U);
}

TEST(UUIDTest, RoundTripsStringRepresentation) {
    const UUID128 id = derive_uuid(UUID128{0x1234, 0x5678}, "clip", 7);
    const std::string text = id.to_string();
    const auto parsed = UUID128::from_string(text);
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(*parsed, id);
    EXPECT_FALSE(UUID128::from_string("not-a-uuid").has_value());
}

TEST(UUIDTest, DerivationIsDeterministicAndRoleSensitive) {
    const UUID128 owner{0xAA, 0xBB};
    const UUID128 a = derive_uuid(owner, "source", 0);
    const UUID128 b = derive_uuid(owner, "source", 0);
    const UUID128 c = derive_uuid(owner, "source", 1);
    const UUID128 d = derive_uuid(owner, "effect", 0);
    EXPECT_EQ(a, b);
    EXPECT_NE(a, c);
    EXPECT_NE(a, d);
    EXPECT_EQ((a.hi >> 12) & 0xF, 7U);
    EXPECT_EQ((a.lo >> 62) & 0x3, 2U);
}

TEST(UUIDTest, UsesCanonicalStringLayoutFromBaseUuid) {
    const UUID128 id = generate_uuid_v7();
    const std::string text = id.to_string();
    EXPECT_EQ(text.size(), 36U);
    EXPECT_EQ(text[8], '-');
    EXPECT_EQ(text[13], '-');
    EXPECT_EQ(text[18], '-');
    EXPECT_EQ(text[23], '-');
    const auto parsed = UUID128::from_string(text);
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(*parsed, id);
    EXPECT_FALSE(UUID128::from_string("00000000000000000000000000000000").has_value());
    EXPECT_FALSE(UUID128::from_string("{00000000-0000-0000-0000-000000000000}").has_value());
}

TEST(UUIDTest, HashSupportsUnorderedContainer) {
    std::unordered_set<UUID128, UUID128Hash> ids;
    for (int index = 0; index < 128; ++index) {
        ids.insert(derive_uuid(UUID128{1, 2}, "item", index));
    }
    EXPECT_EQ(ids.size(), 128U);
}

}  // namespace
}  // namespace rookie::nle
