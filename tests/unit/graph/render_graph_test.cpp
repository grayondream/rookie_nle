#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "graph/plan_compiler.h"
#include "graph/render_graph.h"

namespace rookie::nle {
namespace {

ResourceSlot slot(const NodeId& node, int port = 0) {
    return ResourceSlot{node, port};
}

RenderResourceDesc make_texture(const ResourceSlot& resource, std::uint64_t size_bytes,
                                bool imported = false) {
    RenderResourceDesc desc;
    desc.slot = resource;
    desc.kind = RenderResourceKind::Texture;
    desc.format = PixelFormat::RGBA8Unorm;
    desc.resolution = {16, 16};
    desc.size_bytes = size_bytes;
    desc.imported = imported;
    return desc;
}

RenderPass make_pass(const NodeId& id, GpuWorkKind kind, std::vector<ResourceSlot> inputs,
                     std::vector<ResourceSlot> outputs, bool side_effect = false) {
    RenderPass pass;
    pass.id = id;
    pass.name = "pass";
    pass.work.kind = kind;
    pass.work.inputs = std::move(inputs);
    pass.work.outputs = std::move(outputs);
    pass.side_effect = side_effect;
    return pass;
}

const CompiledRenderPass* find_pass(const CompiledRenderGraph& compiled, const NodeId& id) {
    for (const CompiledRenderPass& pass : compiled.passes) {
        if (pass.id == id) {
            return &pass;
        }
    }
    return nullptr;
}

const RenderResourceAllocation* find_allocation(const CompiledRenderGraph& compiled,
                                                const ResourceSlot& resource) {
    for (const RenderResourceAllocation& allocation : compiled.allocations) {
        if (allocation.slot == resource) {
            return &allocation;
        }
    }
    return nullptr;
}

ExecutionPlan sample_plan() {
    Timeline timeline;
    timeline.id = generate_uuid_v7();
    timeline.project_frame_rate = Rational{30, 1};
    timeline.version = 5;
    Track track;
    track.id = generate_uuid_v7();
    track.kind = TrackKind::Video;
    timeline.add_track(track);
    Clip clip;
    clip.id = generate_uuid_v7();
    MediaRef media;
    media.path = "media/a.mp4";
    media.resolution = {16, 8};
    clip.source = media;
    clip.source_frame_rate = Rational{30, 1};
    clip.source_range = FrameRange{0, 4};
    clip.timeline_range = FrameRange{0, 4};
    timeline.add_clip(track.id, clip);
    OutputSpec spec;
    spec.resolution = {16, 8};
    spec.pixel_format = PixelFormat::RGBA8Unorm;
    spec.frame_rate = Rational{30, 1};
    PlanCompiler compiler;
    auto compiled = compiler.compile(timeline, FrameRange{0, 4}, spec);
    EXPECT_TRUE(compiled.ok());
    return compiled.value();
}

TEST(RenderGraphTest, InfersBarrierTransitionsForPassChain) {
    const NodeId upload_id = generate_uuid_v7();
    const NodeId effect_id = generate_uuid_v7();
    const NodeId readback_id = generate_uuid_v7();
    const ResourceSlot image = slot(upload_id);
    const ResourceSlot filtered = slot(effect_id);

    RenderGraph graph;
    ASSERT_TRUE(graph.add_resource(make_texture(image, 1024)).ok());
    ASSERT_TRUE(graph.add_resource(make_texture(filtered, 1024)).ok());
    ASSERT_TRUE(graph.add_pass(make_pass(upload_id, GpuWorkKind::DecodeUpload, {}, {image})).ok());
    ASSERT_TRUE(
        graph.add_pass(make_pass(effect_id, GpuWorkKind::Compute, {image}, {filtered})).ok());
    ASSERT_TRUE(
        graph.add_pass(make_pass(readback_id, GpuWorkKind::EncodeReadback, {filtered}, {}, true))
                    .ok());

    auto compiled = graph.compile();
    ASSERT_TRUE(compiled.ok());
    const CompiledRenderGraph& result = compiled.value();
    ASSERT_EQ(result.passes.size(), 3U);
    EXPECT_EQ(result.passes[0].id, upload_id);
    EXPECT_EQ(result.passes[1].id, effect_id);
    EXPECT_EQ(result.passes[2].id, readback_id);
    EXPECT_EQ(result.passes[0].barriers,
              (std::vector<RenderBarrier>{
                  {image, RenderResourceState::Undefined, RenderResourceState::CopyDst}}));
    EXPECT_EQ(result.passes[1].barriers,
              (std::vector<RenderBarrier>{
                  {image, RenderResourceState::CopyDst, RenderResourceState::ShaderRead},
                  {filtered, RenderResourceState::Undefined,
                   RenderResourceState::ShaderWrite}}));
    EXPECT_EQ(result.passes[2].barriers,
              (std::vector<RenderBarrier>{
                  {filtered, RenderResourceState::ShaderWrite, RenderResourceState::CopySrc}}));
    EXPECT_EQ(result.peak_memory_bytes, 2048U);
}

TEST(RenderGraphTest, CullsPassesThatDoNotReachOutput) {
    const NodeId upload_id = generate_uuid_v7();
    const NodeId effect_id = generate_uuid_v7();
    const NodeId readback_id = generate_uuid_v7();
    const NodeId dead_id = generate_uuid_v7();
    const ResourceSlot image = slot(upload_id);
    const ResourceSlot filtered = slot(effect_id);
    const ResourceSlot external = slot(dead_id, 0);
    const ResourceSlot dead_output = slot(dead_id, 1);

    RenderGraph graph;
    ASSERT_TRUE(graph.add_resource(make_texture(image, 512)).ok());
    ASSERT_TRUE(graph.add_resource(make_texture(filtered, 512)).ok());
    ASSERT_TRUE(graph.add_resource(make_texture(external, 512, true)).ok());
    ASSERT_TRUE(graph.add_resource(make_texture(dead_output, 512)).ok());
    ASSERT_TRUE(graph.add_pass(make_pass(upload_id, GpuWorkKind::DecodeUpload, {}, {image})).ok());
    ASSERT_TRUE(
        graph.add_pass(make_pass(effect_id, GpuWorkKind::Compute, {image}, {filtered})).ok());
    ASSERT_TRUE(
        graph.add_pass(make_pass(readback_id, GpuWorkKind::EncodeReadback, {filtered}, {}, true))
                    .ok());
    ASSERT_TRUE(
        graph.add_pass(make_pass(dead_id, GpuWorkKind::Compute, {external}, {dead_output})).ok());

    auto compiled = graph.compile();
    ASSERT_TRUE(compiled.ok());
    const CompiledRenderGraph& result = compiled.value();
    ASSERT_EQ(result.passes.size(), 3U);
    EXPECT_EQ(find_pass(result, dead_id), nullptr);
    ASSERT_EQ(result.culled_passes.size(), 1U);
    EXPECT_EQ(result.culled_passes[0], dead_id);

    RenderGraphOptions options;
    options.enable_culling = false;
    RenderGraph unculled(options);
    ASSERT_TRUE(unculled.add_resource(make_texture(external, 512, true)).ok());
    ASSERT_TRUE(unculled.add_resource(make_texture(dead_output, 512)).ok());
    ASSERT_TRUE(unculled.add_pass(make_pass(dead_id, GpuWorkKind::Compute, {external},
                                            {dead_output}))
                    .ok());
    ASSERT_TRUE(unculled.add_pass(make_pass(readback_id, GpuWorkKind::EncodeReadback, {}, {}, true))
                    .ok());
    auto unculled_result = unculled.compile();
    ASSERT_TRUE(unculled_result.ok());
    EXPECT_EQ(unculled_result.value().passes.size(), 2U);
    EXPECT_TRUE(unculled_result.value().culled_passes.empty());
}

TEST(RenderGraphTest, KeepsDeclaredOutputAsExternalRoot) {
    const NodeId pass_id = generate_uuid_v7();
    const ResourceSlot output = slot(pass_id);

    RenderGraph graph;
    ASSERT_TRUE(graph.add_resource(make_texture(output, 1024)).ok());
    ASSERT_TRUE(graph.add_pass(make_pass(pass_id, GpuWorkKind::Compute, {}, {output})).ok());
    EXPECT_EQ(graph.add_output(ResourceSlot{}).code(), base::ErrorCode::kInvalidArgument);
    ASSERT_TRUE(graph.add_output(output).ok());
    EXPECT_EQ(graph.add_output(output).code(), base::ErrorCode::kAlreadyExists);

    auto compiled = graph.compile();
    ASSERT_TRUE(compiled.ok());
    const CompiledRenderGraph& result = compiled.value();
    ASSERT_EQ(result.passes.size(), 1U);
    EXPECT_EQ(result.passes[0].barriers,
              (std::vector<RenderBarrier>{
                  {output, RenderResourceState::Undefined,
                   RenderResourceState::ShaderWrite}}));
    ASSERT_EQ(result.allocations.size(), 1U);
    EXPECT_TRUE(result.allocations[0].external);
    EXPECT_EQ(result.allocations[0].first_pass, 0);
    EXPECT_EQ(result.allocations[0].last_pass, 0);
    EXPECT_EQ(result.peak_memory_bytes, 0U);
}

TEST(RenderGraphTest, AliasesTransientResourcesWithDisjointLifetimes) {
    const NodeId upload_id = generate_uuid_v7();
    const NodeId first_id = generate_uuid_v7();
    const NodeId second_id = generate_uuid_v7();
    const NodeId readback_id = generate_uuid_v7();
    const ResourceSlot first = slot(upload_id);
    const ResourceSlot middle = slot(first_id);
    const ResourceSlot last = slot(second_id);

    RenderGraph graph;
    ASSERT_TRUE(graph.add_resource(make_texture(first, 1024)).ok());
    ASSERT_TRUE(graph.add_resource(make_texture(middle, 1024)).ok());
    ASSERT_TRUE(graph.add_resource(make_texture(last, 1024)).ok());
    ASSERT_TRUE(graph.add_pass(make_pass(upload_id, GpuWorkKind::DecodeUpload, {}, {first})).ok());
    ASSERT_TRUE(
        graph.add_pass(make_pass(first_id, GpuWorkKind::Compute, {first}, {middle})).ok());
    ASSERT_TRUE(
        graph.add_pass(make_pass(second_id, GpuWorkKind::Compute, {middle}, {last})).ok());
    ASSERT_TRUE(
        graph.add_pass(make_pass(readback_id, GpuWorkKind::EncodeReadback, {last}, {}, true)).ok());

    auto compiled = graph.compile();
    ASSERT_TRUE(compiled.ok());
    const RenderResourceAllocation* first_allocation =
        find_allocation(compiled.value(), first);
    const RenderResourceAllocation* middle_allocation =
        find_allocation(compiled.value(), middle);
    const RenderResourceAllocation* last_allocation =
        find_allocation(compiled.value(), last);
    ASSERT_NE(first_allocation, nullptr);
    ASSERT_NE(middle_allocation, nullptr);
    ASSERT_NE(last_allocation, nullptr);
    EXPECT_EQ(first_allocation->offset, last_allocation->offset);
    EXPECT_NE(first_allocation->offset, middle_allocation->offset);
    EXPECT_EQ(compiled.value().peak_memory_bytes, 2048U);

    RenderGraphOptions options;
    options.enable_aliasing = false;
    RenderGraph unaliased(options);
    ASSERT_TRUE(unaliased.add_resource(make_texture(first, 1024)).ok());
    ASSERT_TRUE(unaliased.add_resource(make_texture(middle, 1024)).ok());
    ASSERT_TRUE(unaliased.add_resource(make_texture(last, 1024)).ok());
    ASSERT_TRUE(
        unaliased.add_pass(make_pass(upload_id, GpuWorkKind::DecodeUpload, {}, {first})).ok());
    ASSERT_TRUE(
        unaliased.add_pass(make_pass(first_id, GpuWorkKind::Compute, {first}, {middle})).ok());
    ASSERT_TRUE(
        unaliased.add_pass(make_pass(second_id, GpuWorkKind::Compute, {middle}, {last})).ok());
    ASSERT_TRUE(unaliased.add_pass(make_pass(readback_id, GpuWorkKind::EncodeReadback, {last}, {},
                                            true))
                    .ok());
    auto unaliased_result = unaliased.compile();
    ASSERT_TRUE(unaliased_result.ok());
    EXPECT_EQ(unaliased_result.value().peak_memory_bytes, 3072U);
}

TEST(RenderGraphTest, RejectsCycle) {
    const NodeId first_id = generate_uuid_v7();
    const NodeId second_id = generate_uuid_v7();
    const ResourceSlot first = slot(first_id);
    const ResourceSlot second = slot(second_id);

    RenderGraph graph;
    ASSERT_TRUE(graph.add_resource(make_texture(first, 256)).ok());
    ASSERT_TRUE(graph.add_resource(make_texture(second, 256)).ok());
    ASSERT_TRUE(
        graph.add_pass(make_pass(first_id, GpuWorkKind::Compute, {second}, {first})).ok());
    ASSERT_TRUE(
        graph.add_pass(make_pass(second_id, GpuWorkKind::Compute, {first}, {second})).ok());
    auto compiled = graph.compile();
    ASSERT_FALSE(compiled.ok());
    EXPECT_EQ(compiled.status().code(), base::ErrorCode::kInvalidArgument);
    EXPECT_NE(compiled.status().message().find("cycle"), std::string::npos);
}

TEST(RenderGraphTest, RejectsMissingProducerAndMissingRoot) {
    const NodeId pass_id = generate_uuid_v7();
    const ResourceSlot input = slot(pass_id, 0);
    const ResourceSlot output = slot(pass_id, 1);

    RenderGraph missing_producer;
    ASSERT_TRUE(missing_producer.add_resource(make_texture(input, 256)).ok());
    ASSERT_TRUE(missing_producer.add_resource(make_texture(output, 256)).ok());
    ASSERT_TRUE(missing_producer
                    .add_pass(make_pass(pass_id, GpuWorkKind::Compute, {input}, {output}, true))
                    .ok());
    auto producer_result = missing_producer.compile();
    ASSERT_FALSE(producer_result.ok());
    EXPECT_EQ(producer_result.status().code(), base::ErrorCode::kInvalidArgument);
    EXPECT_NE(producer_result.status().message().find("producer"), std::string::npos);

    RenderGraph missing_root;
    ASSERT_TRUE(missing_root.add_resource(make_texture(output, 256)).ok());
    ASSERT_TRUE(missing_root
                    .add_pass(make_pass(pass_id, GpuWorkKind::Compute, {}, {output}))
                    .ok());
    auto root_result = missing_root.compile();
    ASSERT_FALSE(root_result.ok());
    EXPECT_EQ(root_result.status().code(), base::ErrorCode::kInvalidArgument);
    EXPECT_NE(root_result.status().message().find("output"), std::string::npos);
}

TEST(RenderGraphTest, RejectsDuplicateProducerAndInvalidRegistration) {
    const NodeId first_id = generate_uuid_v7();
    const NodeId second_id = generate_uuid_v7();
    const ResourceSlot output = slot(first_id);

    RenderGraph graph;
    ASSERT_TRUE(graph.add_resource(make_texture(output, 256)).ok());
    EXPECT_EQ(graph.add_resource(make_texture(output, 256)).code(),
              base::ErrorCode::kAlreadyExists);
    EXPECT_EQ(graph.add_pass(make_pass(NodeId{}, GpuWorkKind::Compute, {}, {output})).code(),
              base::ErrorCode::kInvalidArgument);
    ASSERT_TRUE(
        graph.add_pass(make_pass(first_id, GpuWorkKind::Compute, {}, {output})).ok());
    EXPECT_EQ(graph.add_pass(make_pass(first_id, GpuWorkKind::Compute, {}, {output})).code(),
              base::ErrorCode::kAlreadyExists);
    ASSERT_TRUE(
        graph.add_pass(make_pass(second_id, GpuWorkKind::Compute, {}, {output}, true)).ok());
    auto compiled = graph.compile();
    ASSERT_FALSE(compiled.ok());
    EXPECT_EQ(compiled.status().code(), base::ErrorCode::kInvalidArgument);
    EXPECT_NE(compiled.status().message().find("multiple producers"), std::string::npos);
}

TEST(RenderGraphTest, CompilesFromExecutionPlanAndIsDeterministic) {
    const ExecutionPlan plan = sample_plan();
    auto built = RenderGraph::from_plan(plan);
    ASSERT_TRUE(built.ok());
    auto first = built.value().compile();
    auto second = built.value().compile();
    ASSERT_TRUE(first.ok());
    ASSERT_TRUE(second.ok());
    const CompiledRenderGraph& result = first.value();
    ASSERT_GE(result.passes.size(), 2U);
    EXPECT_EQ(result.passes.front().work.kind, GpuWorkKind::DecodeUpload);
    EXPECT_EQ(result.passes.back().work.kind, GpuWorkKind::EncodeReadback);
    EXPECT_TRUE(result.passes.back().side_effect);
    EXPECT_TRUE(result.culled_passes.empty());
    bool last_reads_copy = false;
    for (const RenderBarrier& barrier : result.passes.back().barriers) {
        if (barrier.after == RenderResourceState::CopySrc) {
            last_reads_copy = true;
        }
    }
    EXPECT_TRUE(last_reads_copy);
    EXPECT_EQ(result.passes.size(), second.value().passes.size());
    EXPECT_EQ(result.allocations, second.value().allocations);
    EXPECT_EQ(result.peak_memory_bytes, second.value().peak_memory_bytes);
}

}  // namespace
}  // namespace rookie::nle
