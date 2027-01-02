#pragma once

#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "error/status.h"
#include "nle/types.h"
#include "plugin/node_registry.h"
#include "plugin/plugin_api.h"

namespace rookie::nle {

base::Status validate_plugin_manifest(const RookiePluginManifest& manifest);

class PluginHost {
   public:
    explicit PluginHost(std::shared_ptr<NodeRegistry> registry);
    ~PluginHost();

    PluginHost(const PluginHost&) = delete;
    PluginHost& operator=(const PluginHost&) = delete;

    base::Status load_directories(const std::vector<std::filesystem::path>& directories);
    base::Status load_file(const std::filesystem::path& path);
    [[nodiscard]] const std::vector<PluginDiagnostic>& diagnostics() const noexcept {
        return diagnostics_;
    }
    void add_diagnostic(PluginDiagnostic diagnostic);

   private:
    struct LoadedLibrary;

    std::shared_ptr<NodeRegistry> registry_{};
    std::vector<std::unique_ptr<LoadedLibrary>> libraries_{};
    std::vector<PluginDiagnostic> diagnostics_{};
    std::mutex mutex_{};
};

}  // namespace rookie::nle
