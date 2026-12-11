// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace coastal::macos_host {

// RuntimeInterval observes the session's nominal cadence. WallClockBackpressure
// produces as FIFO space opens and still feeds the simulation measured time.
enum class ProducerPacing { RuntimeInterval, WallClockBackpressure };

enum class MouseControlMode { ModernRightClick = 0, ClassicLeftClick = 1 };
enum class ViewScaleMode { Auto = 0, Wider = 1, ClassicClose = 2, Classic43 = 3 };

struct WindowSize {
    unsigned width, height; // AppKit content points (or pixels for --viewport).
};

struct LaunchOptions {
    std::filesystem::path data_directory;
    std::string skirmish_map;
    bool strict_audit = false;
    bool help = false;
    bool stress = false;
    unsigned threads = 1;
    bool adaptive_ai = false;
    bool cycle_views = false;
    std::filesystem::path script_file;
    std::filesystem::path script_output;
    std::optional<bool> fullscreen;
    std::optional<WindowSize> window_size;
    std::optional<WindowSize> viewport;
    std::optional<MouseControlMode> mouse_mode;
    ProducerPacing producer_pacing = ProducerPacing::RuntimeInterval;
    std::filesystem::path save_directory;
};

enum class FixtureReplay { Disabled, Enabled };

// Arguments exclude argv[0]. An omitted directory or map is represented by an empty value.
std::optional<LaunchOptions> parse_launch_options(
    std::span<const std::string_view> arguments, std::string& error,
    FixtureReplay replay = FixtureReplay::Disabled);
std::optional<std::filesystem::path> validate_data_directory(
    const std::filesystem::path& path, std::string& error);
std::optional<std::filesystem::path> validate_save_directory(
    const std::filesystem::path& path, std::string& error);

}  // namespace coastal::macos_host
