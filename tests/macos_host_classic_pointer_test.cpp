// SPDX-License-Identifier: GPL-3.0-only
#include "macos_host/session.h"
#include "macos_host/viewport_geometry.h"
#include "rts_core/iso.h"
#include "rts_core/match.h"
#include "rts_core/snapshot.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace coastal::macos_host;
using namespace coastal::rts;
namespace fs = std::filesystem;

namespace {

void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

using Phase = PointerEvent::Phase;

void pointer(Session& session, Phase phase, unsigned button, PixelPoint p, InputModifiers modifiers = {}) {
    session.pointer_event({phase, button, double(p.x), double(p.y), modifiers, 1});
}

void click(Session& session, unsigned button, PixelPoint p, InputModifiers modifiers = {}) {
    pointer(session, Phase::Down, button, p, modifiers);
    pointer(session, Phase::Up, button, p, modifiers);
}

void key(Session& session, std::uint16_t code, std::string_view letter = {}) {
    session.key_event({KeyEvent::Phase::Down, code, 0, false, letter, letter});
}

std::uint64_t file_identity(const fs::path& path) {
    struct stat record{};
    require(::stat(path.c_str(), &record) == 0, "The real save file is present.");
    return record.st_ino;
}

void advance_frames(Session& session, unsigned count) {
    const auto deadline = FrameClock::now() + std::chrono::seconds(8);
    while (count && FrameClock::now() < deadline) {
        if (session.advance_frame()) --count;
        else std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    require(count == 0, "The input owner produced the requested frames.");
}

class Replay {
public:
    explicit Replay(const fs::path& directory) {
        options_.data_directory = directory;
        options_.skirmish_map = "Harbor.map";
        options_.threads = 1;
        save_ = directory / "CoastalHost.snapshot";
        fs::copy_file("tests/fixtures/coastal_rules.tsv", directory / "coastal_rules.tsv");
        std::ofstream map(directory / options_.skirmish_map);
        map << "COASTAL_MAP 1\n32 20 100\n";
        for (int y = 0; y < 20; ++y) {
            std::string row(32, '.');
            if (y == 6) row[7] = 'a';
            if (y == 15) row[26] = 'b';
            if (y == 12) row[8] = '#';
            map << row << '\n';
        }
        map.close();
        std::string error;
        auto loaded = open_match(directory, options_.skirmish_map, error);
        if (!loaded) throw std::runtime_error(error);
        start = std::move(*loaded);
        start.step = 101;
        camera_.center_on(start.map.starts[0], start.map);
    }

    PixelPoint point(Cell cell, Viewport raster = {1024, 768}) const {
        return project_cell(start.map, camera_, cell, int(raster.width), int(raster.height));
    }

    bool blue_body_at(Cell cell) const {
        const auto center = point(cell);
        for (int y = center.y - 8; y < center.y; ++y) {
            for (int x = center.x - 4; x <= center.x + 4; ++x) {
                const auto offset = (std::size_t(y) * 1024 + x) * 4;
                if (last_frame_[offset] == 96 && last_frame_[offset + 1] == 201 && last_frame_[offset + 2] == 240)
                    return true;
            }
        }
        return false;
    }

    void picture(std::string_view name) const {
        std::ofstream out(options_.data_directory / (std::string(name) + ".ppm"), std::ios::binary);
        out << "P6\n1024 768\n255\n";
        for (std::size_t i = 0; i < last_frame_.size(); i += 4)
            out.write(reinterpret_cast<const char*>(&last_frame_[i]), 3);
        require(out.good(), "Write the actual frame as a portable RGB image.");
    }

    World run(const World& initial, std::string_view name,
              const std::function<void(Session&)>& gestures, unsigned ticks = 0,
              Viewport raster = {1024, 768}) {
        std::string error;
        if (!save_world(save_, initial, error)) throw std::runtime_error(error);
        const auto before = file_identity(save_);
        auto runtime = create_session(options_, error);
        if (!runtime) throw std::runtime_error(error);
        key(*runtime, 101); // F9 restores initial state through the shipping session.
        gestures(*runtime);
        if (!ticks) key(*runtime, 96); // Queued before the first game tick.
        unsigned delivered = 0;
        bool saved = !ticks;
        const auto deadline = FrameClock::now() + std::chrono::seconds(8);
        while (FrameClock::now() < deadline && (!delivered || file_identity(save_) == before)) {
            if (auto frame = runtime->advance_frame()) {
                require(!frame->scene && frame->viewport == raster &&
                        frame->rgba.size() == std::size_t(raster.width) * raster.height * 4,
                        "Receive a rendered 2D frame at the expected raster dimensions.");
                require(frame->commit.index == delivered &&
                        frame->commit.requires_display_confirmation == (delivered == 0),
                        "The normal session marks only its first completed 2D frame.");
                last_frame_.assign(frame->rgba.begin(), frame->rgba.end());
                ++delivered;
                if (!saved && delivered >= ticks) { key(*runtime, 96); saved = true; }
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        }
        require(delivered && file_identity(save_) != before, "F5 atomically wrote a fresh input checkpoint.");
        runtime.reset();
        auto restored = load_world(save_, error);
        if (!restored) throw std::runtime_error(error);
        fs::copy_file(save_, options_.data_directory / (std::string(name) + ".snapshot"));
        return std::move(*restored);
    }

    void check_save_directory() const {
        auto configured = options_;
        configured.save_directory = options_.data_directory / "separate saves";
        fs::create_directory(configured.save_directory);
        const auto custom_save = configured.save_directory / save_.filename();
        auto checkpoint = start;
        checkpoint.step = 301;
        std::string error;
        if (!save_world(custom_save, checkpoint, error)) throw std::runtime_error(error);
        const auto legacy_file = file_identity(save_);
        const auto custom_file = file_identity(custom_save);

        const auto check_results = [&](const LaunchOptions& launch, const std::vector<SnapshotResult>& expected) {
            std::mutex mutex;
            std::vector<SnapshotResult> results;
            auto runtime = create_session(launch, error);
            if (!runtime) throw std::runtime_error(error);
            runtime->set_snapshot_result_handler([&](SnapshotResult result) {
                std::lock_guard lock(mutex);
                results.push_back(result);
            });
            runtime->key_event({KeyEvent::Phase::Down, 96, 0, true, {}, {}});
            runtime->key_event({KeyEvent::Phase::Up, 101, 0, false, {}, {}});
            key(*runtime, 101); // Read before any simulation ticks.
            key(*runtime, 96); // Write the loaded state back through the same session.
            const auto deadline = FrameClock::now() + std::chrono::seconds(8);
            while (FrameClock::now() < deadline) {
                runtime->advance_frame();
                {
                    std::lock_guard lock(mutex);
                    if (results.size() >= expected.size()) break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            runtime.reset();
            require(results == expected, "F9 and F5 report their actual results in input order.");
        };

        check_results(configured, {SnapshotResult::Loaded, SnapshotResult::Saved});
        require(file_identity(custom_save) != custom_file, "F5 writes the selected directory.");
        require(file_identity(save_) == legacy_file, "F5 leaves the legacy save in place.");
        auto restored = load_world(custom_save, error);
        if (!restored) throw std::runtime_error(error);
        require(restored->step == checkpoint.step, "F9 loads the selected directory.");

        auto blocked = options_;
        blocked.save_directory = options_.data_directory / "blocked saves";
        const auto destination = blocked.save_directory / save_.filename();
        require(fs::create_directories(destination), "A directory at the save path blocks both actions.");
        check_results(blocked, {SnapshotResult::LoadFailed, SnapshotResult::SaveFailed});
        require(fs::is_directory(destination), "A failed F5 leaves the blocked destination intact.");
    }

    void check_snapshot_files() const {
        const auto copies = options_.data_directory / "separate copies";
        require(fs::create_directory(copies), "Create the named saves directory.");
        const auto copy = copies / "旅程 Å.snapshot";
        const auto source = copies / "recover.snapshot";
        const auto corrupt = copies / "invalid.snapshot";
        const auto blocked = copies / "blocked.snapshot";
        const auto after_failure = copies / "after failure.snapshot";
        const auto after_f9 = copies / "after F9.snapshot";
        const auto resumed = copies / "resumed.snapshot";
        require(fs::create_directory(blocked), "A directory blocks replacement.");
        std::ofstream(corrupt) << "a damaged save";
        std::string error;
        auto initial = start;
        initial.step = 401;
        auto other = start;
        other.step = 707;
        if (!save_world(save_, initial, error) || !save_world(source, other, error) ||
            !save_world(copy, other, error)) throw std::runtime_error(error);
        const auto quick_file = file_identity(save_);
        const auto source_file = file_identity(source);
        const auto copy_file = file_identity(copy);
        const auto read_step = [&](const fs::path& path) {
            auto restored = load_world(path, error);
            if (!restored) throw std::runtime_error(error);
            return restored->step;
        };

        std::mutex mutex;
        std::vector<SnapshotResult> results;
        auto runtime = create_session(options_, error);
        if (!runtime) throw std::runtime_error(error);
        require(runtime->supports_snapshot_files(), "The regular session accepts snapshot paths.");
        runtime->set_snapshot_result_handler([&](SnapshotResult result) {
            std::lock_guard lock(mutex);
            results.push_back(result);
        });
        const auto expect = [&](const std::vector<SnapshotResult>& expected) {
            const auto deadline = FrameClock::now() + std::chrono::seconds(8);
            while (FrameClock::now() < deadline) {
                runtime->advance_frame();
                {
                    std::lock_guard lock(mutex);
                    if (results.size() >= expected.size()) {
                        require(results == expected, "Snapshot operations reported their actual results in input order.");
                        results.clear();
                        return;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            throw std::runtime_error("The snapshot worker did not report all results.");
        };

        key(*runtime, 101);
        runtime->set_snapshot_picker_open(true);
        advance_frames(*runtime, 5);
        runtime->request_snapshot(SnapshotOperation::Save, copy);
        runtime->request_snapshot(SnapshotOperation::Load, corrupt);
        runtime->request_snapshot(SnapshotOperation::Save, blocked);
        runtime->request_snapshot(SnapshotOperation::Save, after_failure);
        expect({SnapshotResult::Loaded, SnapshotResult::Saved, SnapshotResult::LoadFailed,
                SnapshotResult::SaveFailed, SnapshotResult::Saved});
        require(file_identity(copy) != copy_file && read_step(copy) == initial.step,
                "The selected file is atomically replaced with the paused state.");
        require(file_identity(save_) == quick_file && fs::is_directory(blocked) &&
                read_step(after_failure) == initial.step,
                "The quick save, blocked destination and active state survive independent copy operations.");

        runtime->request_snapshot(SnapshotOperation::Load, source);
        key(*runtime, 96);
        runtime->request_snapshot(SnapshotOperation::Load, copy);
        key(*runtime, 101);
        runtime->request_snapshot(SnapshotOperation::Save, after_f9);
        runtime->set_snapshot_picker_open(false);
        expect({SnapshotResult::Loaded, SnapshotResult::Saved, SnapshotResult::Loaded,
                SnapshotResult::Loaded, SnapshotResult::Saved});
        require(file_identity(source) == source_file && read_step(copy) == initial.step &&
                read_step(save_) == other.step && read_step(after_f9) == other.step,
                "A named load resumes its own progress and F5/F9 still use the original quick slot.");

        advance_frames(*runtime, 5);
        runtime->request_snapshot(SnapshotOperation::Save, resumed);
        expect({SnapshotResult::Saved});
        require(read_step(resumed) > other.step, "The simulation steps again after the picker closes.");
    }

    World start;
private:
    LaunchOptions options_;
    fs::path save_;
    Camera camera_;
    std::vector<std::uint8_t> last_frame_;
};

void check(Replay& replay) {
    auto& start = replay.start;
    const auto pioneer = start.entities[0].id;
    const auto collector = std::ranges::find_if(start.entities, [](const Entity& e) {
        return e.side == Side::Blue && e.kind == UnitKind::Collector;
    })->id;
    const Cell a{9, 8}, b{10, 10}, hostile{15, 8}, destination{11, 6}, rally{7, 9};
    const auto first = start.spawn(UnitKind::Skirmisher, Side::Blue, a).value();
    const auto second = start.spawn(UnitKind::Sentinel, Side::Blue, b).value();
    const auto enemy = start.spawn(UnitKind::Sentinel, Side::Copper, hostile).value();
    const auto shop = start.spawn(UnitKind::Workshop, Side::Blue, {5, 8}).value();
    const auto home = replay.point(start.find(pioneer)->position);
    const auto first_pixel = replay.point(a), second_pixel = replay.point(b);
    const auto enemy_pixel = replay.point(hostile), goal_pixel = replay.point(destination);
    const auto shift = static_cast<InputModifiers>(Modifier::Shift);
    const auto option = static_cast<InputModifiers>(Modifier::Option);

    auto selected = replay.run(start, "00-select", [&](Session& s) { click(s, 0, first_pixel); });
    require(selected.side(Side::Blue).selected == std::vector<EntityId>{first} &&
            replay.blue_body_at(a) && !replay.blue_body_at(destination), "The selected actor is drawn at its starting cell.");
    replay.picture("before-move");
    auto moving = replay.run(selected, "01-left-move", [&](Session& s) {
        click(s, 0, first_pixel); click(s, 0, goal_pixel);
    });
    require(moving.side(Side::Blue).selected == std::vector<EntityId>{first} &&
            moving.find(first)->order == OrderKind::Move && moving.find(first)->destination == destination,
            "Left ground click orders the selected actor.");
    auto advanced = replay.run(moving, "02-moved", [](Session&) {}, 8);
    require(advanced.find(first)->position != a && !replay.blue_body_at(a) &&
            replay.blue_body_at(advanced.find(first)->position), "The same actor leaves its starting pixels and appears at its new world position.");
    replay.picture("after-move");
    auto target = replay.run(moving, "03-enemy-focus", [&](Session& s) { click(s, 0, enemy_pixel); });
    require(target.find(first)->focus == enemy && target.find(first)->order == OrderKind::AttackMove &&
            target.find(first)->destination == hostile, "Clicking an enemy focuses that exact entity.");
    auto impact = replay.run(target, "16-attack-impact", [](Session&) {}, 40);
    require(!impact.find(enemy) || impact.find(enemy)->hp < start.find(enemy)->hp,
            "The selected shooter damages the clicked enemy through ordinary simulation.");
    auto switched = replay.run(moving, "04-shift-toggle", [&](Session& s) {
        click(s, 0, second_pixel, shift); click(s, 0, first_pixel, shift);
    });
    require(switched.side(Side::Blue).selected == std::vector<EntityId>{second}, "Shift adds and removes individual own units.");
    auto friendly = replay.run(switched, "05-own-switch", [&](Session& s) { click(s, 0, first_pixel); });
    require(friendly.side(Side::Blue).selected == std::vector<EntityId>{first}, "An unselected friendly receives selection.");
    auto cancelled = replay.run(moving, "06-right-clear", [&](Session& s) { click(s, 1, enemy_pixel); });
    require(cancelled.side(Side::Blue).selected.empty() && cancelled.find(first)->destination == destination &&
            cancelled.find(first)->focus == no_entity, "A right click clears selection and preserves the issued order.");
    auto dragged = replay.run(moving, "07-right-pan", [&](Session& s) {
        pointer(s, Phase::Down, 1, first_pixel);
        pointer(s, Phase::Drag, 1, {first_pixel.x + 48, first_pixel.y + 12});
        pointer(s, Phase::Up, 1, {first_pixel.x + 48, first_pixel.y + 12});
        click(s, 0, {second_pixel.x + 48, second_pixel.y + 12});
    });
    require(dragged.side(Side::Blue).selected == std::vector<EntityId>{second}, "Right drag pans the next pointer hit by its measured pixel delta.");
    auto out_and_back = replay.run(moving, "08-round-trip-drag", [&](Session& s) {
        pointer(s, Phase::Down, 1, first_pixel);
        pointer(s, Phase::Drag, 1, {first_pixel.x + 10, first_pixel.y});
        pointer(s, Phase::Up, 1, first_pixel);
    });
    require(out_and_back.side(Side::Blue).selected == std::vector<EntityId>{first}, "Returning a right drag to the press point retains selection.");
    auto deployed = replay.run(start, "09-deploy", [&](Session& s) { click(s, 0, home); click(s, 0, home); });
    require(deployed.find(pioneer)->kind == UnitKind::Hub && deployed.find(pioneer)->position == start.map.starts[0],
            "Clicking the selected Pioneer deploys the same entity in place.");
    auto no_build = replay.run(deployed, "10-cancel-construction", [&](Session& s) {
        click(s, 0, first_pixel); key(s, 0, "g"); click(s, 1, goal_pixel); click(s, 0, goal_pixel);
    });
    require(no_build.entities.size() == deployed.entities.size() && no_build.side(Side::Blue).funds == deployed.side(Side::Blue).funds &&
            no_build.side(Side::Blue).selected == std::vector<EntityId>{first} && no_build.find(first)->destination == destination,
            "Right click cancels placement, preserving selection and funds for the next ground order.");
    auto rallied = replay.run(start, "11-workshop-rally", [&](Session& s) {
        click(s, 0, replay.point(start.find(shop)->position)); click(s, 0, replay.point(rally));
    });
    require(rallied.side(Side::Blue).rally == rally, "The selected workshop sets its rally by left click.");
    auto no_rally = replay.run(moving, "17-cancel-rally", [&](Session& s) {
        key(s, 0, "t"); click(s, 1, goal_pixel); click(s, 0, replay.point(rally));
    });
    require(no_rally.side(Side::Blue).rally == moving.side(Side::Blue).rally &&
            no_rally.find(first)->destination == rally, "A right click cancels an armed rally and restores movement.");
    auto forced = replay.run(moving, "12-option-ground", [&](Session& s) { click(s, 0, enemy_pixel, option); });
    require(forced.find(first)->order == OrderKind::Move && forced.find(first)->destination == hostile &&
            forced.find(first)->focus == no_entity, "Option uses the ground under a target for a move order.");
    auto rectangle = replay.run(start, "13-box", [&](Session& s) {
        const PixelPoint from{std::min(first_pixel.x, second_pixel.x) - 1, std::min(first_pixel.y, second_pixel.y) - 1};
        const PixelPoint to{std::max(first_pixel.x, second_pixel.x) + 1, std::max(first_pixel.y, second_pixel.y) + 1};
        pointer(s, Phase::Down, 0, from); pointer(s, Phase::Drag, 0, to); pointer(s, Phase::Up, 0, to);
    });
    require(rectangle.side(Side::Blue).selected == std::vector<EntityId>{first,second}, "The left marquee selects both covered actors.");
    auto denied = replay.run(moving, "14-impassable", [&](Session& s) { click(s, 0, replay.point({8, 12})); });
    require(denied.find(first)->destination == destination && denied.side(Side::Blue).selected == std::vector<EntityId>{first},
            "Impassable terrain preserves selection and the previous valid order.");
    auto support = replay.run(start, "15-unarmed", [&](Session& s) {
        click(s, 0, replay.point(start.find(collector)->position)); click(s, 0, enemy_pixel);
    });
    require(support.find(collector)->focus == no_entity && support.find(collector)->order == OrderKind::Idle,
            "An unarmed selection cannot issue an attack.");
    constexpr Viewport old_raster{1024, 768}, resized_raster{1201, 801};
    auto resized = replay.run(start, "18-live-resize", [&](Session& s) {
        require(s.fills_window() && s.viewport() == old_raster, "The regular host matches the live window.");
        pointer(s, Phase::Down, 0, home);
        s.set_display_metrics(resized_raster.width, resized_raster.height, 2.0);
        s.pointer_event({Phase::Up, 0, double(home.x), double(home.y), 0, 1, old_raster});
        const auto goal = replay.point(destination, resized_raster);
        const auto input = remap_viewport_point({goal.x + 0.5, goal.y + 0.5}, resized_raster, old_raster);
        s.pointer_event({Phase::Down, 0, input.x, input.y, 0, 1, old_raster});
        s.pointer_event({Phase::Up, 0, input.x, input.y, 0, 1, old_raster});
    }, 0, resized_raster);
    require(resized.side(Side::Blue).selected == std::vector<EntityId>{pioneer} &&
            resized.find(pioneer)->destination == destination,
            "A resize during a click retains selection and a queued old-raster click routes to the intended cell.");
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc > 2) throw std::runtime_error("Provide at most one new output directory.");
        fs::path directory;
        if (argc == 2) {
            directory = argv[1];
            require(fs::create_directory(directory), "Use a new evidence directory.");
        } else {
            auto name = (fs::temp_directory_path() / "coastal-pointer-XXXXXX").string();
            require(::mkdtemp(name.data()), "Create a scratch directory.");
            directory = name;
        }
        Replay replay(directory);
        check(replay);
        replay.check_save_directory();
        replay.check_snapshot_files();
        if (argc == 1) fs::remove_all(directory);
        std::cout << "PASS 19 public 2D pointer checkpoints, live resize, quick saves and named snapshot files\n";
    } catch (const std::exception& error) {
        std::cerr << "classic_pointer_test: " << error.what() << '\n';
        return 1;
    }
}
