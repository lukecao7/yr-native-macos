// SPDX-License-Identifier: GPL-3.0-only
#include "rts_core/combat.h"
#include "rts_core/snapshot.h"

#include <array>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace coastal::rts;

enum class Scenario { Clear, Friendly, Full, WholeBody, Prepared, Enemy, Single, Overlay, Edge, LateClaim, Weighted };

constexpr Cell start{1, 2};
constexpr Cell crossing{2, 2};
constexpr Cell goal{5, 2};
constexpr Cell bypass_entry{1, 3};
constexpr Cell lower_lane{3, 4};

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

EntityId add(World& world, UnitKind kind, Side side, Cell cell, std::uint8_t slot = whole_cell) {
    const auto id = world.spawn(kind, side, cell, slot);
    require(id.has_value(), "could not spawn an authored actor");
    return *id;
}

World track() {
    constexpr std::array<std::string_view, 6> rows{
        "#######",
        "#######",
        "#.....#",
        "#.###.#",
        "#.....#",
        "#######",
    };
    World world;
    world.map.width = static_cast<int>(rows.front().size());
    world.map.height = static_cast<int>(rows.size());
    world.map.starts = {start, goal};
    for (const auto row : rows)
        for (const char tile : row)
            world.map.tiles.push_back({tile == '.' ? Terrain::Ground : Terrain::Rock});
    world.rules.cargo_capacity = world.rules.harvest_ticks = 1;
    for (unsigned index = 0; index < static_cast<unsigned>(UnitKind::Count); ++index) {
        const auto kind = static_cast<UnitKind>(index);
        auto& spec = world.rules.spec(kind);
        spec.hp = 20;
        spec.vision = 1;
        spec.move_period = !is_building(kind);
        spec.train_ticks = is_producible(kind);
        spec.cost = kind != UnitKind::Pioneer && kind != UnitKind::Hub;
    }
    world.rules.spec(UnitKind::Generator).power = 1;
    world.rules.spec(UnitKind::Depot).power = -1;
    world.rules.spec(UnitKind::Workshop).power = -1;
    return world;
}

std::vector<Cell> run(Scenario scenario, unsigned threads) {
    auto world = track();
    const auto vehicle = add(world, UnitKind::Sentinel, Side::Blue, start);

    std::vector<EntityId> blockers;
    const bool full = scenario == Scenario::Full;
    const bool mixed = scenario == Scenario::WholeBody;
    const bool should_bypass = scenario == Scenario::Friendly || full || scenario == Scenario::Prepared;
    if (scenario != Scenario::Clear) {
        const auto side = scenario == Scenario::Enemy ? Side::Copper : Side::Blue;
        std::size_t count = 3;
        if (full) count = subcell_offsets.size();
        if (mixed) count = 2;
        if (scenario == Scenario::Single) count = 1;
        for (std::uint8_t slot = 0; slot < count; ++slot) {
            const bool whole = mixed && slot == 0;
            // Normal spawning caps shared infantry at three. These two fixtures
            // model already populated save cells, which can hold either mask.
            const Cell spawn_cell = slot >= 3 || (mixed && slot != 0) ? lower_lane : crossing;
            const auto id = add(world, whole ? UnitKind::Sentinel : UnitKind::Pioneer,
                                side, spawn_cell, whole ? whole_cell : slot);
            auto* actor = world.find(id);
            actor->position = crossing;
            actor->order = OrderKind::Hold;
            blockers.push_back(id);
        }
    }
    if (full || mixed) {
        std::string error;
        auto loaded = decode_snapshot(encode_snapshot(world), error);
        if (!loaded) throw std::runtime_error("could not round-trip occupied save cells: " + error);
        world = std::move(*loaded);
        constexpr unsigned full_mask = (1U << subcell_offsets.size()) - 1U;
        require(world.cell_occupancy(crossing).slots == full_mask, "fixture did not load a full foot-slot mask");
    }

    Navigator navigation(threads);
    if (scenario == Scenario::Overlay) {
        std::vector<std::uint8_t> mask(world.map.tiles.size());
        mask[world.map.index(lower_lane)] = 1;
        navigation.set_obstacle_mask(mask);
    }
    if (scenario == Scenario::Edge) {
        constexpr unsigned west = 1U << 3;
        world.map.travel_edges.assign(world.map.tiles.size(), 0xff);
        world.map.travel_edges[world.map.index(lower_lane)] &= ~west;
    }
    const Command move{.kind = CommandKind::Move, .side = Side::Blue,
                       .units = {vehicle}, .target = goal};
    require(world.apply(move), "ordinary Move was rejected");

    const std::vector<Cell> direct{
        start, crossing, {3, 2}, {4, 2}, goal,
    };
    const std::vector<Cell> around{
        start, bypass_entry, {1, 4}, {2, 4}, lower_lane, {4, 4}, {5, 4}, {5, 3}, goal,
    };
    std::vector<Cell> trail{start};
    for (unsigned tick = 0; tick < 14; ++tick) {
        const auto before = world.find(vehicle)->position;
        if (world.find(vehicle)->order == OrderKind::Idle) break;
        require(world.find(vehicle)->destination == goal, "the requested goal changed");
        navigation.set_prepared_move_steps({});
        if (scenario == Scenario::Weighted)
            navigation.stage_region_routes(world, {RegionRouteProfile(4, 1)}, {{vehicle, 0}});
        navigation.prepare(world);
        const auto next = navigation.next(world, before, goal, vehicle);
        if (tick == 0 && scenario == Scenario::Clear)
            require(next == crossing, "clear route lost its ordinary first step");
        if (tick == 0 && (should_bypass || scenario == Scenario::LateClaim)) {
            std::array<Cell, 8> static_steps;
            require(next == bypass_entry &&
                        navigation.ranked_static_steps(world, before, goal, static_steps, vehicle) == 1 &&
                        static_steps[0] == crossing,
                    "the owner query did not bypass the blocked static route");
        }
        if (scenario == Scenario::Prepared || scenario == Scenario::LateClaim)
            navigation.set_prepared_move_steps(std::array{PreparedMoveStep{vehicle, next}});
        if (scenario == Scenario::LateClaim)
            navigation.set_transient_occupancy(std::array{MobileOccupant{bypass_entry}});

        tick_combat(world, navigation);
        ++world.step;
        const auto after = world.find(vehicle)->position;
        if (after != before) {
            require(next == after && world.map.can_travel(before, after),
                    "Core committed a step different from the owner query or crossed an illegal edge");
            trail.push_back(after);
        }
        for (const auto id : blockers) {
            const auto* actor = world.find(id);
            require(actor->position == crossing && actor->order == OrderKind::Hold,
                    "the vehicle displaced an actor holding the crossing");
        }
        navigation.set_transient_occupancy({});
    }

    if (scenario == Scenario::Clear || should_bypass) {
        require(world.find(vehicle)->order == OrderKind::Idle, "the original Move did not finish");
        require(trail == (scenario == Scenario::Clear ? direct : around), "the vehicle used an unexpected trail");
    } else {
        require(trail == std::vector{start} && world.find(vehicle)->destination == goal,
                "a waiting vehicle moved or abandoned its destination");
    }
    return trail;
}
}  // namespace

int main() {
    try {
        for (const auto scenario : {Scenario::Clear, Scenario::Friendly, Scenario::Full,
                                    Scenario::WholeBody, Scenario::Prepared, Scenario::Enemy,
                                    Scenario::Single, Scenario::Overlay, Scenario::Edge,
                                    Scenario::LateClaim, Scenario::Weighted}) {
            const auto serial = run(scenario, 1);
            require(run(scenario, 4) == serial && run(scenario, 8) == serial,
                    "the vehicle trail changed with worker count");
        }
        std::cout << "FRIENDLY_STACK_BYPASS_PASS clear friendly full-foot-slots whole-body prepared enemy single overlay edge late-claim weighted workers=1,4,8\n";
    } catch (const std::exception& error) {
        std::cerr << "FRIENDLY_STACK_BYPASS_FAIL " << error.what() << '\n';
        return 1;
    }
}
