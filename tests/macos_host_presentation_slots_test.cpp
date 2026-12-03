// SPDX-License-Identifier: GPL-3.0-only
#include "macos_host/fixed_presentation_clock.h"
#include "macos_host/presentation_slots.h"

#include <cassert>
#include <cmath>
#include <iostream>
#include <memory>
#include <vector>

namespace host = coastal::macos_host;

void deadline_collision_uses_independent_slots() {
    constexpr double period = 1.0 / 60;
    constexpr double base = 1000.0;
    host::PresentationSlots slots;
    const auto delayed = host::low_latency_presentation_cutoff(base, period, base + .30 * period);
    const auto recovered =
        host::low_latency_presentation_cutoff(base + period, period, base + 1.10 * period);
    assert(std::abs(recovered - delayed) < 1e-8);
    assert(slots.reserve(delayed, period, 1) == delayed);
    assert(std::abs(slots.reserve(recovered, period, 1) - delayed - period) < 1e-8);
    const auto jittered = delayed + 2 * period - .00001;
    assert(slots.reserve(jittered, period, 1) == jittered);
    const auto after_pause = base + 10;
    assert(slots.reserve(after_pause, period, 1) == after_pause);
}

void late_burst_has_bounded_reservations() {
    constexpr double period = 1.0 / 60;
    constexpr double base = 1000.0;
    host::PresentationSlots slots;
    double previous = 0;
    for (unsigned i = 0; i < 400; ++i) {
        const auto output = base + i * period;
        // Bursts with late drawables, then ordinary 60 Hz CV updates.
        const auto now = output + ((i % 31 < 3) ? 1.1 : 0.1) * period;
        const auto earliest = host::low_latency_presentation_cutoff(output, period, now);
        const auto reserved = slots.reserve(earliest, period, 1);
        assert(reserved - previous > period * .99);
        assert(reserved >= earliest);
        assert(reserved - now < 3.0 * period);
        previous = reserved;
    }
}

void display_or_frequency_change_reanchors_the_slots() {
    constexpr double old_period = 1.0 / 60;
    constexpr double new_period = 1.0 / 144;
    host::PresentationSlots slots;
    assert(slots.reserve(1000.05, old_period, 10) == 1000.05);
    assert(slots.reserve(1000.01, old_period, 11) == 1000.01);
    assert(slots.reserve(1000.011, new_period, 11) == 1000.011);
}

void callbacks_keep_submission_order_and_retire_failed_drawables() {
    host::OrderedPresentationRequests<std::shared_ptr<int>> requests;
    std::vector<int> issued;
    const auto issue = [&](host::PresentationSlots&, const auto& request) {
        issued.push_back(*request);
    };
    auto third = std::make_shared<int>(2);
    auto failed = std::make_shared<int>(1);
    const std::weak_ptr<int> kept_third = third;
    const std::weak_ptr<int> kept_failed = failed;
    requests.resolve(2, third, issue);
    requests.resolve(1, failed, issue);
    failed.reset();
    third.reset();
    assert(!kept_third.expired() && !kept_failed.expired() && issued.empty());
    requests.resolve(1, std::nullopt, issue);
    assert(kept_failed.expired() && issued.empty());
    requests.resolve(1, std::make_shared<int>(-1), issue);
    requests.resolve(0, std::make_shared<int>(0), issue);
    requests.resolve(0, std::nullopt, issue);
    assert(kept_third.expired() && (issued == std::vector{0, 2}));
    requests.resolve(3, std::make_shared<int>(3), issue);
    assert((issued == std::vector{0, 2, 3}));
}

int main() {
    deadline_collision_uses_independent_slots();
    late_burst_has_bounded_reservations();
    display_or_frequency_change_reanchors_the_slots();
    callbacks_keep_submission_order_and_retire_failed_drawables();
    std::cout << "presentation slots passed independentSlots=true heldAcrossJitter=true "
                 "displayChanged=true pauseRecovered=true boundedLateBursts=true orderedCallbacks=true "
                 "failedDrawableRetired=true\n";
}
