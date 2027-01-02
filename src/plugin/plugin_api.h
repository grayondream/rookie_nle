#ifndef ROOKIE_NLE_PLUGIN_API_H
#define ROOKIE_NLE_PLUGIN_API_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ROOKIE_PLUGIN_ABI_VERSION 1u

typedef enum RookieNodeTierC {
    ROOKIE_NODE_TIER_CLIP = 0,
    ROOKIE_NODE_TIER_PROCESSING = 1,
    ROOKIE_NODE_TIER_RENDER = 2,
    ROOKIE_NODE_TIER_ACTION = 3,
} RookieNodeTierC;

typedef enum RookieParamTypeC {
    ROOKIE_PARAM_INT = 0,
    ROOKIE_PARAM_FLOAT = 1,
    ROOKIE_PARAM_BOOL = 2,
    ROOKIE_PARAM_STRING = 3,
} RookieParamTypeC;

typedef struct RookieSocketDescC {
    const char* name;
    uint32_t type;
    uint8_t is_field;
} RookieSocketDescC;

typedef struct RookieParamDescC {
    const char* id;
    const char* label;
    uint32_t type;
    int64_t default_int;
    float default_float;
    uint8_t default_bool;
    const char* default_string;
    uint8_t has_min;
    uint8_t has_max;
    double min_value;
    double max_value;
    double step;
    uint8_t animatable;
} RookieParamDescC;

typedef struct RookieNodeDescC {
    const char* type_id;
    uint32_t type_version;
    uint32_t tier;
    const char* display_name;
    const char* category;
    const RookieSocketDescC* inputs;
    uint32_t input_count;
    const RookieSocketDescC* outputs;
    uint32_t output_count;
    const RookieParamDescC* params;
    uint32_t param_count;
    uint64_t resource_mask;
    uint8_t deterministic;
    uint8_t preview_supported;
    uint8_t export_supported;
} RookieNodeDescC;

typedef struct RookieRenderFrameC {
    uint8_t* data;
    size_t byte_size;
    int64_t source_frame;
    uint32_t width;
    uint32_t height;
    uint32_t pixel_format;
    uint8_t transparent;
} RookieRenderFrameC;

typedef struct RookieRenderBatchC {
    int64_t range_start;
    int64_t range_duration;
    uint32_t mode;
    uint32_t input_count;
    const RookieRenderFrameC* const* inputs;
    uint32_t* input_frame_counts;
    uint32_t output_count;
    RookieRenderFrameC* const* outputs;
    uint32_t* output_frame_counts;
} RookieRenderBatchC;

typedef struct RookieRenderOpsC {
    void* (*create)(void);
    void (*destroy)(void* handle);
    int32_t (*prepare)(void* handle, const char* type_id, uint32_t type_version);
    int32_t (*render_batch)(void* handle, RookieRenderBatchC* batch);
    uint64_t (*content_signature)(const void* handle);
} RookieRenderOpsC;

typedef struct RookieRenderEntryC {
    const char* type_id;
    uint32_t type_version;
    RookieRenderOpsC ops;
} RookieRenderEntryC;

typedef struct RookieArtifactC {
    const char* schema;
    const uint8_t* bytes;
    size_t size;
} RookieArtifactC;

typedef void (*RookieTaskProgressFn)(void* user, int32_t state, int64_t frame, int64_t total,
                                     const char* message);

typedef struct RookieTaskExecC {
    int64_t range_start;
    int64_t range_duration;
    const RookieArtifactC* inputs;
    uint32_t input_count;
    RookieArtifactC* output;
    RookieTaskProgressFn on_progress;
    void* progress_user;
    int32_t (*is_cancelled)(void* user);
    void* cancel_user;
} RookieTaskExecC;

typedef struct RookieTaskOpsC {
    void* (*create)(void);
    void (*destroy)(void* handle);
    int32_t (*execute)(void* handle, RookieTaskExecC* exec);
    void (*cancel)(void* handle);
    void (*free_buffer)(void* pointer);
} RookieTaskOpsC;

typedef struct RookieTaskEntryC {
    const char* type_id;
    uint32_t type_version;
    RookieTaskOpsC ops;
} RookieTaskEntryC;

typedef struct RookiePluginManifest {
    uint32_t struct_size;
    uint32_t abi_version;
    const char* plugin_id;
    const char* plugin_version;
    const RookieNodeDescC* nodes;
    uint32_t node_count;
    const void* clip_entries;
    uint32_t clip_count;
    const void* render_entries;
    uint32_t render_count;
    const void* task_entries;
    uint32_t task_count;
} RookiePluginManifest;

typedef uint32_t (*RookiePluginAbiVersionFn)(void);
typedef const RookiePluginManifest* (*RookiePluginManifestFn)(void);

#ifdef __cplusplus
}
#endif

#endif  // ROOKIE_NLE_PLUGIN_API_H
