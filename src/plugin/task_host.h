#pragma once

#include <cstdint>
#include <functional>
#include <memory>

#include "nle/types.h"
#include "persist/sqlite_store.h"
#include "timeline/timeline.h"

namespace rookie::nle {

struct TaskHostServices {
    void* session_context{nullptr};
    std::function<std::shared_ptr<SqliteStore>()> store{};
    std::function<Timeline()> timeline_snapshot{};
    std::function<void(const AudioBuffer&)> submit_audio{};
    std::function<std::int64_t()> played_audio_samples{};
};

struct TaskInitializeContext {
    NodeId id{};
    std::string type_id{};
    std::uint32_t version{1};
    ParamSet params{};
    TaskHostServices* host{nullptr};
};

}  // namespace rookie::nle
