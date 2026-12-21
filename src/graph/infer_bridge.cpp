#include "graph/infer_bridge.h"

#ifdef ROOKIE_NLE_WITH_INFER
#include "infer/rookie_infer.h"
#endif

namespace rookie::nle {

const InferAbiInfo& infer_abi_info() {
    static const InferAbiInfo info = []() {
        InferAbiInfo result;
#ifdef ROOKIE_NLE_WITH_INFER
        result.abi_version = rookie_infer_abi_version();
        result.linked = result.abi_version > 0;
#else
        result.abi_version = 0;
        result.linked = false;
#endif
        return result;
    }();
    return info;
}

}  // namespace rookie::nle
