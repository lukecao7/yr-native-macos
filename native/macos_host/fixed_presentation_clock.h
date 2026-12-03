// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <algorithm>
#include <cmath>

namespace coastal::macos_host {

// Keep the midpoint phase of the physical CV clock while giving the
// presentation request at least one refresh of lead time at GPU scheduling.
inline double fixed_presentation_cutoff(double output, double period, double scheduled) noexcept {
    const auto first = output + 1.5 * period;
    const auto periods = std::max(0.0, std::ceil((scheduled + period - first) / period));
    return first + periods * period;
}

} // namespace coastal::macos_host
