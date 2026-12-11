// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "frame_loop.h"
#include "launch_options.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string_view>

namespace coastal::rts::view3d {
struct TerrainMesh;
struct SceneFrame;
}

namespace coastal::macos_host {

struct Viewport {
    std::uint32_t width;
    std::uint32_t height;
    bool operator==(const Viewport&) const noexcept = default;
};

struct Frame {
    FrameCommit commit;
    // Tightly packed, top-left origin, opaque RGBA8. Without an owner, valid until the next advance.
    std::span<const std::uint8_t> rgba;
    // An optional owner for the pixel storage. When supplied, the span must stay
    // valid and its bytes unchanged until the last reference is released.
    std::shared_ptr<const void> rgba_owner{};
    // A live Metal scene may replace RGBA pixels until the next advance.
    const rts::view3d::SceneFrame* scene = nullptr;
    // Optional dimensions of this frame; zero means session->viewport().
    Viewport viewport{0, 0};
};

using InputModifiers = std::uint64_t;

// AppKit's device-independent flag values. Events also retain the other bits.
enum class Modifier : InputModifiers {
    CapsLock = 1ULL << 16, Shift = 1ULL << 17, Control = 1ULL << 18,
    Option = 1ULL << 19, Command = 1ULL << 20, Function = 1ULL << 23,
};

struct PointerEvent {
    enum class Phase { Down, Drag, Up, Move, Enter, Leave };
    Phase phase;
    std::uint32_t button;
    double x;
    double y;
    InputModifiers modifiers = 0;
    std::uint32_t click_count = 0;
    Viewport input_viewport{}; // Raster used by the host to convert this event.
};

struct ScrollEvent {
    double x;
    double y;
    double delta_x;
    double delta_y;
    double scrolling_delta_x;
    double scrolling_delta_y;
    InputModifiers modifiers;
    std::uint32_t phase;
    std::uint32_t momentum_phase;
    bool precise;
    bool inverted;
    Viewport input_viewport{};
};

struct KeyEvent {
    enum class Phase { Down, Up, ModifiersChanged };
    Phase phase;
    std::uint16_t key_code;
    InputModifiers modifiers;
    bool repeat;
    // Borrowed UTF-8 for the duration of key_event().
    std::string_view characters;
    std::string_view characters_ignoring_modifiers;
};

enum class SnapshotOperation { Save, Load };
enum class SnapshotResult { Saved, SaveFailed, Loaded, LoadFailed };

class Session {
public:
    using FrameReadyHandler = std::function<void()>;
    using SnapshotResultHandler = std::function<void(SnapshotResult)>;
    virtual ~Session() = default;
    virtual Viewport viewport() const noexcept = 0;
    // The dimensions of the next deliverable frame when viewport changes dynamically.
    virtual Viewport next_frame_viewport() const noexcept { return viewport(); }
    virtual bool fills_window() const noexcept { return false; }
    // Called on the AppKit main thread whenever backing pixel dimensions or scale change.
    virtual void set_display_metrics(std::uint32_t /*backing_width*/, std::uint32_t /*backing_height*/,
                                     double /*backing_scale*/) noexcept {}
    virtual FrameClock::duration frame_interval() const noexcept = 0;
    // A real-time frame producer supplies this interval immediately before
    // advancing. The first frame after startup or resume receives zero.
    virtual void set_frame_elapsed(std::chrono::nanoseconds) noexcept {}
    virtual void reset_frame_elapsed() noexcept {}
    // The host reports real display pulses on its main thread. The frame
    // producer may supply the ordered camera sample on the simulation owner.
    virtual void observe_display_pulse(FrameClock::time_point) noexcept {}
    virtual void set_camera_sample_time(FrameClock::time_point) noexcept {}
    // Called by the AppKit main thread. Return promptly and report no frame
    // while waiting for work. Each ready frame gets a sequential index.
    virtual std::optional<Frame> advance_frame() = 0;
    // Opt-in runtimes render directly into a tightly packed shared RGBA8 frame.
    // The target is borrowed for this call. Return its full span in Frame::rgba
    // and do not retain it. If the target is unavailable, the host skips the tick.
    virtual bool has_software_cursor() const noexcept { return false; }
    // Sessions using modern right-click controls on macOS can opt in to mapping
    // pure Control + Left-Click to a plain secondary click (button 1), leaving
    // Ctrl + Right-Click for force-fire and Classic Left-Click mode untouched.
    virtual bool maps_control_left_to_secondary_click() const noexcept { return false; }
    virtual bool supports_shared_frames() const noexcept { return false; }
    virtual std::optional<Frame> advance_frame_into(std::span<std::uint8_t>) {
        return advance_frame();
    }
    // A resizable frame target identifies its shape as well as its byte count.
    virtual std::optional<Frame> advance_frame_into(std::span<std::uint8_t> target, Viewport) {
        return advance_frame_into(target);
    }
    // Optional async hint; it never represents a presentation or advances the
    // session. The handler may run on a publisher thread (or immediately when
    // installed over ready frames), and must only schedule host work promptly.
    // Registration/revocation synchronize with publication. Clearing revokes
    // the registration; a notification already in flight may still arrive.
    // Deactivate host callback state and clear this before joining a publisher.
    virtual bool supports_frame_ready_notifications() const noexcept { return false; }
    virtual void set_frame_ready_handler(FrameReadyHandler) noexcept {}
    // Reports the completed save or load on the input owner. A worker session
    // installs the handler in input order; the callback must not wait for AppKit.
    virtual void set_snapshot_result_handler(SnapshotResultHandler) noexcept {}
    // A session that supports explicit snapshot files can suspend simulation
    // for a system file picker and process its chosen path in game input order.
    virtual bool supports_snapshot_files() const noexcept { return false; }
    virtual void set_snapshot_picker_open(bool) noexcept {}
    virtual void request_snapshot(SnapshotOperation, std::filesystem::path) noexcept {}
    // Normal shutdown on the host thread. Stop accepting work and finish any
    // queued inputs on their owner, including snapshot result callbacks. This
    // does not produce frames, and may rethrow a worker failure. Use ordinary
    // destruction when abandoning work after an error.
    virtual void finish_pending_inputs() {}
    virtual void pointer_event(PointerEvent event) noexcept = 0;
    virtual void scroll_event(ScrollEvent) noexcept {}
    virtual void key_event(KeyEvent) noexcept {}
    virtual void input_focus_lost() noexcept {}
    virtual std::shared_ptr<const rts::view3d::TerrainMesh> terrain_for_metal() { return {}; }
    virtual void scene_available(bool) noexcept {}
};

// Implemented by the runtime linked with the host. Options carry the resolved
// data directory, requested map name and audit mode. Empty means startup failed.
std::unique_ptr<Session> create_session(const LaunchOptions& options, std::string& error);

}  // namespace coastal::macos_host
