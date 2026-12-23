#pragma once

#include <cstdint>
#include <vector>

#include "core/media_value.h"
#include "core/signature.h"

namespace rookie::nle {

enum class ProgressState {
    Queued,
    Running,
    Paused,
    Completed,
    Cancelled,
    Failed,
};

struct FrameData {
    PortDesc desc{};
    std::vector<std::uint8_t> bytes{};
    FrameNumber source_frame{0};
    bool transparent{false};
    ContentSignature content_signature{};

    bool operator==(const FrameData&) const noexcept = default;
};

}  // namespace rookie::nle
