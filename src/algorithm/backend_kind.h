#pragma once

namespace rookie::nle {

enum class AlgorithmBackendKind {
    Auto,
    CPU,
    GPU,
    Infer,
    ThirdParty,
};

}  // namespace rookie::nle
