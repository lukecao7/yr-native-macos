// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "frame_burst_gate.h"
#include "session.h"

#include <dispatch/dispatch.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <fstream>
#include <limits>
#include <memory>
#include <vector>

namespace coastal::macos_host {

class PresentedFrameBursts {
public:
    struct Sample {
        const std::uint64_t burst, commit, submitted_ticks;
        const Viewport viewport;
        const std::size_t expected_bytes;
        std::vector<std::uint8_t> rgba;
        std::atomic<bool> copy_pending{true};
        static constexpr auto pending_callback = std::numeric_limits<std::uint64_t>::max();
        std::atomic<std::uint64_t> presented_ns{pending_callback};

        Sample(std::uint64_t active_burst, const Frame& frame)
            : burst(active_burst), commit(frame.commit.index), submitted_ticks(mach_absolute_time()),
              viewport(frame.viewport), expected_bytes(frame.rgba.size()) {}

        bool copying() const noexcept { return copy_pending.load(std::memory_order_acquire); }

        void presented(double seconds) noexcept {
            const auto timestamp = std::isfinite(seconds) && seconds > 0 && seconds < 9e9
                ? static_cast<std::uint64_t>(std::llround(seconds * 1e9)) : 0;
            presented_ns.store(timestamp, std::memory_order_release);
        }
    };

    explicit PresentedFrameBursts(const char* path)
        : directory_(path), gate_(path),
          copy_queue_(dispatch_queue_create("org.coastalcommand.presented-frame-copy",
              dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0))) {}

    ~PresentedFrameBursts() {
#if !OS_OBJECT_USE_OBJC_RETAIN_RELEASE
        dispatch_release(copy_queue_);
#endif
    }

    // The source owns the supplied pixel storage. The caller keeps it read-only
    // until copying() is false, including when the drawable never presents.
    std::shared_ptr<Sample> sample(const Frame& frame, const std::shared_ptr<const std::uint8_t>& source) noexcept {
        const auto burst = gate_.burst();
        if (!burst || frame.scene ||
            frame.rgba.empty() || frame.rgba.size() != std::size_t(frame.viewport.width) * frame.viewport.height * 4)
            return {};
        constexpr std::size_t maximum_bytes = 896 * 1024 * 1024;
        if (!source || source.get() != frame.rgba.data() || frame.rgba.size() > maximum_bytes - bytes_) {
            ++missing_;
            return {};
        }
        try {
            auto record = std::make_shared<Sample>(burst, frame);
            auto job = std::make_unique<CopyJob>(CopyJob{record, source});
            samples_.push_back(record);
            bytes_ += record->expected_bytes;
            dispatch_async_f(copy_queue_, job.release(), &CopyJob::run);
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
        dispatch_sync_f(copy_queue_, nullptr, [](void*) {});
        // Allocation failures remain missed samples, without a partial image row.
        missing_ += std::erase_if(samples_, [](const auto& row) {
            return row->rgba.size() != row->expected_bytes;
        });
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
            const auto bytes = timestamp ? row->rgba.size() : 0;
            if (bytes)
                raster.write(reinterpret_cast<const char*>(row->rgba.data()), bytes);
            info << "{\"burst\":" << row->burst << ",\"commit\":" << row->commit
                 << ",\"submittedMachTicks\":" << row->submitted_ticks << ",\"presentedHostNs\":" << timestamp
                 << ",\"callbackReceived\":" << (received ? "true" : "false")
                 << ",\"width\":" << row->viewport.width << ",\"height\":" << row->viewport.height
                 << ",\"offset\":" << offset << ",\"bytes\":" << bytes << "}\n";
            offset += bytes;
        }
        raster.close();
        info.close();
        return export_ok_ = !raster.fail() && !info.fail();
    }

private:
    struct CopyJob {
        std::shared_ptr<Sample> sample;
        std::shared_ptr<const std::uint8_t> source;

        static void run(void* context) noexcept {
            const std::unique_ptr<CopyJob> job(static_cast<CopyJob*>(context));
            auto& sample = *job->sample;
            try {
                sample.rgba.assign(job->source.get(), job->source.get() + sample.expected_bytes);
            } catch (...) {
                sample.rgba.clear();
            }
            sample.copy_pending.store(false, std::memory_order_release);
        }
    };

    const std::string directory_;
    FrameBurstGate gate_;
    dispatch_queue_t copy_queue_;
    std::vector<std::shared_ptr<Sample>> samples_;
    std::size_t bytes_{}, missing_{};
    bool exported_{}, export_ok_{};
};

} // namespace coastal::macos_host
