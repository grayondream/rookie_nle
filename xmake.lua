set_languages("c++20")
add_rules("mode.debug", "mode.release")
set_warnings("all", "extra", "pedantic")
set_encodings("utf-8")
set_rundir("$(projectdir)")

add_repositories("rookie-repo xmake/repo")

add_requires("spdlog v1.17.0", {configs = {header_only = true}})
add_requires("magic_enum v0.10.0")
add_requires("gtest v1.17.0")
add_requires("imgui v1.92.9", {
    configs = {
        sdl2 = true,
        sdl2_renderer = true,
        no_demo_windows = true,
    },
})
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

local shader_source_dir = path.join(os.projectdir(), "src/algorithm/gpu/shaders")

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
    add_defines(format('ROOKIE_NLE_SHADER_DIR="%s"', shader_source_dir))
    add_files("src/**.cpp")
    -- Install only the application-level public API and stable public value types.
    -- Internal engine headers (graph/schedule/persist/codec backends/operations) are not installed.
    add_headerfiles(
        "src/nle/nle.h",
        {rootdir = "src/nle", prefixdir = "rookie_nle"})
    add_headerfiles(
        "src/nle/types.h",
        "src/nle/commands.h",
        "src/nle/services.h",
        "src/nle/session.h",
        "src/core/frame.h",
        "src/core/frame_data.h",
        "src/core/signature.h",
        "src/core/uuid.h",
        "src/core/clip_flags.h",
        "src/core/media_value.h",
        "src/core/effect_value.h",
        "src/core/codec_value.h",
        {rootdir = "src", prefixdir = "rookie_nle"})
    add_headerfiles(
        "src/plugin/plugin_api.h",
        {rootdir = "src/plugin", prefixdir = "rookie_nle"})
    set_prefixdir("/", {includedir = "include", libdir = "libs"})
    after_install(function (target)
        local base_error_src = path.join(os.projectdir(), "thirdparty/rookie_base/src/error")
        local base_error_dst = path.join(target:includedir(), "rookie_nle/base/error")
        os.mkdir(base_error_dst)
        os.cp(path.join(base_error_src, "status.h"), base_error_dst)
        os.cp(path.join(base_error_src, "result.h"), base_error_dst)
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
        local shader_dstdir = path.join(target:libdir(), "shaders")
        os.mkdir(shader_dstdir)
        for _, shader in ipairs(os.files(path.join(shader_source_dir, "*.hlsl"))) do
            os.cp(shader, shader_dstdir)
        end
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
        add_syslinks("dl", "pthread")
    end

target("rookie_nle_test_plugin")
    set_kind("shared")
    set_default(false)
    add_includedirs("src")
    add_files("tests/fixtures/sample_plugin.cpp")

target("rookie_nle_sample_plugin")
    set_kind("shared")
    set_default(false)
    add_includedirs("src")
    add_files("examples/plugins/sample_render_plugin/sample_render_plugin.cpp")

target("rookie_nle_tests")
    set_kind("binary")
    add_deps("rookie_nle", "rookie_nle_test_plugin")
    add_includedirs("src", "tests", ".", {public = true})
    add_packages("gtest")
    add_files("tests/**.cpp", "demo/demo_controller.cpp")
    on_install(function (target)
    end)

target("rookie_nle_demo")
    set_kind("binary")
    add_deps("rookie_nle")
    add_packages("imgui")
    add_includedirs("src", "demo", ".")
    add_files("demo/**.cpp")
    set_rundir("$(projectdir)")
