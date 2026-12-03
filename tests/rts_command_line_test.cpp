// SPDX-License-Identifier: GPL-3.0-only
#include "rts_core/command_line.h"
#include <array>
#include <cassert>
#include <climits>

using namespace coastal::rts::command_line;
int main() {
    constexpr Clip scene{14, 10};
    std::array<std::array<int, scene.width>, scene.height> image{};
    const auto paint = [&](Point p, int value) {
        assert(scene.contains(p));
        image[p.y][p.x] = value;
    };
    assert(draw(scene, {-8, 4}, {8, 4}, 3, 1, 2, paint));
    assert(image[3][0] == 0 && image[4][0] == 1 && image[5][0] == 2);
    for (int y = 3; y <= 5; ++y) for (int x = 7; x <= 9; ++x) assert(image[y][x] == 1);
    image = {};
    assert(draw(scene, {7, INT_MIN}, {7, INT_MAX}, 3, 5, 6, paint));
    for (int y = 0; y < scene.height; ++y) assert(image[y][7] == 5 && image[y][8] == 6);
    image = {};
    assert(draw(scene, {13,9}, {13,9}, 6, 4, 2, paint));
    assert(image[6][10] == 4 && image[9][13] == 4 && image[5][10] == 0);
    image = {};
    assert(draw(scene, {11,8}, {-3,-6}, 3, 3, 7, paint));
    for (int x = 3; x <= 9; ++x) {
        assert(image[x-3][x] == 3);
        assert(image[x-2][x] == 7);
    }
    assert(image[7][10] == 3 && image[9][12] == 3);
    assert(!draw(scene, {-2,2}, {-2,8}, 3, 1, 2, paint));
    assert(!draw(Clip{0,0}, {0,0}, {0,0}, 1, 1, 2, paint));
}
