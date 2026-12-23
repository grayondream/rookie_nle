-- Rewrite intra-project includes in installed public headers so consumers can use
-- `#include "rookie_nle/nle.h"` with the install prefix include directory.

local source_root = os.getenv("ROOKIE_NLE_HEADER_SRC")
local include_root = os.getenv("ROOKIE_NLE_INCLUDE_ROOT")
assert(source_root and include_root, "namespace_headers: missing arguments")

local files = {}
table.join2(files, os.files(path.join(include_root, "rookie_nle", "*.h")) or {})
table.join2(files, os.files(path.join(include_root, "rookie_nle", "**/*.h")) or {})
assert(#files > 0, "namespace_headers: no installed headers found")

for _, file in ipairs(files) do
    local content = io.readfile(file)
    local rewritten = content:gsub('(#include%s+")([^"]+)(")', function(prefix, target, suffix)
        if target == "error/status.h" or target == "error/result.h" then
            return prefix .. "rookie_nle/base/" .. target .. suffix
        end
        if os.isfile(path.join(source_root, target)) then
            return prefix .. "rookie_nle/" .. target .. suffix
        end
        return prefix .. target .. suffix
    end)
    if rewritten ~= content then
        io.writefile(file, rewritten)
    end
end
