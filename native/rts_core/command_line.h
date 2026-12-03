// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>

namespace coastal::rts::command_line {

struct Point {
    int x = 0, y = 0;
    constexpr bool operator==(const Point&) const noexcept = default;
};

struct Clip {
    int width, height;
    constexpr bool contains(Point p) const noexcept {
        return p.x >= 0 && p.y >= 0 && p.x < width && p.y < height;
    }
};

// Clip against pixel centers, retaining the original endpoints for node placement.
inline bool clip(Clip bounds, Point& from, Point& to) {
    const double dx = double(to.x) - from.x, dy = double(to.y) - from.y;
    double start = 0, end = 1;
    const auto edge = [&](double direction, double distance) {
        if (direction == 0) return distance >= 0;
        const double t = distance / direction;
        if (direction < 0) start = std::max(start, t);
        else end = std::min(end, t);
        return start <= end;
    };
    if (bounds.width <= 0 || bounds.height <= 0 ||
        !edge(-dx, from.x) || !edge(dx, bounds.width - 1.0 - from.x) ||
        !edge(-dy, from.y) || !edge(dy, bounds.height - 1.0 - from.y)) return false;
    const auto at = [&](double t) {
        return Point{int(std::lround(from.x + t * dx)), int(std::lround(from.y + t * dy))};
    };
    to = at(end);
    from = at(start);
    return true;
}

template<class Color, class Paint>
bool draw(Clip bounds, Point from, Point to, int node_size, Color foreground, Color shadow, Paint paint) {
    Point a = from, b = to;
    if (!clip(bounds, a, b)) return false;
    const std::int64_t dx = std::abs(b.x - a.x), dy = -std::abs(b.y - a.y);
    const int sx = a.x < b.x ? 1 : -1, sy = a.y < b.y ? 1 : -1;
    const bool steep = -dy > dx;
    const auto stroke = [&](int offset, Color color) {
        Point p = a;
        std::int64_t error = dx + dy;
        for (;;) {
            const Point pixel{p.x + (steep ? offset : 0), p.y + (steep ? 0 : offset)};
            if (bounds.contains(pixel)) paint(pixel, color);
            if (p == b) break;
            const auto twice = 2 * error;
            if (twice >= dy) { error += dy; p.x += sx; }
            if (twice <= dx) { error += dx; p.y += sy; }
        }
    };
    stroke(1, shadow);
    stroke(0, foreground);
    const auto size = std::max(1, node_size);
    for (const auto anchor : {from, to}) {
        if (!bounds.contains(anchor)) continue;
        const std::int64_t left = anchor.x - size / 2, top = anchor.y - size / 2;
        const auto right = std::min<std::int64_t>(bounds.width, left + size);
        const auto bottom = std::min<std::int64_t>(bounds.height, top + size);
        for (int y = int(std::max<std::int64_t>(0, top)); y < bottom; ++y)
            for (int x = int(std::max<std::int64_t>(0, left)); x < right; ++x)
                paint(Point{x, y}, foreground);
    }
    return true;
}

} // namespace coastal::rts::command_line
