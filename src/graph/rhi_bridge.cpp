#include "graph/rhi_bridge.h"

#include "rhi_c.h"

namespace rookie::nle {
namespace {

RhiCapabilitySnapshot query_rhi() {
    RhiCapabilitySnapshot snapshot;
    rhi_device_desc_t desc{};
    desc.struct_size = sizeof(desc);
    desc.backend = RHI_BACKEND_AUTO;
    desc.app_name = "rookie_nle";
    rhi_device_t device = rhi_device_create(&desc);
    if (device == nullptr) {
        char error[512] = {};
        rhi_get_last_error(error, sizeof(error));
        snapshot.error = error[0] != '\0' ? error : "no RHI device available";
        return snapshot;
    }
    snapshot.available = true;
    const char* name = rhi_device_get_name(device);
    snapshot.device_name = name != nullptr ? name : "";
    snapshot.backend = rhi_device_get_backend(device);
    snapshot.bindless_caps = rhi_device_get_bindless_caps(device);
    snapshot.modern_caps = rhi_device_get_modern_caps(device);
    snapshot.external_caps = rhi_device_get_external_caps(device);
    snapshot.indirect_caps = rhi_device_get_indirect_caps(device);
    rhi_device_destroy(device);
    return snapshot;
}

}  // namespace

const RhiCapabilitySnapshot& rhi_capability_snapshot() {
    static const RhiCapabilitySnapshot snapshot = query_rhi();
    return snapshot;
}

}  // namespace rookie::nle
