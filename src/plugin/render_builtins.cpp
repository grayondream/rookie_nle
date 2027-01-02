#include "plugin/render_builtins.h"

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "algorithm/compositor.h"
#include "core/signature.h"
#include "graph/composite_node.h"
#include "graph/effect_node.h"
#include "graph/node_utils.h"
#include "graph/sticker_node.h"
#include "plugin/builtin_descriptors.h"
#include "plugin/node_registry.h"
#include "timeline/effect.h"

namespace rookie::nle {
namespace {

std::string render_role_id(const std::string& type_id) {
    constexpr std::string_view builtin_prefix = "rookie.";
    const bool is_effect = type_id.starts_with("rookie.effect.");
    const bool is_transition = type_id.starts_with("rookie.transition.");
    if (!type_id.starts_with(builtin_prefix) || (!is_effect && !is_transition)) {
        return type_id;
    }
    return "rookie.render." + type_id.substr(builtin_prefix.size());
}

std::int64_t int_param(const ParamSet& params, const std::string& name, std::int64_t fallback = 0) {
    const auto iterator = params.constants.find(name);
    if (iterator == params.constants.end()) {
        return fallback;
    }
    if (const auto* value = std::get_if<std::int64_t>(&iterator->second)) {
        return *value;
    }
    if (const auto* value = std::get_if<float>(&iterator->second)) {
        return static_cast<std::int64_t>(*value);
    }
    if (const auto* value = std::get_if<bool>(&iterator->second)) {
        return *value ? 1 : 0;
    }
    return fallback;
}

FrameContext make_legacy_context(RenderBatchContext& batch, FrameNumber frame) {
    FrameContext context;
    context.frame = frame;
    context.mode = batch.mode;
    context.cancelled = batch.cancelled ? batch.cancelled() : false;
    context.report = batch.report;
    return context;
}

bool batch_cancelled(const RenderBatchContext& batch) {
    return batch.cancelled && batch.cancelled();
}

void ensure_single_output(RenderBatchContext& batch, std::size_t frames) {
    if (batch.outputs.empty()) {
        batch.outputs.resize(1);
    }
    batch.outputs[0].resize(frames);
}

const FrameData* input_at(const RenderBatchContext& batch, std::size_t port, std::size_t offset) {
    if (port >= batch.inputs.size() || offset >= batch.inputs[port].size()) {
        return nullptr;
    }
    return &batch.inputs[port][offset];
}

class LegacyNodeRenderNode final : public RenderNode {
   public:
    explicit LegacyNodeRenderNode(std::shared_ptr<INode> node) : node_(std::move(node)) {
        if (node_ == nullptr) {
            return;
        }
        input_slots_.reserve(static_cast<std::size_t>(node_->input_count()));
        for (int port = 0; port < node_->input_count(); ++port) {
            input_slots_.push_back(ResourceSlot{node_->id(), port + 1});
        }
    }

    base::Status prepare(const RenderPrepareContext& context) override {
        (void)context;
        return base::Status::success();
    }

    base::Status render_batch(RenderBatchContext& context) override {
        if (node_ == nullptr) {
            return base::Status::error(base::ErrorCode::kInternal, "legacy render node is missing");
        }
        const std::size_t frames = static_cast<std::size_t>(context.range.duration);
        ensure_single_output(context, frames);
        for (std::size_t offset = 0; offset < frames; ++offset) {
            if (batch_cancelled(context)) {
                return base::Status::error(base::ErrorCode::kCancelled, "render batch cancelled");
            }
            FrameContext frame_context = make_legacy_context(
                context, context.range.start + static_cast<FrameNumber>(offset));
            for (std::size_t port = 0; port < input_slots_.size(); ++port) {
                const ResourceSlot& slot = input_slots_[port];
                if (const FrameData* input = input_at(context, port, offset); input != nullptr) {
                    frame_context.slots[slot] = *input;
                } else if (port < context.inputs.size() && !context.inputs[port].empty()) {
                    frame_context.slots[slot] = context.inputs[port].front();
                }
                const base::Status bound = node_->bind_input(static_cast<int>(port), slot);
                if (!bound.ok()) {
                    return bound;
                }
            }
            node_->execute(frame_context);
            const auto output = frame_context.slots.find(ResourceSlot{node_->id(), 0});
            if (output != frame_context.slots.end()) {
                context.outputs[0][offset] = output->second;
            }
        }
        return base::Status::success();
    }

    ContentSignature content_signature() const override {
        return node_ == nullptr ? ContentSignature{} : node_->content_signature();
    }

    GpuWorkDesc gpu_work() const override {
        return node_ == nullptr ? GpuWorkDesc{} : node_->gpu_work();
    }

   private:
    std::shared_ptr<INode> node_;
    std::vector<ResourceSlot> input_slots_{};
};

class TransitionRenderNode final : public RenderNode {
   public:
    base::Status prepare(const RenderPrepareContext& context) override {
        type_id_ = context.type_id;
        type_version_ = context.type_version;
        mapper_ = context.mapper;
        mix_start_ = int_param(context.params, "mix_start", 0);
        mix_duration_ = int_param(context.params, "mix_duration", 0);
        kind_value_ = int_param(context.params, "transition_kind",
                                static_cast<std::int64_t>(TransKind::CrossDissolve));
        output_desc_ = context.output_desc;
        if (mix_duration_ <= 0) {
            mix_duration_ = static_cast<FrameNumber>(context.clip_range.duration);
        }
        return base::Status::success();
    }

    base::Status render_batch(RenderBatchContext& context) override {
        const std::size_t frames = static_cast<std::size_t>(context.range.duration);
        ensure_single_output(context, frames);
        if (!renderer_.has_value()) {
            auto created = TransitionRenderer::create(AlgorithmBackendKind::Auto);
            if (!created.ok()) {
                return created.status();
            }
            renderer_.emplace(std::move(created).value());
        }
        for (std::size_t offset = 0; offset < frames; ++offset) {
            if (batch_cancelled(context)) {
                return base::Status::error(base::ErrorCode::kCancelled, "render batch cancelled");
            }
            const FrameNumber frame = context.range.start + static_cast<FrameNumber>(offset);
            const FrameNumber local_frame = mapper_.map(frame);
            const FrameRange mix_range{mix_start_, mix_duration_};
            const FrameData* previous = input_at(context, 0, offset);
            const FrameData* next = input_at(context, 1, offset);
            if (!mix_range.contains(local_frame)) {
                const FrameData* passthrough = previous != nullptr ? previous : next;
                if (passthrough != nullptr) {
                    context.outputs[0][offset] = *passthrough;
                }
                continue;
            }
            if (previous == nullptr && next == nullptr) {
                continue;
            }
            FrameData output;
            if (previous == nullptr) {
                output = *next;
            } else if (next == nullptr) {
                output = *previous;
            } else {
                TransitionRequest request;
                request.previous = previous;
                request.next = next;
                request.kind = static_cast<TransKind>(kind_value_);
                request.progress = static_cast<float>(local_frame - mix_range.start) /
                                   static_cast<float>(mix_range.duration);
                const base::Status rendered = renderer_->render(request, output);
                if (!rendered.ok()) {
                    return rendered;
                }
                output.desc = output_desc_;
                ContentHasher hasher;
                hasher.add_u64(output.content_signature.hi);
                hasher.add_u64(output.content_signature.lo);
                hasher.add_i64(local_frame);
                hasher.add_u64(static_cast<std::uint64_t>(kind_value_));
                output.content_signature = hasher.finish();
            }
            output.desc = output_desc_;
            context.outputs[0][offset] = std::move(output);
        }
        return base::Status::success();
    }

    ContentSignature content_signature() const override {
        ContentHasher hasher;
        hasher.add_string(type_id_.empty() ? std::string("transition_node") : type_id_);
        hasher.add_u64(type_version_);
        hasher.add_i64(mix_start_);
        hasher.add_i64(mix_duration_);
        hasher.add_i64(kind_value_);
        hasher.add_u64(mapper_.signature().hi);
        hasher.add_u64(mapper_.signature().lo);
        hash_port_desc(hasher, output_desc_);
        return hasher.finish();
    }

    GpuWorkDesc gpu_work() const override {
        GpuWorkDesc work;
        work.kind = GpuWorkKind::Render;
        work.outputs = {ResourceSlot{NodeId{}, 0}};
        work.required_caps = kGpuCapRender;
        return work;
    }

   private:
    std::string type_id_{};
    std::uint32_t type_version_{1};
    FrameMapper mapper_{};
    FrameNumber mix_start_{0};
    FrameNumber mix_duration_{0};
    std::int64_t kind_value_{static_cast<std::int64_t>(TransKind::CrossDissolve)};
    PortDesc output_desc_{};
    std::optional<TransitionRenderer> renderer_{};
};

void register_role_descriptor(NodeRegistry& registry, std::string type_id, std::string label,
                              std::string category, std::vector<NodeSocketDescriptor> inputs,
                              std::vector<NodeSocketDescriptor> outputs,
                              std::vector<std::string> tags) {
    NodeDescriptor descriptor;
    descriptor.type_id = std::move(type_id);
    descriptor.version = 1;
    descriptor.tier = NodeTier::Render;
    descriptor.display_name = std::move(label);
    descriptor.category = std::move(category);
    descriptor.tags = std::move(tags);
    descriptor.inputs = std::move(inputs);
    descriptor.outputs = std::move(outputs);
    descriptor.export_supported = true;
    descriptor.preview_supported = true;
    (void)registry.register_descriptor(std::move(descriptor), "builtin");
}

}  // namespace

void register_builtin_render_nodes(NodeRegistry& registry) {
    register_role_descriptor(registry, "rookie.render.clip_source", "Clip Source", "Source", {},
                             {NodeSocketDescriptor{"Out", SocketType::Media, false}}, {"source"});
    register_role_descriptor(registry, "rookie.render.decoder", "Video Decoder", "Decoder",
                             {NodeSocketDescriptor{"In", SocketType::Media, false}},
                             {NodeSocketDescriptor{"Out", SocketType::Media, false}}, {"decoder"});
    register_role_descriptor(registry, "rookie.render.encoder", "Encoder", "Sink",
                             {NodeSocketDescriptor{"In", SocketType::Media, false}}, {},
                             {"sink", "encoder"});
    register_role_descriptor(registry, "rookie.render.composite", "Compositor", "Composite",
                             {NodeSocketDescriptor{"In", SocketType::Media, true}},
                             {NodeSocketDescriptor{"Out", SocketType::Media, false}},
                             {"composite"});
    register_role_descriptor(registry, "rookie.render.convert", "Convert", "Convert",
                             {NodeSocketDescriptor{"In", SocketType::Media, false}},
                             {NodeSocketDescriptor{"Out", SocketType::Media, false}}, {"convert"});
    register_role_descriptor(registry, "rookie.render.output", "Output", "Sink",
                             {NodeSocketDescriptor{"In", SocketType::Media, false}}, {}, {"sink"});

    for (const EffectDescriptor& effect : effect_catalog()) {
        const std::string type_id = render_role_id(effect_modifier_type_id(effect));
        std::vector<std::string> tags = effect.tags;
        tags.push_back("effect");
        if (!registry
                 .register_descriptor(make_effect_descriptor(effect, type_id, std::move(tags)),
                                      "builtin")
                 .ok()) {
            continue;
        }
        const EffectType kind = effect.type;
        const std::uint32_t version = effect.type_version;
        (void)registry.register_render_factory(
            type_id, version,
            [type_id, kind, version](
                const RenderPrepareContext& context) -> base::Result<std::unique_ptr<RenderNode>> {
                Effect value;
                value.id = context.id;
                value.type = kind;
                value.type_id = type_id;
                value.type_version = version;
                value.params = context.params;
                value.active_range = context.active_range;
                std::shared_ptr<INode> node;
                if (kind == EffectType::Sticker) {
                    node = std::make_shared<StickerNode>(context.id, std::move(value),
                                                         context.clip_range, context.output_desc,
                                                         context.mapper);
                } else {
                    node = std::make_shared<EffectNode>(context.id, std::move(value),
                                                        context.clip_range, context.output_desc,
                                                        context.mapper);
                }
                return std::unique_ptr<RenderNode>(
                    std::make_unique<LegacyNodeRenderNode>(std::move(node)));
            });
    }

    for (const TransitionDescriptor& transition : transition_catalog()) {
        const std::string type_id = render_role_id(transition_modifier_type_id(transition));
        std::vector<std::string> tags = transition.tags;
        tags.push_back("transition");
        if (!registry
                 .register_descriptor(
                     make_transition_descriptor(transition, type_id, std::move(tags)), "builtin")
                 .ok()) {
            continue;
        }
        (void)registry.register_render_factory(
            type_id, transition.type_version,
            [](const RenderPrepareContext&) -> base::Result<std::unique_ptr<RenderNode>> {
                return std::unique_ptr<RenderNode>(std::make_unique<TransitionRenderNode>());
            });
    }
}

std::string builtin_render_effect_type_id(const std::string& modifier_id) {
    return render_role_id(modifier_id);
}

std::string builtin_render_transition_type_id(const std::string& transition_id) {
    return render_role_id(transition_id);
}

}  // namespace rookie::nle
