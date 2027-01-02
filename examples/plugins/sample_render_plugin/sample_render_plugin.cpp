#include <cstddef>
#include <cstdint>

#include "plugin/plugin_api.h"

namespace {

int32_t sample_prepare(void*, const char*, std::uint32_t) {
    return 0;
}

int32_t sample_render_batch(void*, RookieRenderBatchC* batch) {
    if (batch == nullptr || batch->input_count == 0 || batch->output_count == 0 ||
        batch->inputs == nullptr || batch->outputs == nullptr || batch->inputs[0] == nullptr ||
        batch->outputs[0] == nullptr) {
        return 1;
    }
    const RookieRenderFrameC& source = *batch->inputs[0];
    RookieRenderFrameC& destination = *batch->outputs[0];
    if (source.data == nullptr || destination.data == nullptr ||
        destination.byte_size < source.byte_size) {
        return 2;
    }
    for (std::size_t index = 0; index < source.byte_size; ++index) {
        destination.data[index] = source.data[index];
    }
    if (batch->output_frame_counts != nullptr) {
        batch->output_frame_counts[0] =
            batch->input_frame_counts != nullptr ? batch->input_frame_counts[0] : 0;
    }
    return 0;
}

const RookieSocketDescC kInputs[] = {
    {"In", 0, 0},
};
const RookieSocketDescC kOutputs[] = {
    {"Out", 0, 0},
};
const RookieNodeDescC kNodes[] = {
    {
        "sample.render.passthrough",
        1,
        ROOKIE_NODE_TIER_RENDER,
        "Sample Render Passthrough",
        "Sample",
        kInputs,
        1,
        kOutputs,
        1,
        nullptr,
        0,
        0,
        1,
        1,
        1,
    },
};
const RookieRenderOpsC kSampleRenderOps = {
    nullptr, nullptr, sample_prepare, sample_render_batch, nullptr,
};
const RookieRenderEntryC kRenderEntries[] = {
    {"sample.render.passthrough", 1, kSampleRenderOps},
};
const RookiePluginManifest kManifest = {
    sizeof(RookiePluginManifest),
    ROOKIE_PLUGIN_ABI_VERSION,
    "sample.render",
    "0.1.0",
    kNodes,
    1,
    nullptr,
    0,
    kRenderEntries,
    1,
    nullptr,
    0,
};

}  // namespace

extern "C" {

std::uint32_t rookie_plugin_abi_version() {
    return ROOKIE_PLUGIN_ABI_VERSION;
}

const RookiePluginManifest* rookie_plugin_manifest() {
    return &kManifest;
}
}
