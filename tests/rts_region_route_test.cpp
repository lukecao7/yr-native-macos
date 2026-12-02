// SPDX-License-Identifier: GPL-3.0-only
#include "rts_core/combat.h"

#include <array>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {
using namespace coastal::rts;

void require(bool okay, const char* message) {
    if (!okay) throw std::runtime_error(message);
}

constexpr Cell junction{3, 4};
constexpr Cell goal{13, 4};
constexpr Cell north{3, 3};
constexpr Cell south{3, 5};

World blocked_world(int width, int height) {
    World world;
    world.map.width = width;
    world.map.height = height;
    world.map.tiles.resize(static_cast<std::size_t>(width) * height);
    for (auto& tile : world.map.tiles) tile.terrain = Terrain::Rock;
    world.rules.spec(UnitKind::Pioneer) = {.hp = 50, .move_period = 1, .vision = 2};
    return world;
}

void open(World& world, Cell cell) {
    world.map.at(cell).terrain = Terrain::Ground;
}

World ring() {
    auto world = blocked_world(17, 9);
    for (int x = 3; x <= 13; ++x) {
        open(world, {x, 2});
        open(world, {x, 6});
    }
    for (int y = 2; y <= 6; ++y) {
        open(world, {3, y});
        open(world, {13, y});
    }
    return world;
}

EntityId spawn(World& world, Side side, Cell cell) {
    const auto id = world.spawn(UnitKind::Pioneer, side, cell);
    require(id.has_value(), "Could not spawn test mover");
    return *id;
}

std::vector<RegionRouteProfile> ring_profiles() {
    // The northern and southern arcs cross different regions in column 2.
    std::vector<RegionRouteProfile> profiles(2, RegionRouteProfile(5 * 3, 0));
    profiles[0][2] = std::numeric_limits<std::uint32_t>::max();
    profiles[1][5 + 2] = 20000;
    return profiles;
}

Cell best(Navigator& navigator, const World& world, EntityId owner = no_entity) {
    std::array<Cell, 8> choices{};
    require(navigator.ranked_static_steps(world, junction, goal, choices, owner) > 0,
            "Ring must have a route to the shared goal");
    return choices[0];
}

void shared_goal_and_cache_invalidation() {
    auto world = ring();
    const auto first = spawn(world, Side::Blue, north);
    const auto second = spawn(world, Side::Blue, south);
    Navigator navigator;
    navigator.prepare(world);
    require(best(navigator, world) == north, "Default equal routes keep the existing tie order");

    auto profiles = ring_profiles();
    const std::vector<RegionRouteMover> movers{{second, 1}, {first, 0}};
    navigator.stage_region_routes(world, profiles, movers);
    require(best(navigator, world, first) == south && best(navigator, world, second) == north &&
            best(navigator, world, first) == south && best(navigator, world) == north,
            "A shared goal must retain independent weighted fields and the default field");

    try {
        navigator.stage_region_routes(world, profiles, {{first, 0}, {first, 1}});
        throw std::runtime_error("Duplicate mover IDs should fail");
    } catch (const std::invalid_argument&) {
        require(best(navigator, world, first) == south, "Rejected input replaced the active profile");
    }

    // Same navigator and goal, several successive step-bound inputs.
    for (unsigned step = 0; step < 32; ++step) {
        ++world.step;
        require(best(navigator, world, first) == north, "A staged profile survived its World step");
        const auto first_profile = step % 2 == 0 ? std::size_t{0} : std::size_t{1};
        navigator.stage_region_routes(world, profiles, {{first, first_profile}});
        require(best(navigator, world, first) == (first_profile == 0 ? south : north),
                "Changing mover assignments reused a field from the other profile");
    }
    profiles[0].assign(5 * 3, 0);
    profiles[0][0] = 20000;
    navigator.stage_region_routes(world, profiles, movers);
    require(best(navigator, world, first) == south, "The first step must include the destination entry cost");
    profiles[0] = profiles[1];
    navigator.stage_region_routes(world, profiles, movers);
    require(best(navigator, world, first) == north, "A changed profile retained stale distances");
    profiles = ring_profiles();
    navigator.stage_region_routes(world, profiles, movers);
    require(best(navigator, world, first) == south, "The restored profile should again use the south arc");

    std::vector<std::uint8_t> mask(world.map.tiles.size(), 0);
    mask[world.map.index({8, 6})] = 1;
    navigator.set_obstacle_mask(mask);
    navigator.prepare(world);
    require(best(navigator, world, first) == north, "A blocked southern portal retained stale distances");
    navigator.set_obstacle_mask({});
    navigator.prepare(world);
    require(best(navigator, world, first) == south, "Reopening the portal did not restore the route");

    world.map.travel_edges.assign(world.map.tiles.size(), 0xff);
    world.map.travel_edges[world.map.index({8, 6})] = 0;
    navigator.prepare(world);
    require(best(navigator, world, first) == north, "Weighted fields must honor prepared travel edges");
    world.map.travel_edges.clear();
    navigator.prepare(world);

    auto another_world = ring();
    require(spawn(another_world, Side::Blue, north) == first, "Fixture must reuse the mover ID");
    another_world.step = world.step;
    navigator.prepare(another_world);
    require(best(navigator, another_world, first) == north, "A profile leaked into another World");
    navigator.prepare(world);
    navigator.stage_region_routes(world, {}, {});
    require(best(navigator, world, first) == north, "Clearing the profiles did not restore routing");
}

std::vector<std::array<Cell, 2>> play(unsigned workers) {
    auto world = ring();
    const auto first = spawn(world, Side::Blue, north);
    const auto second = spawn(world, Side::Blue, {3, 2});
    for (const Cell cell : std::array{Cell{0, 0}, Cell{1, 0}, Cell{0, 8}, Cell{1, 8}, Cell{16, 0}, Cell{16, 8}}) {
        open(world, cell);
        spawn(world, Side::Copper, cell);
    }
    const Command move{.kind = CommandKind::Move, .side = Side::Blue, .target = goal,
                       .units = {first, second}};
    require(world.apply(move), "Move command failed");
    Navigator navigator(workers);
    const auto profiles = ring_profiles();
    std::vector<std::array<Cell, 2>> trace;
    for (int step = 0; step < 18; ++step) {
        navigator.stage_region_routes(world, profiles, {{first, 0}, {second, 1}});
        if (step == 0) {
            navigator.prepare(world);
            require(navigator.next(world, north, goal, first) == junction &&
                    navigator.next(world, {3, 2}, goal, second) == Cell{4, 2},
                    "Owner next() queries did not select the staged paths");
            // Use a second cold navigator for the first real tick.
            Navigator cold(workers);
            cold.stage_region_routes(world, profiles, {{first, 0}, {second, 1}});
            world.tick(cold);
        } else {
            world.tick(navigator);
        }
        trace.push_back({world.find(first)->position, world.find(second)->position});
    }
    require(trace.front() == std::array{junction, Cell{4, 2}}, "Tick disagreed with owner queries");
    require(trace[6][0].y == 6 && trace[6][1].y == 2, "Movers did not follow their separate arcs");
    const auto arrived = [](Cell cell) {
        return cell == goal || cell == Cell{13, 3} || cell == Cell{13, 5};
    };
    require(arrived(trace.back()[0]) && arrived(trace.back()[1]), "Movers did not reach the goal");
    return trace;
}

void partial_regions_and_cache_pressure() {
    auto narrow = blocked_world(5, 5);
    open(narrow, {3, 4});
    open(narrow, {4, 4});
    const auto first = spawn(narrow, Side::Blue, {3, 4});
    Navigator navigator;
    navigator.stage_region_routes(narrow, {{0, 0, 0, 4000}}, {{first, 0}});
    navigator.prepare(narrow);
    require(navigator.next(narrow, {3, 4}, {4, 4}, first) == Cell{4, 4},
            "A partial region in the padded grid must remain reachable");

    // Each full field takes 2 MiB on this sparse maximum-size grid.
    auto large = blocked_world(Map::max_dimension, Map::max_dimension);
    for (int x = 0; x < 32; ++x) open(large, {x, 0});
    const auto mover = spawn(large, Side::Blue, {0, 0});
    const auto count = Map::max_dimension / route_region_extent;
    RegionRouteProfile profile(static_cast<std::size_t>(count) * count, 0);
    profile[1] = 2000;
    navigator.stage_region_routes(large, {profile}, {{mover, 0}});
    navigator.prepare(large);
    for (int repeat = 0; repeat < 2; ++repeat) {
        for (int x = 5; x < 25; ++x)
            require(navigator.next(large, {0, 0}, {x, 0}, mover) == Cell{1, 0},
                    "A cached or evicted field changed the only available route");
    }
}

}  // namespace

int main() {
    shared_goal_and_cache_invalidation();
    const auto serial = play(1);
    require(play(4) == serial && play(8) == serial, "Movement trace depends on worker count");
    partial_regions_and_cache_pressure();
    std::cout << "RTS region route tests passed\n";
}
