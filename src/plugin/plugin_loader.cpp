#include "plugin/plugin_loader.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>

#include "plugin/plugin_render_node.h"
#include "plugin/plugin_task_node.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace rookie::nle {
namespace {

void* open_library(const std::filesystem::path& path) {
#if defined(_WIN32)
    return reinterpret_cast<void*>(LoadLibraryW(path.wstring().c_str()));
#else
    return dlopen(path.generic_string().c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
}

void close_library(void* handle) {
    if (handle == nullptr) {
        return;
    }
#if defined(_WIN32)
    FreeLibrary(reinterpret_cast<HMODULE>(handle));
#else
    dlclose(handle);
#endif
}

void* lookup_symbol(void* handle, const char* name) {
#if defined(_WIN32)
    return reinterpret_cast<void*>(GetProcAddress(reinterpret_cast<HMODULE>(handle), name));
#else
    return dlsym(handle, name);
#endif
}

std::string library_error() {
#if defined(_WIN32)
    return "LoadLibrary failed";
#else
    const char* error = dlerror();
    return error != nullptr ? std::string(error) : std::string("dlopen failed");
#endif
}

PluginDiagnostic make_diagnostic(const std::filesystem::path& path, std::string plugin_id,
                                 base::ErrorCode code, std::string message) {
    PluginDiagnostic diagnostic;
    diagnostic.path = path.generic_string();
    diagnostic.plugin_id = std::move(plugin_id);
    diagnostic.code = std::string(base::to_string(code));
    diagnostic.message = std::move(message);
    return diagnostic;
}

ParamDescriptor convert_param(const RookieParamDescC& source) {
    if (source.id == nullptr) {
        return {};
    }
    ParamDescriptor param;
    param.id = source.id;
    param.label = source.label != nullptr ? source.label : source.id;
    switch (source.type) {
        case ROOKIE_PARAM_INT:
            param.type = ParamValueType::Int;
            param.default_value = source.default_int;
            break;
        case ROOKIE_PARAM_FLOAT:
            param.type = ParamValueType::Float;
            param.default_value = source.default_float;
            break;
        case ROOKIE_PARAM_BOOL:
            param.type = ParamValueType::Bool;
            param.default_value = source.default_bool != 0;
            break;
        case ROOKIE_PARAM_STRING:
            param.type = ParamValueType::String;
            param.default_value = source.default_string != nullptr
                                      ? std::string(source.default_string)
                                      : std::string{};
            break;
        default:
            return {};
    }
    if (source.has_min != 0) {
        param.min = source.min_value;
    }
    if (source.has_max != 0) {
        param.max = source.max_value;
    }
    param.step = source.step;
    param.animatable = source.animatable != 0;
    return param;
}

SocketType convert_socket_type(std::uint32_t raw) {
    switch (raw) {
        case 0:
            return SocketType::Media;
        case 1:
            return SocketType::Audio;
        case 2:
            return SocketType::Subtitle;
        case 3:
            return SocketType::Mask;
        case 4:
            return SocketType::Float;
        case 5:
            return SocketType::Int;
        case 6:
            return SocketType::Vector;
        case 7:
            return SocketType::Color;
        case 8:
            return SocketType::String;
        case 9:
            return SocketType::Bool;
        case 10:
            return SocketType::Field;
        default:
            return SocketType::Media;
    }
}

NodeTier convert_tier(std::uint32_t raw) {
    switch (raw) {
        case ROOKIE_NODE_TIER_CLIP:
            return NodeTier::Clip;
        case ROOKIE_NODE_TIER_PROCESSING:
            return NodeTier::Processing;
        case ROOKIE_NODE_TIER_RENDER:
            return NodeTier::Render;
        case ROOKIE_NODE_TIER_ACTION:
            return NodeTier::Action;
        default:
            return NodeTier::Render;
    }
}

}  // namespace

base::Status validate_plugin_manifest(const RookiePluginManifest& manifest) {
    if (manifest.struct_size != sizeof(RookiePluginManifest)) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "plugin manifest struct size mismatch");
    }
    if (manifest.abi_version != ROOKIE_PLUGIN_ABI_VERSION) {
        return base::Status::error(base::ErrorCode::kNotSupported,
                                   "plugin ABI version is not supported");
    }
    if (manifest.plugin_id == nullptr || manifest.plugin_id[0] == '\0') {
        return base::Status::error(base::ErrorCode::kInvalidArgument, "plugin id is missing");
    }
    if (manifest.node_count > 0 && manifest.nodes == nullptr) {
        return base::Status::error(base::ErrorCode::kInvalidArgument,
                                   "plugin node table is missing");
    }
    return base::Status::success();
}

struct PluginHost::LoadedLibrary {
    std::filesystem::path path{};
    std::string plugin_id{};
    void* handle{nullptr};
    ~LoadedLibrary() {
        close_library(handle);
    }
};

void PluginHost::add_diagnostic(PluginDiagnostic diagnostic) {
    const std::lock_guard<std::mutex> lock(mutex_);
    diagnostics_.push_back(std::move(diagnostic));
}

PluginHost::PluginHost(std::shared_ptr<NodeRegistry> registry) : registry_(std::move(registry)) {}

PluginHost::~PluginHost() = default;

base::Status PluginHost::load_directories(const std::vector<std::filesystem::path>& directories) {
    base::Status last_error = base::Status::success();
    for (const std::filesystem::path& directory : directories) {
        std::error_code error;
        if (!std::filesystem::exists(directory, error) || error ||
            !std::filesystem::is_directory(directory, error) || error) {
            diagnostics_.push_back(make_diagnostic(directory, {}, base::ErrorCode::kNotFound,
                                                   "plugin directory does not exist"));
            last_error =
                base::Status::error(base::ErrorCode::kNotFound, "plugin directory does not exist");
            continue;
        }
        std::vector<std::filesystem::path> files;
        for (std::filesystem::directory_iterator iterator(
                 directory, std::filesystem::directory_options::skip_permission_denied, error);
             !error && iterator != std::filesystem::directory_iterator();
             iterator.increment(error)) {
            if (!iterator->is_regular_file(error) || error) {
                continue;
            }
            const std::string extension = iterator->path().extension().string();
            if (extension == ".so" || extension == ".dylib" || extension == ".dll") {
                files.push_back(iterator->path());
            }
        }
        std::sort(files.begin(), files.end());
        for (const std::filesystem::path& file : files) {
            const base::Status loaded = load_file(file);
            if (!loaded.ok()) {
                last_error = loaded;
            }
        }
    }
    return last_error;
}

base::Status PluginHost::load_file(const std::filesystem::path& path) {
    const std::lock_guard<std::mutex> lock(mutex_);
    void* handle = open_library(path);
    if (handle == nullptr) {
        const std::string message = "failed to open plugin library: " + library_error();
        diagnostics_.push_back(make_diagnostic(path, {}, base::ErrorCode::kIoError, message));
        return base::Status::error(base::ErrorCode::kIoError, message);
    }
    auto fail = [&](base::ErrorCode code, std::string message,
                    std::string plugin_id = {}) -> base::Status {
        close_library(handle);
        diagnostics_.push_back(make_diagnostic(path, std::move(plugin_id), code, message));
        return base::Status::error(code, message);
    };

    auto abi_function = reinterpret_cast<RookiePluginAbiVersionFn>(
        lookup_symbol(handle, "rookie_plugin_abi_version"));
    if (abi_function == nullptr) {
        return fail(base::ErrorCode::kNotFound, "plugin does not export rookie_plugin_abi_version");
    }
    const std::uint32_t abi = abi_function();
    if (abi != ROOKIE_PLUGIN_ABI_VERSION) {
        return fail(base::ErrorCode::kNotSupported, "plugin ABI version is not supported");
    }
    auto manifest_function =
        reinterpret_cast<RookiePluginManifestFn>(lookup_symbol(handle, "rookie_plugin_manifest"));
    if (manifest_function == nullptr) {
        return fail(base::ErrorCode::kNotFound, "plugin does not export rookie_plugin_manifest");
    }
    const RookiePluginManifest* manifest = manifest_function();
    if (manifest == nullptr) {
        return fail(base::ErrorCode::kInvalidArgument, "plugin manifest is null");
    }
    const base::Status valid = validate_plugin_manifest(*manifest);
    if (!valid.ok()) {
        return fail(valid.code(), valid.message(),
                    manifest->plugin_id != nullptr ? manifest->plugin_id : "");
    }
    const std::string plugin_id = manifest->plugin_id;
    const std::string tag = "plugin:" + plugin_id + ":" + path.generic_string();
    for (std::uint32_t index = 0; index < manifest->node_count; ++index) {
        const RookieNodeDescC& source = manifest->nodes[index];
        if (source.type_id == nullptr || source.type_id[0] == '\0') {
            registry_->remove_plugin(tag);
            return fail(base::ErrorCode::kInvalidArgument, "plugin node type id is missing",
                        plugin_id);
        }
        NodeDescriptor descriptor;
        descriptor.type_id = source.type_id;
        descriptor.version = source.type_version;
        descriptor.tier = convert_tier(source.tier);
        descriptor.display_name =
            source.display_name != nullptr ? source.display_name : source.type_id;
        descriptor.category = source.category != nullptr ? source.category : "";
        descriptor.resource_mask = source.resource_mask;
        descriptor.deterministic = source.deterministic != 0;
        descriptor.preview_supported = source.preview_supported != 0;
        descriptor.export_supported = source.export_supported != 0;
        for (std::uint32_t port = 0; port < source.input_count; ++port) {
            if (source.inputs == nullptr || source.inputs[port].name == nullptr) {
                registry_->remove_plugin(tag);
                return fail(base::ErrorCode::kInvalidArgument,
                            "plugin input port description is invalid", plugin_id);
            }
            NodeSocketDescriptor socket;
            socket.name = source.inputs[port].name;
            socket.type = convert_socket_type(source.inputs[port].type);
            socket.is_field = source.inputs[port].is_field != 0;
            descriptor.inputs.push_back(std::move(socket));
        }
        for (std::uint32_t port = 0; port < source.output_count; ++port) {
            if (source.outputs == nullptr || source.outputs[port].name == nullptr) {
                registry_->remove_plugin(tag);
                return fail(base::ErrorCode::kInvalidArgument,
                            "plugin output port description is invalid", plugin_id);
            }
            NodeSocketDescriptor socket;
            socket.name = source.outputs[port].name;
            socket.type = convert_socket_type(source.outputs[port].type);
            socket.is_field = source.outputs[port].is_field != 0;
            descriptor.outputs.push_back(std::move(socket));
        }
        for (std::uint32_t parameter = 0; parameter < source.param_count; ++parameter) {
            if (source.params == nullptr) {
                registry_->remove_plugin(tag);
                return fail(base::ErrorCode::kInvalidArgument, "plugin param table is missing",
                            plugin_id);
            }
            ParamDescriptor param = convert_param(source.params[parameter]);
            if (param.id.empty()) {
                registry_->remove_plugin(tag);
                return fail(base::ErrorCode::kInvalidArgument,
                            "plugin parameter description is invalid", plugin_id);
            }
            descriptor.params.push_back(std::move(param));
        }
        const base::Status registered_status =
            registry_->register_descriptor(std::move(descriptor), tag);
        if (!registered_status.ok()) {
            registry_->remove_plugin(tag);
            return fail(registered_status.code(), registered_status.message(), plugin_id);
        }
    }

    const RookieRenderEntryC* render_entries =
        static_cast<const RookieRenderEntryC*>(manifest->render_entries);
    if (manifest->render_count > 0 && render_entries == nullptr) {
        registry_->remove_plugin(tag);
        return fail(base::ErrorCode::kInvalidArgument, "plugin render entry table is missing",
                    plugin_id);
    }
    for (std::uint32_t index = 0; index < manifest->render_count; ++index) {
        const RookieRenderEntryC& entry = render_entries[index];
        if (entry.type_id == nullptr || entry.type_id[0] == '\0') {
            registry_->remove_plugin(tag);
            return fail(base::ErrorCode::kInvalidArgument, "plugin render type id is missing",
                        plugin_id);
        }
        const std::string type_id = entry.type_id;
        const std::uint32_t version = entry.type_version;
        const base::Status registered = registry_->register_render_factory(
            type_id, version,
            [type_id, version, ops = entry.ops](
                const RenderPrepareContext&) -> base::Result<std::unique_ptr<RenderNode>> {
                return std::unique_ptr<RenderNode>(
                    std::make_unique<PluginRenderNode>(type_id, version, ops));
            });
        if (!registered.ok()) {
            registry_->remove_plugin(tag);
            return fail(registered.code(), registered.message(), plugin_id);
        }
    }

    const RookieTaskEntryC* task_entries =
        static_cast<const RookieTaskEntryC*>(manifest->task_entries);
    if (manifest->task_count > 0 && task_entries == nullptr) {
        registry_->remove_plugin(tag);
        return fail(base::ErrorCode::kInvalidArgument, "plugin task entry table is missing",
                    plugin_id);
    }
    for (std::uint32_t index = 0; index < manifest->task_count; ++index) {
        const RookieTaskEntryC& entry = task_entries[index];
        if (entry.type_id == nullptr || entry.type_id[0] == '\0') {
            registry_->remove_plugin(tag);
            return fail(base::ErrorCode::kInvalidArgument, "plugin task type id is missing",
                        plugin_id);
        }
        const std::string type_id = entry.type_id;
        const std::uint32_t version = entry.type_version;
        const base::Status registered = registry_->register_task_factory(
            type_id, version, [type_id, version, ops = entry.ops](const TaskInitializeContext&) {
                return base::Result<std::unique_ptr<TaskNode>>(std::unique_ptr<TaskNode>(
                    std::make_unique<PluginTaskNode>(type_id, version, ops)));
            });
        if (!registered.ok()) {
            registry_->remove_plugin(tag);
            return fail(registered.code(), registered.message(), plugin_id);
        }
    }

    auto library = std::make_unique<LoadedLibrary>();
    library->path = path;
    library->plugin_id = plugin_id;
    library->handle = handle;
    libraries_.push_back(std::move(library));
    return base::Status::success();
}

}  // namespace rookie::nle
