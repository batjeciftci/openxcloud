// Stream statistics snapshot exposed by the transport to the HUD. Plain values: core is pure and
// deterministic; thread-safe counters live in the transport adapter and are copied into this snapshot.
#pragma once

#include <cstdint>

namespace xs {

struct StreamStats {
    uint64_t video_frames = 0;
    uint64_t video_bytes = 0;
    uint64_t keyframes = 0;
    uint64_t audio_packets = 0;
};

}  // namespace xs
