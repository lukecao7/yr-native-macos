// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <utility>

namespace coastal::macos_host {

// Each cutoff is a midpoint on the current display's clock. Leave at least
// half a period between cutoffs so small estimation jitter does not turn a
// distinct next midpoint into a request for an extra refresh.
class PresentationSlots {
public:
    double reserve(double earliest, double period, std::uint64_t clock_epoch) noexcept {
        const bool same_clock = epoch_ == clock_epoch && period_ > 0 &&
            std::abs(period_ - period) < period_ * 0.0001;
        if (same_clock)
            earliest += std::max(0.0, std::ceil((cutoff_ + period * 0.5 - earliest) / period)) * period;
        cutoff_ = earliest;
        period_ = period;
        epoch_ = clock_epoch;
        return cutoff_;
    }

private:
    double cutoff_ = 0;
    double period_ = 0;
    std::uint64_t epoch_ = 0;
};

// Submission assigns monotonically increasing tickets on the window thread.
// Metal may call its handlers on other threads. Release only the contiguous
// prefix; an error closes its ticket without reserving a refresh. Deferred
// requests retain the drawable, so the layer's drawable limit bounds the
// number of future reservations and prevents an ever-deepening queue.
template <class Request>
class OrderedPresentationRequests {
public:
    template <class Issue>
    void resolve(std::uint64_t ticket, std::optional<Request> request, Issue issue) {
        std::lock_guard lock(mutex_);
        if (ticket < next_ticket_) return;
        if (ticket > next_ticket_) {
            if (request) pending_.try_emplace(ticket, std::move(request));
            else pending_.insert_or_assign(ticket, std::nullopt);
            return;
        }
        if (request) issue(slots_, *request);
        ++next_ticket_;
        for (auto next = pending_.find(next_ticket_); next != pending_.end();
             next = pending_.find(next_ticket_)) {
            if (next->second) issue(slots_, *next->second);
            pending_.erase(next);
            ++next_ticket_;
        }
    }

private:
    std::mutex mutex_;
    std::map<std::uint64_t, std::optional<Request>> pending_;
    std::uint64_t next_ticket_ = 0;
    PresentationSlots slots_;
};

} // namespace coastal::macos_host
