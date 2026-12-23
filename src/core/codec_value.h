#pragma once

namespace rookie::nle {

// Capability-level codec backend identifier exposed through public capability queries.
// Backend implementations and session objects remain internal.
enum class VideoCodecBackendKind {
    Auto,
    FFmpeg,
    VideoToolbox,
};

}  // namespace rookie::nle
