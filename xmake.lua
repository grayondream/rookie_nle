set_languages("c++20")
add_rules("mode.debug", "mode.release")
set_warnings("all", "extra", "pedantic")
set_encodings("utf-8")
set_rundir("$(projectdir)")

add_repositories("rookie-repo xmake/repo")

add_requires("spdlog v1.17.0", {configs = {header_only = true}})
add_requires("magic_enum v0.10.0")
add_requires("gtest v1.17.0")
add_requires("ffmpeg 7.1", {
    configs = {
        shared = false,
        gpl = false,
        ffmpeg = false,
        ffprobe = false,
        ffplay = false,
        libdrm = false,
    },
})

local rookie_base_dir = path.join(os.projectdir(), "thirdparty/rookie_base")
set_config("rookie_base_mode", "submodule")
set_config("rookie_base_dir", rookie_base_dir)
-- root library only consumes infer; do not pull its test-only LibTorch or UI stack
set_config("with_libtorch", false)
set_config("with_ui", false)
includes("thirdparty/rookie_rhi")
includes("thirdparty/rookie_infer")

-- Third-party test/app targets are for standalone dependency development only;
-- keep them out of default builds of rookie_nle.
for _, name in ipairs({"rookie_base_tests", "rookie_rhi_tests",
                       "rookie_rhi_fuzzletest", "rookie_tests",
                       "rookie_core", "rookie_ui_logic"}) do
    target(name)
        set_default(false)
end
if has_config("with_opencv") then
    for _, name in ipairs({"rookie_infer", "rookie_app"}) do
        target(name)
            set_default(false)
    end
end
if has_config("with_ui") and has_config("with_opencv") then
    target("rookie_ui")
        set_default(false)
end
if has_config("with_fuzztest") then
    target("rookie_fuzz")
        set_default(false)
end

target("rookie_nle")
    set_kind("shared")
    add_deps("rookie_base", "rookie_rhi")
    if has_config("with_opencv") then
        add_deps("rookie_infer")
        add_defines("ROOKIE_NLE_WITH_INFER=1", {public = true})
    end
    add_includedirs("src", {public = true})
    add_packages("spdlog", "magic_enum", "ffmpeg")
    add_cxflags("-fPIC")
    add_files("src/**.cpp")
    -- Install modular public headers under a single rookie_nle include namespace.
    add_headerfiles(
        "src/nle/nle.h",
        {rootdir = "src/nle", prefixdir = "rookie_nle"})
    add_headerfiles(
        "src/core/*.h",
        "src/timeline/*.h",
        "src/command/*.h",
        "src/graph/*.h",
        "src/schedule/*.h",
        "src/media/*.h",
        "src/cache/*.h",
        "src/persist/migration.h",
        "src/persist/timeline_serializer.h",
        "src/persist/sqlite_store.h",
        "src/persist/timeline_store.h",
        {rootdir = "src", prefixdir = "rookie_nle"})
    set_prefixdir("/", {includedir = "include", libdir = "libs"})
    after_install(function (target)
        os.execv(os.programfile(), {
            "lua",
            "-q",
            path.join(os.projectdir(), "tools", "namespace_headers.lua"),
        }, {
            curdir = os.projectdir(),
            envs = {
                ROOKIE_NLE_HEADER_SRC = path.join(os.projectdir(), "src"),
                ROOKIE_NLE_INCLUDE_ROOT = target:includedir(),
            },
        })
        local srcdir = path.directory(target:targetfile())
        local dstdir = target:libdir()
        os.mkdir(dstdir)
        if is_plat("linux") then
            os.cp(path.join(srcdir, "libdxcompiler.so*"), dstdir)
            os.cp(path.join(srcdir, "libdxil.so*"), dstdir)
        elseif is_plat("windows") then
            os.cp(path.join(srcdir, "dxcompiler.dll"), dstdir)
            os.cp(path.join(srcdir, "dxil.dll"), dstdir)
        end
    end)
    if is_plat("linux") then
        add_rpathdirs("$ORIGIN")
        add_syslinks("uuid", "dl", "pthread")
    end

target("rookie_nle_tests")
    set_kind("binary")
    add_deps("rookie_nle")
    add_includedirs("src", "tests", {public = true})
    add_packages("gtest")
    add_files("tests/**.cpp")
    on_install(function (target)
    end)
