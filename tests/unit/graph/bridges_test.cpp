#include <gtest/gtest.h>

#include "graph/infer_bridge.h"
#include "graph/rhi_bridge.h"

namespace rookie::nle {
namespace {

TEST(InferBridgeTest, ReportsPublicAbiVersion) {
    const InferAbiInfo& info = infer_abi_info();
#ifdef ROOKIE_NLE_WITH_INFER
    EXPECT_TRUE(info.linked);
    EXPECT_GT(info.abi_version, 0U);
#else
    EXPECT_FALSE(info.linked);
    EXPECT_EQ(info.abi_version, 0U);
#endif
}

TEST(RhiBridgeTest, QueriesCapabilitySnapshotOnce) {
    const RhiCapabilitySnapshot& first = rhi_capability_snapshot();
    const RhiCapabilitySnapshot& second = rhi_capability_snapshot();
    EXPECT_EQ(first.available, second.available);
    if (first.available) {
        EXPECT_FALSE(first.device_name.empty());
    } else {
        EXPECT_FALSE(first.error.empty());
    }
}

}  // namespace
}  // namespace rookie::nle
