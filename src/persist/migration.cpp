#include "persist/migration.h"

#include <algorithm>

namespace rookie::nle {

void MigrationChain::add(Migration migration) {
    migrations_.push_back(std::move(migration));
}

int MigrationChain::current_version() const noexcept {
    int version = kCurrentTimelineSchemaVersion;
    for (const Migration& migration : migrations_) {
        if (migration.to_version > version) {
            version = migration.to_version;
        }
    }
    return version;
}

base::Result<std::vector<std::uint8_t>> MigrationChain::migrate(
    int from_version, std::vector<std::uint8_t> payload) const {
    if (from_version < 0) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "schema version is negative");
    }
    const int target_version = current_version();
    if (from_version > target_version) {
        return base::Status::errorf(
            base::ErrorCode::kNotSupported,
            "schema version {} is newer than supported version {}", from_version,
            target_version);
    }
    int version = from_version;
    while (version < target_version) {
        const auto iterator = std::find_if(
            migrations_.begin(), migrations_.end(),
            [version](const Migration& migration) {
                return migration.from_version == version;
            });
        if (iterator == migrations_.end()) {
            return base::Status::errorf(
                base::ErrorCode::kNotImplemented,
                "no migration registered from schema version {}", version);
        }
        if (iterator->to_version <= version || !iterator->apply) {
            return base::Status::error(base::ErrorCode::kInternal,
                                       "invalid migration registration");
        }
        auto next = iterator->apply(std::move(payload));
        if (!next.ok()) {
            return next.status();
        }
        payload = std::move(next).value();
        version = iterator->to_version;
    }
    return payload;
}

}  // namespace rookie::nle
