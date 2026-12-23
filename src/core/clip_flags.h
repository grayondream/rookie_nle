#pragma once

namespace rookie::nle {

struct ClipFlags {
    bool offline{false};
    bool locked{false};
    bool baked{false};

    bool operator==(const ClipFlags&) const noexcept = default;
};

}  // namespace rookie::nle
