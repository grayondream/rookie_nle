#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>

#include "plugin/plugin_api.h"

namespace {

const RookieSocketDescC kInputs[] = {
    {"In", 0, 0},
};

const RookieSocketDescC kOutputs[] = {
    {"Out", 0, 0},
};

const RookieParamDescC kParams[] = {
    {"amount", "Amount", ROOKIE_PARAM_FLOAT, 0, 0.5F, 0, nullptr, 0, 1, 0.0, 1.0, 0.01, 1},
};

const RookieNodeDescC kNodes[] = {
    {"test.render.passthrough", 1, ROOKIE_NODE_TIER_RENDER, "Test Passthrough", "Test", kInputs, 1,
     kOutputs, 1, kParams, 1, 1ULL << 1, 1, 1, 1},
    {"test.effect.tint", 2, ROOKIE_NODE_TIER_RENDER, "Test Tint", "Effect", kInputs, 1, kOutputs, 1,
     kParams, 1, 1ULL << 1, 1, 1, 1},
    {"test.render.invert", 1, ROOKIE_NODE_TIER_RENDER, "Test Invert", "Effect", kInputs, 1,
     kOutputs, 1, kParams, 1, 1ULL << 1, 1, 1, 1},
    {"test.task.count_bytes", 1, ROOKIE_NODE_TIER_PROCESSING, "Test Count Bytes", "Task", nullptr,
     0, nullptr, 0, nullptr, 0, 1ULL << 0, 1, 1, 1},
};

std::atomic<int> g_prepare_calls{0};
std::atomic<int> g_render_batch_calls{0};
std::atomic<int> g_render_frame_count{0};

struct InvertState {
    int marker{1};
};

void* invert_create(void) {
    return new InvertState();
}

void invert_destroy(void* handle) {
    delete static_cast<InvertState*>(handle);
}

std::int32_t invert_prepare(void* handle, const char* type_id, std::uint32_t type_version) {
    (void)handle;
    (void)type_id;
    (void)type_version;
    g_prepare_calls.fetch_add(1);
    return 0;
}

std::int32_t invert_render_batch(void* handle, RookieRenderBatchC* batch) {
    (void)handle;
    if (batch == nullptr) {
        return 1;
    }
    g_render_batch_calls.fetch_add(1);
    const std::int64_t duration = batch->range_duration > 0 ? batch->range_duration : 0;
    g_render_frame_count.fetch_add(static_cast<int>(duration));
    if (batch->input_count == 0 || batch->output_count == 0 || batch->inputs == nullptr ||
        batch->outputs == nullptr) {
        return 2;
    }
    const RookieRenderFrameC* input_array = batch->inputs[0];
    RookieRenderFrameC* output_array = batch->outputs[0];
    if (input_array == nullptr || output_array == nullptr) {
        return 3;
    }
    for (std::int64_t offset = 0; offset < duration; ++offset) {
        const RookieRenderFrameC& input = input_array[offset];
        RookieRenderFrameC& output = output_array[offset];
        if (input.data == nullptr || output.data == nullptr) {
            continue;
        }
        const std::size_t bytes = std::min(input.byte_size, output.byte_size);
        const std::size_t pixels = bytes / 4U;
        for (std::size_t pixel = 0; pixel < pixels; ++pixel) {
            const std::size_t index = pixel * 4U;
            output.data[index] = static_cast<std::uint8_t>(255U - input.data[index]);
            output.data[index + 1] = static_cast<std::uint8_t>(255U - input.data[index + 1]);
            output.data[index + 2] = static_cast<std::uint8_t>(255U - input.data[index + 2]);
            output.data[index + 3] = input.data[index + 3];
        }
    }
    return 0;
}

std::uint64_t invert_content_signature(const void* handle) {
    (void)handle;
    return 0x494e564552545f31ULL;
}

const RookieRenderEntryC kRenderEntries[] = {
    {"test.render.invert",
     1,
     {&invert_create, &invert_destroy, &invert_prepare, &invert_render_batch,
      &invert_content_signature}},
};

struct CountTaskState {
    std::atomic<bool> cancelled{false};
};

void* count_task_create(void) {
    return new CountTaskState();
}

void count_task_destroy(void* handle) {
    delete static_cast<CountTaskState*>(handle);
}

void count_task_cancel(void* handle) {
    if (handle != nullptr) {
        static_cast<CountTaskState*>(handle)->cancelled.store(true);
    }
}

std::int32_t count_task_execute(void* handle, RookieTaskExecC* exec) {
    if (handle == nullptr || exec == nullptr) {
        return 1;
    }
    auto* state = static_cast<CountTaskState*>(handle);
    if (state->cancelled.load() ||
        (exec->is_cancelled != nullptr && exec->is_cancelled(exec->cancel_user) != 0)) {
        return 2;
    }
    if (exec->on_progress != nullptr) {
        exec->on_progress(exec->progress_user, 1, 0, 1, "counting");
    }
    std::uint64_t total = 0;
    for (std::uint32_t index = 0; index < exec->input_count; ++index) {
        if (exec->inputs != nullptr) {
            total += static_cast<std::uint64_t>(exec->inputs[index].size);
        }
    }
    if (exec->on_progress != nullptr) {
        exec->on_progress(exec->progress_user, 1, 1, 1, "counted");
    }
    auto* output = new std::uint8_t[sizeof(std::uint64_t)];
    for (std::size_t byte = 0; byte < sizeof(std::uint64_t); ++byte) {
        output[byte] = static_cast<std::uint8_t>((total >> (byte * 8U)) & 0xFFU);
    }
    if (exec->output != nullptr) {
        exec->output->schema = "count";
        exec->output->bytes = output;
        exec->output->size = sizeof(std::uint64_t);
    } else {
        delete[] output;
    }
    if (exec->on_progress != nullptr) {
        exec->on_progress(exec->progress_user, 3, 1, 1, "done");
    }
    return 0;
}

void count_task_free_buffer(void* pointer) {
    delete[] static_cast<std::uint8_t*>(pointer);
}

const RookieTaskEntryC kTaskEntries[] = {
    {"test.task.count_bytes",
     1,
     {&count_task_create, &count_task_destroy, &count_task_execute, &count_task_cancel,
      &count_task_free_buffer}},
};

const RookiePluginManifest kManifest = {
    sizeof(RookiePluginManifest),
    ROOKIE_PLUGIN_ABI_VERSION,
    "test.fixture",
    "1.0.0",
    kNodes,
    4,
    nullptr,
    0,
    kRenderEntries,
    1,
    kTaskEntries,
    1,
};

}  // namespace

extern "C" {

__attribute__((visibility("default"))) uint32_t rookie_plugin_abi_version(void) {
    return ROOKIE_PLUGIN_ABI_VERSION;
}

__attribute__((visibility("default"))) const RookiePluginManifest* rookie_plugin_manifest(void) {
    return &kManifest;
}

__attribute__((visibility("default"))) int rookie_test_plugin_prepare_count(void) {
    return g_prepare_calls.load();
}

__attribute__((visibility("default"))) int rookie_test_plugin_render_batch_calls(void) {
    return g_render_batch_calls.load();
}

__attribute__((visibility("default"))) int rookie_test_plugin_render_frame_count(void) {
    return g_render_frame_count.load();
}

__attribute__((visibility("default"))) void rookie_test_plugin_reset_render_stats(void) {
    g_prepare_calls.store(0);
    g_render_batch_calls.store(0);
    g_render_frame_count.store(0);
}

}  // extern "C"
