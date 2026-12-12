// SPDX-License-Identifier: GPL-3.0-only
#include "rts_core/combat.h"
#include <algorithm>
#include <array>
#include <iostream>
#include <set>
#include <stdexcept>

using namespace coastal::rts;

namespace {
void require(bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}

void check(const Navigator& nav, Cell cell, std::span<const MobileOccupant> claims) {
    std::set<EntityId> ids;
    for (const auto& claim : claims) if (claim.cell == cell) ids.insert(claim.owner);
    const auto shared = nav.prepared_shared_transient_owners(cell);
    const auto unique = nav.prepared_unique_transient_owner(cell);
    if (ids.empty()) {
        require(shared.empty() && unique == no_entity, "empty cell retained owners");
    } else if (ids.size() == 1 && !ids.contains(no_entity)) {
        require(shared.empty() && unique == *ids.begin(), "single owner was made ambiguous");
    } else {
        require(!unique, "shared/unknown cell reported a unique owner");
        if (ids.contains(no_entity) || ids.size() > 3) {
            require(shared.empty(), "incomplete owner set used for a decision");
        } else {
            require(std::equal(shared.begin(), shared.end(), ids.begin(), ids.end()), "owner order or membership changed");
        }
        for (EntityId id = 0; id <= 4; ++id)
            require(nav.transient_occupied(cell, id), "shared cell admitted a mover");
    }
}
}

int main() {
    World world;
    world.map.width = 10;
    world.map.height = 10;
    world.map.tiles.resize(100);
    Navigator nav;
    require(!nav.prepared_unique_transient_owner({0,0}) &&
            nav.prepared_shared_transient_owners({0,0}).empty(), "query before first preparation");
    nav.prepare(world);
    require(!nav.prepared_unique_transient_owner({10,0}) &&
            nav.prepared_shared_transient_owners({0,-1}).empty(), "outside the prepared map");
    constexpr Cell a{2,3}, b{4,7};
    std::vector<MobileOccupant> previous;
    // Enumerate all row sequences of length 0 through 5, including duplicates,
    // unknown owners and orders different from the live World traversal.
    unsigned cases = 0;
    for (unsigned n = 0, limit = 1; n <= 5; ++n, limit *= 5) {
        for (unsigned code = 0; code < limit; ++code) {
            std::vector<MobileOccupant> rows;
            for (unsigned i = 0, x = code; i < n; ++i, x /= 5) {
                rows.push_back({a, x % 5});
                if (i % 2) rows.push_back({b, 10 - i});
            }
            nav.set_transient_occupancy(rows);
            check(nav, a, previous);
            check(nav, b, previous);
            nav.prepare(world);
            check(nav, a, rows);
            check(nav, b, rows);
            previous = std::move(rows);
            ++cases;
        }
    }
    const std::array<MobileOccupant, 2> known{{{a, 31}, {a, 28}}};
    nav.set_transient_occupancy(known);
    nav.prepare(world);
    nav.set_transient_occupancy(std::array{MobileOccupant{{-1, 0}, 5}});
    bool rejected = false;
    try { nav.prepare(world); }
    catch (const std::invalid_argument&) { rejected = true; }
    require(rejected, "invalid rows accepted");
    check(nav, a, known);
    nav.set_transient_occupancy({});
    nav.prepare(world);
    check(nav, a, {});
    // The compact, one-based cell index must fall back without wrapping.
    // Give all 65,536 cells two owners in descending order.
    world.map.width = world.map.height = 256;
    world.map.tiles.resize(256 * 256);
    std::vector<MobileOccupant> dense;
    for (int y = 0; y < 256; ++y) {
        for (int x = 0; x < 256; ++x) {
            dense.push_back({{x, y}, 31});
            dense.push_back({{x, y}, 28});
        }
    }
    nav.set_transient_occupancy(dense);
    nav.prepare(world);
    const Cell last{255, 255};
    check(nav, {254, 255}, dense);
    require(nav.prepared_shared_transient_owners(last).empty() &&
            !nav.prepared_unique_transient_owner(last) && nav.transient_occupied(last, 28),
            "owner index limit must preserve conservative occupancy");
    const std::array<MobileOccupant, 2> next{{{last, 6}, {last, 2}}};
    nav.set_transient_occupancy(next);
    nav.prepare(world);
    check(nav, last, next);
    check(nav, {254, 255}, {});
    std::cout << "Shared cell owner cases passed: " << cases << '\n';
}
