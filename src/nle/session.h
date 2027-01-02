#pragma once

#include <filesystem>
#include <memory>

#include "nle/services.h"
#include "nle/types.h"

namespace rookie::nle {

struct SessionOptions {
    std::filesystem::path project_path{};
    bool create_if_missing{true};
    std::shared_ptr<EventDispatcher> dispatcher{};
    std::vector<std::filesystem::path> plugin_dirs{};
};

class NleSession {
public:
    static base::Result<std::unique_ptr<NleSession>> open(SessionOptions options);
    ~NleSession();

    NleSession(const NleSession&) = delete;
    NleSession& operator=(const NleSession&) = delete;

    ProjectService& project();
    MediaService& media();
    TimelineService& timeline();
    EditService& edit();
    PlaybackService& playback();
    ExportService& export_jobs();
    EventService& events();

    [[nodiscard]] SessionState state() const;
    [[nodiscard]] Capabilities capabilities() const;

private:
    struct Impl;
    explicit NleSession(std::shared_ptr<Impl> impl);
    std::shared_ptr<Impl> impl_;

    ProjectService project_{nullptr};
    MediaService media_{nullptr};
    TimelineService timeline_{nullptr};
    EditService edit_{nullptr};
    PlaybackService playback_{nullptr};
    ExportService export_jobs_{nullptr};
    EventService events_{nullptr};
};

}  // namespace rookie::nle
