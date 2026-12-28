#include "algorithm/gpu/rhi_transition_backend.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "algorithm/gpu/rhi_gpu_runtime.h"

namespace rookie::nle {
namespace {

constexpr std::uint32_t kThreadsPerGroup = 64;

enum class TransitionOp : std::uint32_t {
    CrossDissolve = 0,
    Wipe = 1,
    DipToBlack = 2,
};

struct TransitionPushConstants {
    std::uint32_t width;
    std::uint32_t pixel_count;
    std::uint32_t kind;
    float progress;
};

static_assert(sizeof(TransitionPushConstants) == kRhiTransitionPushConstantBytes,
              "push constant layout must match transition.hlsl");
static_assert(offsetof(TransitionPushConstants, progress) == 12,
              "push constant progress offset must match transition.hlsl");

bool map_transition_kind(TransKind kind, TransitionOp& op) {
    switch (kind) {
        case TransKind::CrossDissolve:
        case TransKind::Custom:
            op = TransitionOp::CrossDissolve;
            return true;
        case TransKind::Wipe:
            op = TransitionOp::Wipe;
            return true;
        case TransKind::DipToBlack:
            op = TransitionOp::DipToBlack;
            return true;
    }
    return false;
}

}  // namespace

base::Status RhiTransitionRendererBackend::render(const TransitionRequest& request,
                                                  FrameData& output) {
    if (request.previous == nullptr || request.next == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "transition inputs are missing");
    }
    const FrameData& previous = *request.previous;
    const FrameData& next = *request.next;
    if (previous.transparent && next.transparent) {
        output = previous;
        return base::Status::success();
    }
    if (previous.transparent) {
        output = next;
        return base::Status::success();
    }
    if (next.transparent) {
        output = previous;
        return base::Status::success();
    }
    if (previous.desc.format != PixelFormat::RGBA8Unorm ||
        !previous.desc.resolution.valid() ||
        next.desc.format != PixelFormat::RGBA8Unorm ||
        !next.desc.resolution.valid() ||
        next.desc.resolution != previous.desc.resolution) {
        return base::Status::error(
            base::ErrorCode::kNotSupported,
            "RHI transition renderer requires valid matching RGBA8 input "
            "descriptions");
    }
    TransitionOp op = TransitionOp::CrossDissolve;
    if (!map_transition_kind(request.kind, op)) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "transition kind is invalid");
    }
    const std::size_t size = std::min(previous.bytes.size(), next.bytes.size());
    if (size == 0 || (size % 4U) != 0U) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "transition input frame is incomplete");
    }
    const std::size_t expected =
        static_cast<std::size_t>(previous.desc.resolution.width) *
        static_cast<std::size_t>(previous.desc.resolution.height) * 4U;
    if (previous.bytes.size() < expected || next.bytes.size() < expected) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "transition input frame is incomplete");
    }
    const int width = std::max(1, previous.desc.resolution.width);
    const std::size_t pixel_count = size / 4U;
    const float p = std::clamp(request.progress, 0.0F, 1.0F);
    TransitionPushConstants constants{};
    constants.width = static_cast<std::uint32_t>(width);
    constants.pixel_count = static_cast<std::uint32_t>(pixel_count);
    constants.kind = static_cast<std::uint32_t>(op);
    constants.progress = p;

    std::vector<std::uint8_t> rendered(size, 0);
    RhiComputeRequest compute;
    compute.shader_name = "transition.hlsl";
    compute.push_constant_size = sizeof(constants);
    compute.push_constants = &constants;
    compute.inputs.push_back(RhiBufferView{previous.bytes.data(), size});
    compute.inputs.push_back(RhiBufferView{next.bytes.data(), size});
    compute.output = rendered.data();
    compute.output_size = size;
    compute.group_count_x =
        (static_cast<std::uint32_t>(pixel_count) + kThreadsPerGroup - 1U) /
        kThreadsPerGroup;
    compute.group_count_y = 1;
    compute.group_count_z = 1;
    auto runtime = gpu_runtime();
    if (!runtime.ok()) {
        return runtime.status();
    }
    const base::Status dispatched = runtime.value()->dispatch(compute);
    if (!dispatched.ok()) {
        return dispatched;
    }
    output = previous;
    std::copy(rendered.begin(), rendered.end(), output.bytes.begin());
    output.transparent = false;
    return base::Status::success();
}

}  // namespace rookie::nle
