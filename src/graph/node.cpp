#include "graph/node.h"

namespace rookie::nle {

const FrameData* FrameContext::input(const ResourceSlot& slot) const {
    const auto iterator = slots.find(slot);
    if (iterator == slots.end()) {
        return nullptr;
    }
    return &iterator->second;
}

void FrameContext::set_output(const ResourceSlot& slot, FrameData data) {
    slots.insert_or_assign(slot, std::move(data));
}

void FrameContext::record_error(ErrorCategory category, base::ErrorCode code,
                                std::string message, NodeId node) {
    if (report != nullptr) {
        report->errors.push_back(RenderError{category, code, std::move(message), frame, node});
    }
}

NodeBase::NodeBase(NodeId id, int input_count) : id_(id) {
    inputs_.resize(static_cast<std::size_t>(input_count < 0 ? 0 : input_count));
}

base::Status NodeBase::bind_input(int port, const ResourceSlot& slot) {
    if (port < 0 || port >= input_count()) {
        return base::Status::errorf(base::ErrorCode::kInvalidArgument,
                                    "input port {} out of range for node {}", port,
                                    id_.to_string());
    }
    if (slot.is_nil()) {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "input slot is nil");
    }
    inputs_[static_cast<std::size_t>(port)] = slot;
    return base::Status::success();
}

const FrameData* NodeBase::fetch_input(const FrameContext& context, int port) const {
    if (port < 0 || port >= input_count()) {
        return nullptr;
    }
    const ResourceSlot& slot = inputs_[static_cast<std::size_t>(port)];
    if (slot.is_nil()) {
        return nullptr;
    }
    return context.input(slot);
}

void NodeBase::store_output(FrameContext& context, FrameData data) const {
    context.set_output(ResourceSlot{id_, 0}, std::move(data));
}

}  // namespace rookie::nle
