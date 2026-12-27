#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

#include "nle/nle.h"

namespace rookie::nle::demo {

// UI-agnostic playback demo controller. It drives the public NleSession API and keeps the
// ImGui/SDL shell thin.
class DemoController {
public:
    static base::Result<std::unique_ptr<DemoController>> create(
        std::filesystem::path media_path, std::shared_ptr<AudioSink> audio_sink = {});
    ~DemoController();

    DemoController(const DemoController&) = delete;
    DemoController& operator=(const DemoController&) = delete;

    // Drains session events/preview callbacks and advances asynchronous media loading.
    void poll();

    [[nodiscard]] bool loading() const noexcept;
    [[nodiscard]] bool ready() const noexcept;
    [[nodiscard]] bool failed() const noexcept;
    [[nodiscard]] const std::string& status() const noexcept;
    [[nodiscard]] const std::string& error() const noexcept;
    [[nodiscard]] std::optional<PreviewFrame> latest_frame() const;

    [[nodiscard]] FrameNumber current_frame() const noexcept;
    [[nodiscard]] FrameNumber duration() const noexcept;
    [[nodiscard]] Rational frame_rate() const noexcept;
    [[nodiscard]] Resolution resolution() const noexcept;
    [[nodiscard]] bool playing() const noexcept;
    [[nodiscard]] bool loop() const noexcept;
    [[nodiscard]] std::optional<PipelineSnapshot> pipeline_snapshot() const;
    [[nodiscard]] base::Result<TimelineSnapshot> timeline_snapshot() const;

    base::Status toggle_playback();
    base::Status play();
    base::Status pause();
    base::Status seek(FrameNumber frame);
    base::Status step(std::int64_t delta_frames);
    base::Status set_loop(bool loop);

private:
    struct Impl;
    explicit DemoController(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_{};
};

}  // namespace rookie::nle::demo
