#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "error/result.h"
#include "graph/gpu_work.h"
#include "graph/plan.h"
#include "timeline/media.h"

namespace rookie::nle {

enum class RenderResourceKind {
    Texture,
    Buffer,
};

struct RenderResourceDesc {
    ResourceSlot slot{};
    RenderResourceKind kind{RenderResourceKind::Texture};
    PixelFormat format{PixelFormat::RGBA8Unorm};
    Resolution resolution{};
    std::uint64_t size_bytes{0};
    bool imported{false};

    bool operator==(const RenderResourceDesc&) const noexcept = default;
};

struct RenderPass {
    NodeId id{};
    std::string name{};
    GpuWorkDesc work{};
    bool side_effect{false};
};

enum class RenderResourceState {
    Undefined,
    ShaderRead,
    ShaderWrite,
    RenderTarget,
    CopySrc,
    CopyDst,
};

struct RenderBarrier {
    ResourceSlot resource{};
    RenderResourceState before{RenderResourceState::Undefined};
    RenderResourceState after{RenderResourceState::Undefined};

    bool operator==(const RenderBarrier&) const noexcept = default;
};

struct CompiledRenderPass {
    NodeId id{};
    std::string name{};
    GpuWorkDesc work{};
    bool side_effect{false};
    std::vector<RenderBarrier> barriers{};
};

struct RenderResourceAllocation {
    ResourceSlot slot{};
    std::uint64_t offset{0};
    std::uint64_t size_bytes{0};
    int first_pass{-1};
    int last_pass{-1};
    bool external{false};

    bool operator==(const RenderResourceAllocation&) const noexcept = default;
};

struct CompiledRenderGraph {
    std::vector<CompiledRenderPass> passes{};
    std::vector<RenderResourceAllocation> allocations{};
    std::vector<NodeId> culled_passes{};
    std::uint64_t peak_memory_bytes{0};
};

struct RenderGraphOptions {
    bool enable_culling{true};
    bool enable_aliasing{true};
};

class RenderGraph {
public:
    explicit RenderGraph(RenderGraphOptions options = {});

    base::Status add_resource(RenderResourceDesc resource);
    base::Status add_pass(RenderPass pass);
    base::Status add_output(const ResourceSlot& resource);

    [[nodiscard]] base::Result<CompiledRenderGraph> compile() const;

    [[nodiscard]] std::size_t resource_count() const noexcept {
        return resources_.size();
    }
    [[nodiscard]] std::size_t pass_count() const noexcept {
        return passes_.size();
    }
    void clear();

    [[nodiscard]] static base::Result<RenderGraph> from_plan(
        const ExecutionPlan& plan, RenderGraphOptions options = {});

private:
    RenderGraphOptions options_{};
    std::unordered_map<ResourceSlot, RenderResourceDesc, ResourceSlotHash> resources_{};
    std::unordered_map<NodeId, RenderPass, UUID128Hash> passes_{};
    std::vector<ResourceSlot> outputs_{};
};

}  // namespace rookie::nle
