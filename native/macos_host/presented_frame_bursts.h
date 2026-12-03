// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "frame_burst_gate.h"
#include "session.h"

#include <algorithm>
#include <atomic>
#include <limits>
#include <cmath>
#include <fstream>
#include <memory>
#include <vector>

namespace coastal::macos_host {

class PresentedFrameBursts {
public:
    struct Sample {
        const std::uint64_t burst, commit, submitted_ticks;
        const Viewport viewport;
        std::vector<std::uint8_t> rgba;
        static constexpr auto pending_callback = std::numeric_limits<std::uint64_t>::max();
        std::atomic<std::uint64_t> presented_ns{pending_callback};

        Sample(std::uint64_t active_burst, const Frame& frame)
            : burst(active_burst), commit(frame.commit.index), submitted_ticks(mach_absolute_time()),
              viewport(frame.viewport),
              rgba(frame.rgba.begin(), frame.rgba.end()) {}

        void presented(double seconds) noexcept {
            const auto timestamp = std::isfinite(seconds) && seconds > 0 && seconds < 9e9
                ? static_cast<std::uint64_t>(std::llround(seconds * 1e9)) : 0;
            presented_ns.store(timestamp, std::memory_order_release);
        }
    };

    explicit PresentedFrameBursts(const char* path) : directory_(path), gate_(path) {}

    std::shared_ptr<Sample> sample(const Frame& frame) noexcept {
        const auto burst = gate_.burst();
        if (!burst || frame.scene ||
            frame.rgba.empty() || frame.rgba.size() != std::size_t(frame.viewport.width) * frame.viewport.height * 4)
            return {};
        constexpr std::size_t maximum_bytes = 896 * 1024 * 1024;
        if (frame.rgba.size() > maximum_bytes - bytes_) {
            ++missing_;
            return {};
        }
        try {
            auto record = std::make_shared<Sample>(burst, frame);
            samples_.push_back(record);
            bytes_ += record->rgba.size();
            return record;
        } catch (...) {
            ++missing_;
            return {};
        }
    }

    bool export_samples() {
        if (exported_) return export_ok_;
        exported_ = true;
        if (samples_.empty() && !missing_) return export_ok_ = true;
        const auto output = directory_ + "/presented-frames";
        if (::mkdir(output.c_str(), 0700) != 0) return false;
        // A just-submitted drawable can finish after the last run-loop pass.
        for (int attempt = 0; attempt < 25; ++attempt) {
            const bool waiting = std::any_of(samples_.begin(), samples_.end(), [](const auto& row) {
                return row->presented_ns.load(std::memory_order_acquire) == Sample::pending_callback;
            });
            if (!waiting) break;
            ::usleep(8'000);
        }
        std::ofstream raster(output + "/native-bursts.rgba", std::ios::binary);
        std::ofstream info(output + "/native-bursts.jsonl");
        if (!raster || !info) return false;
        info << "{\"pid\":" << ::getpid() << ",\"missedSamples\":" << missing_
             << ",\"source\":\"Metal submitted RGBA with positive CAMetalDrawable.presentedTime\"}\n";
        std::size_t offset = 0;
        for (const auto& row : samples_) {
            const auto observed = row->presented_ns.load(std::memory_order_acquire);
            const bool received = observed != Sample::pending_callback;
            const auto timestamp = received ? observed : 0;
            if (timestamp)
                raster.write(reinterpret_cast<const char*>(row->rgba.data()), row->rgba.size());
            info << "{\"burst\":" << row->burst << ",\"commit\":" << row->commit
                 << ",\"submittedMachTicks\":" << row->submitted_ticks << ",\"presentedHostNs\":" << timestamp
                 << ",\"callbackReceived\":" << (received ? "true" : "false")
                 << ",\"width\":" << row->viewport.width << ",\"height\":" << row->viewport.height
                 << ",\"offset\":" << offset << ",\"bytes\":" << (timestamp ? row->rgba.size() : 0) << "}\n";
            if (timestamp) offset += row->rgba.size();
        }
        raster.close();
        info.close();
        return export_ok_ = !raster.fail() && !info.fail();
    }

private:
    const std::string directory_;
    FrameBurstGate gate_;
    std::vector<std::shared_ptr<Sample>> samples_;
    std::size_t bytes_{}, missing_{};
    bool exported_{}, export_ok_{};
};

} // namespace coastal::macos_host
