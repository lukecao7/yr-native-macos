// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cmath>
#include <cstdint>

namespace coastal::host {

inline constexpr unsigned audio_queue_short_frames = 256;
inline constexpr unsigned audio_queue_default_frames = 512;

// Three buffers feed a 48 kHz PCM queue. Keep at least one and a half
// device I/O periods queued before selecting the shorter buffer size.
inline unsigned audio_queue_buffer_frames(std::uint32_t device_period_frames,
                                        double device_sample_rate) noexcept {
    if (device_period_frames == 0 || !std::isfinite(device_sample_rate) || device_sample_rate <= 0)
        return audio_queue_default_frames;

    const double period_at_mix_rate = device_period_frames * 48000.0 / device_sample_rate;
    return period_at_mix_rate <= 2 * audio_queue_short_frames
        ? audio_queue_short_frames : audio_queue_default_frames;
}

}  // namespace coastal::host
