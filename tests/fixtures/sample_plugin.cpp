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
    {"test.render.passthrough", 1, ROOKIE_NODE_TIER_RENDER, "Test Passthrough", "Test",
     kInputs, 1, kOutputs, 1, kParams, 1, 1ULL << 1, 1, 1, 1},
    {"test.effect.tint", 2, ROOKIE_NODE_TIER_RENDER, "Test Tint", "Effect",
     kInputs, 1, kOutputs, 1, kParams, 1, 1ULL << 1, 1, 1, 1},
};

const RookiePluginManifest kManifest = {
    sizeof(RookiePluginManifest),
    ROOKIE_PLUGIN_ABI_VERSION,
    "test.fixture",
    "1.0.0",
    kNodes,
    2,
    nullptr,
    0,
    nullptr,
    0,
    nullptr,
    0,
};

}  // namespace

extern "C" {

__attribute__((visibility("default"))) uint32_t rookie_plugin_abi_version(void) {
    return ROOKIE_PLUGIN_ABI_VERSION;
}

__attribute__((visibility("default"))) const RookiePluginManifest* rookie_plugin_manifest(void) {
    return &kManifest;
}

}  // extern "C"
