#include "persist/sqlite_api.h"

#include <cstring>
#include <dlfcn.h>
#include <memory>
#include <string>

namespace rookie::nle {
namespace {

template <typename T>
bool load_symbol(void* handle, const char* name, T& target) {
    void* symbol = dlsym(handle, name);
    if (symbol == nullptr) {
        return false;
    }
    static_assert(sizeof(T) == sizeof(symbol));
    std::memcpy(&target, &symbol, sizeof(T));
    return true;
}

base::Result<std::unique_ptr<SqliteApi>> load_library() {
    void* handle = dlopen("libsqlite3.so.0", RTLD_LAZY | RTLD_LOCAL);
    if (handle == nullptr) {
        handle = dlopen("libsqlite3.so", RTLD_LAZY | RTLD_LOCAL);
    }
    if (handle == nullptr) {
        const char* error = dlerror();
        return base::Status::errorf(base::ErrorCode::kNotSupported,
                                    "sqlite3 library is unavailable: {}",
                                    error != nullptr ? error : "dlopen failed");
    }
    auto api = std::make_unique<SqliteApi>();
    const bool loaded =
        load_symbol(handle, "sqlite3_open_v2", api->open_v2) &&
        load_symbol(handle, "sqlite3_close", api->close) &&
        load_symbol(handle, "sqlite3_errmsg", api->errmsg) &&
        load_symbol(handle, "sqlite3_exec", api->exec) &&
        load_symbol(handle, "sqlite3_free", api->free_memory) &&
        load_symbol(handle, "sqlite3_prepare_v2", api->prepare_v2) &&
        load_symbol(handle, "sqlite3_finalize", api->finalize) &&
        load_symbol(handle, "sqlite3_step", api->step) &&
        load_symbol(handle, "sqlite3_reset", api->reset) &&
        load_symbol(handle, "sqlite3_clear_bindings", api->clear_bindings) &&
        load_symbol(handle, "sqlite3_bind_int64", api->bind_int64) &&
        load_symbol(handle, "sqlite3_bind_text", api->bind_text) &&
        load_symbol(handle, "sqlite3_bind_blob", api->bind_blob) &&
        load_symbol(handle, "sqlite3_column_int64", api->column_int64) &&
        load_symbol(handle, "sqlite3_column_text", api->column_text) &&
        load_symbol(handle, "sqlite3_column_blob", api->column_blob) &&
        load_symbol(handle, "sqlite3_column_bytes", api->column_bytes);
    if (!loaded) {
        return base::Status::error(base::ErrorCode::kNotSupported,
                                   "sqlite3 library is missing required symbols");
    }
    return api;
}

}  // namespace

base::Result<const SqliteApi*> sqlite_api() {
    static std::unique_ptr<SqliteApi> cached;
    static base::Status load_status = base::Status::success();
    static bool initialized = false;
    if (!initialized) {
        auto loaded = load_library();
        if (loaded.ok()) {
            cached = std::move(loaded).value();
        } else {
            load_status = loaded.status();
        }
        initialized = true;
    }
    if (!load_status.ok()) {
        return load_status;
    }
    return cached.get();
}

}  // namespace rookie::nle
