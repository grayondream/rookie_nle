#include <gtest/gtest.h>

#include "schedule/resource_admission.h"

namespace rookie::nle {
namespace {

TEST(ResourceAdmissionTest, EnforcesBudgetsAndReleasesCapacity) {
    ResourceAdmissionConfig config;
    config.gpu_budget_bytes = 1000;
    config.cpu_budget_bytes = 500;
    ResourceAdmission admission(config);
    EXPECT_TRUE(admission.can_admit(600, 100));
    EXPECT_TRUE(admission.try_admit(600, 100).ok());
    EXPECT_EQ(admission.gpu_used(), 600U);
    EXPECT_EQ(admission.cpu_used(), 100U);
    EXPECT_FALSE(admission.try_admit(500, 100).ok());
    EXPECT_FALSE(admission.try_admit(100, 500).ok());

    admission.release(600, 100);
    EXPECT_EQ(admission.gpu_used(), 0U);
    EXPECT_EQ(admission.cpu_used(), 0U);
    EXPECT_TRUE(admission.try_admit(1000, 500).ok());
}

TEST(ResourceAdmissionTest, ReturnsResourceBusyOnDeniedAdmission) {
    ResourceAdmissionConfig config;
    config.gpu_budget_bytes = 100;
    config.cpu_budget_bytes = 100;
    ResourceAdmission admission(config);
    ASSERT_TRUE(admission.try_admit(100, 0).ok());
    const auto status = admission.try_admit(1, 0);
    EXPECT_FALSE(status.ok());
    EXPECT_EQ(status.code(), base::ErrorCode::kTimeout);
    EXPECT_NE(status.message().find("ResourceBusy"), std::string::npos);
}

TEST(ResourceAdmissionTest, ShrinksPrefetchDepthUnderPressure) {
    ResourceAdmissionConfig config;
    config.gpu_budget_bytes = 1000;
    config.cpu_budget_bytes = 1000;
    ResourceAdmission admission(config);
    EXPECT_EQ(admission.prefetch_depth(), 4);
    ASSERT_TRUE(admission.try_admit(900, 100).ok());
    EXPECT_LT(admission.prefetch_depth(), 4);
    admission.release(900, 100);
    EXPECT_EQ(admission.prefetch_depth(), 4);
    EXPECT_TRUE(admission.can_admit(0, 0));
}

}  // namespace
}  // namespace rookie::nle
