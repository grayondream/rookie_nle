#pragma once

namespace rookie::nle {

struct InferAbiInfo {
    bool linked{false};
    unsigned int abi_version{0};
};

[[nodiscard]] const InferAbiInfo& infer_abi_info();

}  // namespace rookie::nle
