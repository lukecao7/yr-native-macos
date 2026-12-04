// SPDX-License-Identifier: GPL-3.0-only
#include "rts_ai/strategy.h"
#include "rts_core/combat.h"
#include "rts_core/economy.h"
#include "rts_core/iso.h"
#include "rts_core/match.h"
#include "rts_core/snapshot.h"

#include <algorithm>
#include <iostream>
#include <stdexcept>

using namespace coastal::rts;

namespace {

void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

World opening(const Rules& rules, std::size_t count) {
    World world;
    world.rules = rules;
    world.map.width = std::max(120, 15 * static_cast<int>(count));
    world.map.height = 12;
    world.map.tiles.resize(world.map.width * world.map.height);
    for (std::size_t i = 0; i < count; ++i) world.map.starts[i] = {4 + 15 * int(i), 5};
    for (std::size_t i = 0; i < count; ++i) {
        const auto side = static_cast<Side>(i);
        const auto start = world.map.starts[i];
        auto& state = world.side(side);
        state.funds = rules.initial_funds + i * 100;
        state.ai.emplace().survey_index = static_cast<std::uint32_t>(i + 1);
        const auto hub = world.spawn(UnitKind::Hub, side, start);
        const auto unit = world.spawn(UnitKind::Skirmisher, side, {start.x + 1, start.y});
        const auto shop = world.spawn(UnitKind::Workshop, side, {start.x, start.y + 1});
        require(hub && unit && shop, "Every participating faction fields its own opening.");
        state.selected = {*unit};
        state.groups[2] = {*unit};
        Command rally{};
        rally.kind = CommandKind::Rally;
        rally.side = side;
        rally.target = {start.x + 4, start.y + 2};
        require(world.apply(rally), "Every house owns an independent rally point.");
    }
    return world;
}

void check_mobile_owners(const Rules& rules, std::size_t houses) {
    auto world = opening(rules, houses);
    Navigator nav;
    std::vector<MobileOccupant> tails;
    for (std::size_t i = 0; i < houses; ++i) {
        const auto side = static_cast<Side>(i);
        const auto start = world.map.starts[i];
        const Cell cell{start.x, 9};
        const auto spot = static_cast<std::uint8_t>(i % subcell_offsets.size());
        const auto tail_spot = static_cast<std::uint8_t>((spot + 1) % subcell_offsets.size());
        require(world.free_at(cell, whole_cell, side) && world.free_at(cell, spot, side),
                "An open tile admits every active owner.");
        const auto stationary = world.spawn(UnitKind::Skirmisher, side, cell, spot);
        const auto moving = world.spawn(UnitKind::Skirmisher, side, {cell.x + 1, cell.y}, tail_spot);
        require(stationary && moving, "Every active house places two individually owned bodies.");
        tails.push_back({cell, *moving, true, tail_spot, side});
    }
    nav.set_transient_occupancy(tails);
    nav.prepare(world);
    SpatialIndex moves;
    moves.rebuild(world);
    for (std::size_t i = 0; i < houses; ++i) {
        const auto& tail = tails[i];
        const auto standing = world.cell_occupancy(tail.cell);
        const auto committed = nav.prepared_slots(tail.cell);
        require(standing.owners == (1U << i) && std::popcount(standing.slots) == 1 &&
                committed.owners == (1U << i) && std::popcount(committed.slots) == 2 &&
                (committed.slots & (1U << tail.subcell)), "The house keeps its own body and trailing foot position.");
        const auto* mover = world.find(tail.owner);
        const auto index = static_cast<int>(mover - world.entities.data());
        require(moves.claim_subcell({tail.cell.x, 10}, index, *mover, {}) == tail.subcell,
                "Commit a real foot unit's next position for every participating house.");
        const auto enemy = static_cast<Side>((i + 1) % houses);
        require(committed.reserve(tail.subcell, tail.side) && !committed.reserve(tail.subcell, enemy) &&
                !committed.reserve(whole_cell, tail.side), "Two shared places admit a third friendly foot unit.");
    }
    auto bad = tails.front();
    const auto rejected = [&](const MobileOccupant& claimant) {
        nav.set_transient_occupancy(std::array{claimant});
        try {
            nav.prepare(world);
        } catch (const std::invalid_argument&) {
            return true;
        }
        return false;
    };
    const Cell empty{0, 0};
    for (const auto invalid : {static_cast<Side>(houses), static_cast<Side>(255)}) {
        require(!moves.claim(empty, 0, invalid) && moves.at(empty) == -1,
                "An inactive house leaves the whole cell available for another move.");
        bad.side = invalid;
        require(rejected(bad), "Navigation rejects a foot claim from any inactive or invalid house.");
        auto inactive = *world.find(tails.front().owner);
        inactive.side = invalid;
        require(!world.free_at(empty, whole_cell, invalid) && !world.free_at(empty, 0, invalid) &&
                !world.spawn(UnitKind::Pioneer, invalid, empty) && !moves.claim_subcell(empty, 0, inactive, {}),
                "Closed houses cannot reserve, spawn, or commit moves on open tiles.");
    }
    bad = tails.front();
    bad.subcell = static_cast<std::uint8_t>(subcell_offsets.size());
    auto invalid_foot = *world.find(tails.front().owner);
    invalid_foot.subcell = bad.subcell;
    require(rejected(bad) && !SubcellOccupancy{}.reserve(bad.subcell, bad.side) &&
            !moves.claim_subcell(empty, 0, invalid_foot, {}),
            "A valid house cannot reserve or commit an out-of-range foot position.");
    const auto last_house = static_cast<Side>(houses - 1);
    const auto* vehicle = world.find(world.side(last_house).selected.front());
    const auto vehicle_index = static_cast<int>(vehicle - world.entities.data());
    const auto* foot = world.find(tails.back().owner);
    const auto foot_index = static_cast<int>(foot - world.entities.data());
    require(vehicle->subcell == whole_cell && moves.claim(empty, vehicle_index, last_house) &&
            moves.at(empty) == vehicle_index && !moves.claim_subcell(empty, foot_index, *foot, {}),
            "An active house can claim the whole cell after a rejected claim, blocking later foot movement.");
    require(std::popcount(nav.prepared_slots(tails.front().cell).slots) == 2,
            "Rejected rows preserve the last successfully published body and tail.");
    nav.set_transient_occupancy({});
    nav.prepare(world);
    for (const auto& tail : tails)
        require(std::popcount(nav.prepared_slots(tail.cell).slots) == 1, "Clearing a moving tail releases its place.");
}

void check_open_match(const std::filesystem::path& directory) {
    std::string error;
    auto world = open_match(directory, "EightHarbors.map", error);
    require(world && world->house_count() == 8, "Open all eight starts through the normal map reader.");
    const auto deployed = [](const World& world, Side side) {
        return std::ranges::any_of(world.entities, [=](const Entity& e) { return e.side == side && e.kind == UnitKind::Hub; });
    };
    auto adaptive = *world;
    ai::drive_opponents(*world, Side::Blue, false);
    ai::drive_opponents(adaptive, Side::Blue, true);
    for (std::size_t i = 0; i < world->house_count(); ++i) {
        const auto side = static_cast<Side>(i);
        require(deployed(*world, side) == (side != Side::Blue), "The host drives every active computer house.");
        require(adaptive.side(side).ai.has_value() == (side != Side::Blue), "Each adaptive opponent keeps its own memory.");
    }
}

void save_round_trip(const World& world) {
    const auto saved = encode_snapshot(world);
    require(saved[4] == 5 && saved[5] == 0, "A multi-house game selects snapshot format 5.");
    std::string error;
    const auto restored = decode_snapshot(saved, error);
    require(restored && error.empty() && restored->house_count() == world.house_count() &&
            restored->defeated_houses == world.defeated_houses && encode_snapshot(*restored) == saved,
            "House slots, production queues, funds, groups, AI memory, vision sources and result round-trip.");
}

void check_snapshot_roster_bounds(const Rules& rules) {
    // Signature, version, simulation fields and dimensions precede the V5 roster.
    constexpr std::size_t count_offset = 31;
    constexpr std::size_t mask_offset = count_offset + 1;
    for (const auto count : {8U, 9U, 16U}) {
        auto world = opening(rules, count);
        const auto last = static_cast<Side>(count - 1);
        world.mark_house_defeated(last);
        const auto mask = static_cast<HouseMask>(1U << (count - 1));
        const auto bytes = encode_snapshot(world);
        require(bytes[count_offset] == count && bytes[mask_offset] == (mask & 0xffU),
                "V5 stores the house count and low elimination byte at fixed offsets.");
        if (count <= 8) {
            require(bytes[mask_offset + 1] == world.map.starts[0].x,
                    "The last legacy roster keeps its one-byte elimination mask.");
        } else {
            require(bytes[mask_offset + 1] == (mask >> 8) && bytes[mask_offset + 2] == world.map.starts[0].x,
                    "An extended roster stores the high elimination byte before the first start.");
        }
        save_round_trip(world);
    }

    const auto bytes = encode_snapshot(opening(rules, 9));
    const auto reject = [&](std::size_t offset, std::uint8_t value, const char* description) {
        auto malformed = bytes;
        malformed[offset] = value;
        std::uint64_t checksum = 14695981039346656037ULL;
        for (const auto byte : std::span{malformed}.first(malformed.size() - sizeof(checksum))) {
            checksum = (checksum ^ byte) * 1099511628211ULL;
        }
        for (auto& byte : std::span{malformed}.last(sizeof(checksum))) {
            byte = static_cast<std::uint8_t>(checksum);
            checksum >>= 8;
        }
        std::string error;
        require(!decode_snapshot(malformed, error) && !error.empty(), description);
    };
    reject(count_offset, 2, "V5 rejects a roster below its minimum.");
    reject(count_offset, 17, "V5 rejects a roster above sixteen houses.");
    reject(mask_offset + 1, 2, "V5 rejects an elimination bit outside the active roster.");
}

void check_extended_view(const Rules& rules) {
    const auto world = opening(rules, 16);
    constexpr int width = 192;
    constexpr int height = 144;
    Camera camera;
    camera.center_on(world.map.starts.back(), world.map);
    std::vector<std::uint8_t> pixels(width * height * 4);
    ViewOverlay overlay;
    overlay.side = Side::House16;
    require(render_isometric(world, camera, overlay, pixels, width, height),
            "The isometric renderer accepts the sixteenth house and its bodies.");
    const auto hub = project_cell(world.map, camera, world.map.starts.back(), width, height);
    require(pick_entity(world, camera, {hub.x, hub.y - 10}, width, height) != no_entity,
            "The sixteenth house's visible hub is pickable.");
    overlay.side = static_cast<Side>(16);
    require(!render_isometric(world, camera, overlay, pixels, width, height),
            "A seventeenth overlay house remains outside the supported roster.");
}

std::vector<std::uint8_t> play(const Rules& rules, std::size_t count, unsigned lanes) {
    auto world = opening(rules, count);
    const auto last = static_cast<Side>(count - 1);
    const auto neighbor = static_cast<Side>(count - 2);
    require(world.active_sides().size() == count && world.house_count() == count, "The start roster is compact.");
    require(world.house_defeated(static_cast<Side>(count)) && world.house_defeated(static_cast<Side>(255)),
            "Inactive or invalid owners cannot issue world commands.");
    const auto last_funds = world.side(last).funds;
    const auto neighbor_funds = world.side(neighbor).funds;
    Command train{};
    train.kind = CommandKind::Queue;
    train.side = last;
    train.unit = UnitKind::Skirmisher;
    require(world.apply(train) && world.side(last).funds + rules.spec(train.unit).cost == last_funds &&
            world.side(neighbor).funds == neighbor_funds && world.side(neighbor).queue.empty(),
            "A house pays for its own queue without using another house's resources.");
    SpatialIndex spatial;
    spatial.rebuild(world);
    const auto& unit = *world.find(world.side(last).selected.front());
    const auto* hostile = spatial.nearest_enemy(world, unit, 30);
    require(hostile && hostile->side == neighbor, "The closest independently owned opponent is targetable.");

    auto scripted = world;
    scripted.step = 720;
    const auto unit_id = scripted.side(last).selected.front();
    ai::drive_scripted(scripted, last, UnitKind::Skirmisher);
    require(scripted.find(unit_id)->destination == scripted.map.starts[count - 2],
            "The scripted AI attacks its closest surviving opponent.");
    scripted.mark_house_defeated(neighbor);
    ai::drive_scripted(scripted, last, UnitKind::Skirmisher);
    require(scripted.find(unit_id)->destination == scripted.map.starts[count - 3],
            "The scripted AI switches targets when its nearest rival is eliminated.");
    ai::drive_scripted(scripted, static_cast<Side>(255), UnitKind::Skirmisher);
    ai::drive_adaptive(scripted, static_cast<Side>(255));
    require(ai::observe(scripted, neighbor).visible.empty(), "Eliminated observers receive no view.");

    Navigator routes(lanes);
    for (int tick = 0; tick != 12; ++tick) world.tick(routes);
    require(world.result == MatchResult::Running && world.defeated_houses == 0, "The opening preserves every house.");
    for (std::size_t i = 0; i < count; ++i) {
        const auto vision = routes.visibility(static_cast<Side>(i));
        require(vision.size() == world.map.tiles.size(), "Each active house has a complete visibility mask.");
        for (std::size_t j = 0; j < count; ++j)
            require(bool(vision[world.map.index(world.map.starts[j])]) == (i == j), "Sight belongs to its source house.");
    }
    require(routes.visibility(static_cast<Side>(count)).empty(), "Closed houses obtain no visibility mask.");
    save_round_trip(world);

    world.mark_house_defeated(neighbor);
    world.tick(routes);
    require(world.result == MatchResult::Running &&
            std::ranges::none_of(routes.visibility(neighbor), [](auto seen) { return seen != 0; }) &&
            !world.spawn(UnitKind::Pioneer, neighbor, {0, 0}), "One elimination leaves the others playing.");
    train.side = neighbor;
    require(!world.apply(train), "An eliminated house may not spend or produce.");
    spatial.rebuild(world);
    hostile = spatial.nearest_enemy(world, *world.find(world.side(last).selected.front()), 60);
    require(hostile && hostile->side != neighbor && hostile->side != last, "Combat acquires another surviving enemy.");
    save_round_trip(world);

    for (std::size_t i = 0; i + 1 < count; ++i) world.mark_house_defeated(static_cast<Side>(i));
    world.tick(routes);
    require(winning_house(world.result) == last && world.result == victory_for(last) &&
            !world.house_defeated(last) && !valid_match_result(world.result, count - 1),
            "The actual surviving house wins, including the final supported slot.");
    save_round_trip(world);
    return encode_snapshot(world);
}

} // namespace

int main(int argc, char** argv) {
    try {
        std::string error;
        const std::filesystem::path rules_path = argc > 1 ? argv[1] : "tests/fixtures/coastal_rules.tsv";
        check_open_match(rules_path.parent_path());
        const auto rules = load_rules(rules_path, error);
        if (!rules) throw std::runtime_error(error);
        check_snapshot_roster_bounds(*rules);
        check_extended_view(*rules);
        for (auto count : {2U, 3U, 8U, 9U, 16U}) check_mobile_owners(*rules, count);
        std::cout << "2/3/8/9/16 houses: every active foot/body/tail owner, closed houses and invalid spots checked\n";
        for (auto count : {3U, 8U, 9U, 16U}) {
            const auto reference = play(*rules, count, 1);
            require(reference == play(*rules, count, 4) && reference == play(*rules, count, 8),
                    "House results, queues, authority and snapshots match at 1, 4 and 8 threads.");
            std::cout << count << " houses: economy/vision/targeting/scripted-AI/elimination/winner/save; 1/4/8 workers identical\n";
        }
    } catch (const std::exception& error) {
        std::cerr << "rts_house_roster_test: " << error.what() << '\n';
        return 1;
    }
}
