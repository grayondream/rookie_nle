#pragma once

#include "error/result.h"

struct sqlite3;
struct sqlite3_stmt;

namespace rookie::nle {

struct SqliteApi {
    int (*open_v2)(const char*, ::sqlite3**, int, const char*) = nullptr;
    int (*close)(::sqlite3*) = nullptr;
    const char* (*errmsg)(::sqlite3*) = nullptr;
    int (*exec)(::sqlite3*, const char*, int (*)(void*, int, char**, char**), void*,
                char**) = nullptr;
    void (*free_memory)(void*) = nullptr;
    int (*prepare_v2)(::sqlite3*, const char*, int, ::sqlite3_stmt**, const char**) = nullptr;
    int (*finalize)(::sqlite3_stmt*) = nullptr;
    int (*step)(::sqlite3_stmt*) = nullptr;
    int (*reset)(::sqlite3_stmt*) = nullptr;
    int (*clear_bindings)(::sqlite3_stmt*) = nullptr;
    int (*bind_int64)(::sqlite3_stmt*, int, long long) = nullptr;
    int (*bind_text)(::sqlite3_stmt*, int, const char*, int, void (*)(void*)) = nullptr;
    int (*bind_blob)(::sqlite3_stmt*, int, const void*, int, void (*)(void*)) = nullptr;
    long long (*column_int64)(::sqlite3_stmt*, int) = nullptr;
    const unsigned char* (*column_text)(::sqlite3_stmt*, int) = nullptr;
    const void* (*column_blob)(::sqlite3_stmt*, int) = nullptr;
    int (*column_bytes)(::sqlite3_stmt*, int) = nullptr;
};

[[nodiscard]] base::Result<const SqliteApi*> sqlite_api();

}  // namespace rookie::nle
