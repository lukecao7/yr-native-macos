// SPDX-License-Identifier: GPL-3.0-only
#include "macos_host/audio_queue_size.h"

#include <cassert>
#include <limits>

int main() {
    using coastal::host::audio_queue_buffer_frames;
    assert(audio_queue_buffer_frames(512, 48000) == 256);
    assert(audio_queue_buffer_frames(513, 48000) == 512);
    assert(audio_queue_buffer_frames(128, 48000) == 256);
    assert(audio_queue_buffer_frames(1024, 96000) == 256);
    assert(audio_queue_buffer_frames(512, 44100) == 512);
    assert(audio_queue_buffer_frames(0, 48000) == 512);
    assert(audio_queue_buffer_frames(256, 0) == 512);
    assert(audio_queue_buffer_frames(256, -1) == 512);
    assert(audio_queue_buffer_frames(256, std::numeric_limits<double>::quiet_NaN()) == 512);
    assert(audio_queue_buffer_frames(256, std::numeric_limits<double>::infinity()) == 512);
}
