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

struct ViewportPoint {
    double x, y;
};

inline ViewportPoint remap_viewport_point(ViewportPoint point, Viewport source,
                                          Viewport target) noexcept {
    if (!source.width || !source.height || !target.width || !target.height || source == target) return point;
    return {point.x * target.width / source.width, point.y * target.height / source.height};
}

inline ViewportRect backing_rect(ViewportRect bounds) noexcept {
    const double x = std::round(bounds.x);
    const double y = std::round(bounds.y);
    return {x, y, std::max(0.0, std::round(bounds.x + bounds.width) - x),
                  std::max(0.0, std::round(bounds.y + bounds.height) - y)};
}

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
inline constexpr Viewport maximum_live_raster{max_dynamic_viewport_width, max_dynamic_viewport_height};

inline Viewport live_raster_viewport(Viewport backing, Viewport budget) noexcept {
    if (!backing.width || !backing.height) return {};
    budget.width = std::clamp(budget.width, min_dynamic_viewport_width, max_dynamic_viewport_width);
    budget.height = std::clamp(budget.height, min_dynamic_viewport_height, max_dynamic_viewport_height);
    const double width = backing.width, height = backing.height;
    const double minimum = std::max(double(min_dynamic_viewport_width) / width,
                                    double(min_dynamic_viewport_height) / height);
    const double ceiling = std::min(double(budget.width) / width, double(budget.height) / height);
    const double maximum = std::min(double(max_dynamic_viewport_width) / width,
                                    double(max_dynamic_viewport_height) / height);
    // Keep both axes on one scale where the maximum and minimum extents permit it.
    const double scale = std::min(maximum, std::max(minimum, std::min(1.0, ceiling)));
    return {std::clamp(std::uint32_t(std::lround(width * scale)), min_dynamic_viewport_width, max_dynamic_viewport_width),
            std::clamp(std::uint32_t(std::lround(height * scale)), min_dynamic_viewport_height, max_dynamic_viewport_height)};
}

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

struct MatchPresentation {
    Viewport viewport;
    int ui_scale = 1;
    // Zero preserves the initial camera for fixed-size replays and offscreen runs.
    double world_zoom = 0;
    double raster_per_backing_pixel = 1;
};

inline MatchPresentation compute_match_presentation(std::uint32_t backing_width,
    std::uint32_t backing_height, double backing_scale, ViewScaleMode mode) noexcept {
    if (!backing_width || !backing_height) return {{1024, 768}};
    const double limit = std::min({1.0, double(max_dynamic_viewport_width) / backing_width,
                                      double(max_dynamic_viewport_height) / backing_height});
    auto width = std::max(min_dynamic_viewport_width, std::uint32_t(std::floor(backing_width * limit)));
    auto height = std::max(min_dynamic_viewport_height, std::uint32_t(std::floor(backing_height * limit)));
    if (mode == ViewScaleMode::Classic43) {
        const auto units = std::min(width / 4, height / 3);
        width = units * 4;
        height = units * 3;
    }
    const auto ui_scale = backing_scale >= 1.5 && height >= 600 && width >= 800 ? 2 : 1;
    const auto close = mode == ViewScaleMode::ClassicClose || mode == ViewScaleMode::Classic43;
    const bool high_resolution = ui_scale == 2 || (width >= 1920 && height >= 1080);
    double zoom = 1.0;
    if (close) zoom = 2.0;
    else if (mode == ViewScaleMode::Auto && high_resolution) zoom = 1.5;
    return {{width, height}, ui_scale, zoom};
}

// Keep the right edge of the sidebar fixed at odd framebuffer widths.
struct MatchUiTransform {
    int scale = 1;
    int x_offset = 0;

    static MatchUiTransform right_aligned(int width, int scale) noexcept {
        return {scale, width % scale ? width % scale - scale : 0};
    }
    int logical_width(int width) const noexcept { return (width - x_offset) / scale; }
    int logical_height(int height) const noexcept { return (height + scale - 1) / scale; }
    ViewportPoint logical(ViewportPoint point) const noexcept {
        return {(point.x - x_offset) / scale, point.y / scale};
    }
    ViewportPoint physical(ViewportPoint point) const noexcept {
        return {point.x * scale + x_offset, point.y * scale};
    }
};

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

// Size the art in display pixels first, then convert it to the target raster.
inline MatchPresentation fit_match_presentation(Viewport target, Viewport backing,
                                                 double backing_scale, ViewScaleMode mode) noexcept {
    const auto fit = fit_viewport({0, 0, double(backing.width), double(backing.height)}, target);
    if (fit.width <= 0 || fit.height <= 0) return {target};
    const auto reference = compute_match_presentation(std::uint32_t(fit.width), std::uint32_t(fit.height),
                                                       backing_scale, mode);
    const double ratio = double(target.width) / fit.width;
    const int max_scale = std::max(1, std::min({int(target.height / 300), int(target.width / 328), 8}));
    const int chrome = std::clamp(int(std::lround(reference.ui_scale * ratio)), 1, max_scale);
    return {target, chrome, reference.world_zoom * ratio, ratio};
}

} // namespace coastal::macos_host
