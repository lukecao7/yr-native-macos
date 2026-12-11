// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "display_clock.h"
#include <charconv>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <utility>

namespace coastal::macos_host {

inline constexpr std::size_t presentation_history_capacity = 32'769;
inline constexpr std::size_t presented_times_capacity = 131'072;
inline constexpr std::size_t maximum_presented_times_capacity = 524'288;

inline bool presented_times_only_requested(const char* value) noexcept {
    return value && std::string_view(value) == "1";
}

inline std::size_t parse_presented_times_capacity(const char* value) noexcept {
    if (!value || !*value) return presented_times_capacity;
    const std::string_view text(value);
    const auto* end = text.data() + text.size();
    std::size_t capacity = 0;
    const auto parsed = std::from_chars(text.data(), end, capacity);
    if (parsed.ec != std::errc{} || parsed.ptr != end || capacity == 0 ||
        capacity > maximum_presented_times_capacity) return presented_times_capacity;
    return capacity;
}

// One double per valid callback. The caller records only after DisplayClock
// accepts the timestamp while holding the same history lock.
class PresentedTimesRing {
public:
    bool enable(std::size_t capacity = presented_times_capacity) noexcept {
        if (capacity == 0 || capacity > maximum_presented_times_capacity) return false;
        if (times_) return capacity_ == capacity;
        times_.reset(new (std::nothrow) double[capacity]);
        if (!times_) return false;
        count_ = 0;
        capacity_ = capacity;
        return true;
    }

    bool enabled() const noexcept { return bool(times_); }
    std::size_t capacity() const noexcept { return times_ ? capacity_ : 0; }
    std::uint64_t count() const noexcept { return times_ ? count_ : 0; }

    void record(double seconds) noexcept {
        if (times_) times_[count_++ % capacity_] = seconds;
    }

    std::span<const double> retained() const noexcept {
        if (!times_) return {};
        return {times_.get(), std::min<std::uint64_t>(count_, capacity_)};
    }

private:
    std::unique_ptr<double[]> times_;
    std::uint64_t count_ = 0;
    std::size_t capacity_ = 0;
};

// Intermediate metric queries leave the request pending. A final snapshot
// consumes it once, including when exclusive file creation subsequently fails.
inline std::string take_exit_trace_path(bool finished, std::string& requested) {
    return finished ? std::exchange(requested, std::string{}) : std::string{};
}

struct DrawableTraceRow {
    std::uint64_t commit = 0, drawable_id = 0;
    double request_begin = 0, request_return = 0;
    double commit_begin = 0, commit_return = 0;
    double scheduled_callback = 0, gpu_callback = 0;
    double gpu_start = 0, gpu_end = 0;
    double presented_at = 0, presented_callback = 0;
    bool gpu_completed = false;
};

struct PresentedDrawableObservation {
    std::uint64_t submission;
    DrawableTraceRow row;
};

// The rings and counters must come from one locked history snapshot. Entries
// occupy physical ring slots, with the most recent at (valid_callbacks-1)%cap.
bool write_presented_trace(const char* new_absolute_path, std::span<const PresentedFrame> ring,
                           const DisplayClockMetrics& metrics,
                           std::span<const DrawableTraceRow> drawables = {},
                           std::uint64_t total_drawables = 0);

bool write_presented_times(const char* new_absolute_path, const PresentedTimesRing& ring,
                           const DisplayClockMetrics& metrics, std::uint64_t submitted_drawables);

} // namespace coastal::macos_host
