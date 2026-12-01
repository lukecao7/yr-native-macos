// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "session.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace coastal::macos_host {

struct ViewportRect {
    double x, y, width, height;
};

struct WindowContentSize {
    double width, height;
};

inline WindowContentSize initial_window_content_size(WindowContentSize natural,
                                                     WindowContentSize available,
                                                     std::optional<WindowSize> requested) noexcept {
    if (requested) {
        return {std::floor(std::min(double(requested->width), available.width)),
                std::floor(std::min(double(requested->height), available.height))};
    }
    const auto fit = std::min({1.0, available.width / natural.width, available.height / natural.height});
    return {std::floor(natural.width * fit), std::floor(natural.height * fit)};
}

inline constexpr std::uint32_t min_dynamic_viewport_width = 640;
inline constexpr std::uint32_t max_dynamic_viewport_width = 3840;
inline constexpr std::uint32_t min_dynamic_viewport_height = 480;
inline constexpr std::uint32_t max_dynamic_viewport_height = 2160;
inline constexpr std::uint32_t viewport_width_alignment = 16;

inline Viewport align_viewport(std::uint32_t width, std::uint32_t height) noexcept {
    width = std::clamp(width, min_dynamic_viewport_width, max_dynamic_viewport_width);
    height = std::clamp(height, min_dynamic_viewport_height, max_dynamic_viewport_height);
    width = std::clamp(((width + viewport_width_alignment / 2) / viewport_width_alignment) * viewport_width_alignment,
                       min_dynamic_viewport_width, max_dynamic_viewport_width);
    height = std::clamp(height & ~std::uint32_t{1}, min_dynamic_viewport_height, max_dynamic_viewport_height);
    return {width, height};
}

inline Viewport compute_dynamic_viewport(std::uint32_t backing_width, std::uint32_t backing_height,
                                         double /*backing_scale*/, ViewScaleMode mode) noexcept {
    if (mode == ViewScaleMode::Classic43 || !backing_width || !backing_height) {
        return {1024, 768};
    }
    const double bw = double(backing_width);
    const double bh = double(backing_height);
    const double aspect = bw / bh;

    if (mode == ViewScaleMode::Auto) {
        for (std::uint32_t divisor : {1u, 2u, 3u, 4u}) {
            const auto h = backing_height / divisor;
            const auto w = backing_width / divisor;
            if (h >= 760 && h <= 1152 && w >= 960 && w <= 2560) {
                return align_viewport(w, h);
            }
        }
        const double target_h = std::min(bh, 1080.0);
        const double target_w = target_h * aspect;
        return align_viewport(static_cast<std::uint32_t>(std::lround(target_w)),
                              static_cast<std::uint32_t>(std::lround(target_h)));
    }
    if (mode == ViewScaleMode::Wider) {
        const double max_h = std::min(bh, 1440.0);
        const double target_h = backing_height >= 1440 ? 1440.0 : max_h;
        const double target_w = std::min(bw, std::min(2560.0, target_h * aspect));
        const double final_h = std::min(target_h, target_w / aspect);
        return align_viewport(static_cast<std::uint32_t>(std::lround(target_w)),
                              static_cast<std::uint32_t>(std::lround(final_h)));
    }
    // ViewScaleMode::ClassicClose: classic ~768px unit proportion extended horizontally without black bars.
    const double target_h = std::min(bh, 768.0);
    const double target_w = target_h * aspect;
    return align_viewport(static_cast<std::uint32_t>(std::lround(target_w)),
                          static_cast<std::uint32_t>(std::lround(target_h)));
}

inline bool is_exact_integer_scale(ViewportRect fitted, Viewport frame) noexcept {
    if (!frame.width || !frame.height || fitted.width <= 0 || fitted.height <= 0) return false;
    const auto fw = std::llround(fitted.width);
    const auto fh = std::llround(fitted.height);
    if (fw < frame.width || fh < frame.height) return false;
    return (fw % frame.width == 0) && (fh % frame.height == 0) &&
           (fw / frame.width == fh / frame.height);
}

// Work in backing pixels so the image starts and ends on pixel boundaries.
// When the frame's aspect ratio matches the display closely (within 2%, e.g.
// dynamically sized widescreen buffers aligned to 16 px), fill the full bounds
// without artificial black bars. Otherwise center while preserving exact aspect.
inline ViewportRect fit_viewport(ViewportRect bounds, Viewport frame) noexcept {
    if (!frame.width || !frame.height || bounds.width <= 0 || bounds.height <= 0) return {};
    const double bounds_aspect = bounds.width / bounds.height;
    const double frame_aspect = double(frame.width) / double(frame.height);
    if (std::abs(bounds_aspect - frame_aspect) / frame_aspect <= 0.02) {
        return {std::floor(bounds.x), std::floor(bounds.y),
                std::floor(bounds.width), std::floor(bounds.height)};
    }
    const auto divisor = std::gcd(frame.width, frame.height);
    const auto width = frame.width / divisor;
    const auto height = frame.height / divisor;
    if (width <= 32 && height <= 32) {
        const auto scale = std::min(bounds.width / width, bounds.height / height);
        if (scale < 1) return {bounds.x + (bounds.width - width * scale) / 2,
                               bounds.y + (bounds.height - height * scale) / 2,
                               width * scale, height * scale};
        const auto fitted_width = std::floor(scale) * width;
        const auto fitted_height = std::floor(scale) * height;
        return {std::floor(bounds.x + (bounds.width - fitted_width) / 2),
                std::floor(bounds.y + (bounds.height - fitted_height) / 2),
                fitted_width, fitted_height};
    }
    const auto scale = std::min(bounds.width / double(frame.width), bounds.height / double(frame.height));
    const auto fitted_width = std::max(1.0, std::floor(frame.width * scale));
    const auto fitted_height = std::max(1.0, std::floor(frame.height * scale));
    return {std::floor(bounds.x + (bounds.width - fitted_width) / 2),
            std::floor(bounds.y + (bounds.height - fitted_height) / 2),
            fitted_width, fitted_height};
}

} // namespace coastal::macos_host
