// SPDX-License-Identifier: GPL-3.0-only
#include "fixture_input_probe.h"
#include "input_view.h"
#import <CoreGraphics/CoreGraphics.h>
#import <QuartzCore/QuartzCore.h>

#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string_view>

namespace {

constexpr unsigned space_key = 49;

bool is_space(NSEvent* event) {
    return event.keyCode == space_key || [event.charactersIgnoringModifiers isEqualToString:@" "];
}

unsigned long modifier_flags(NSEvent* event) {
    return event.modifierFlags & NSEventModifierFlagDeviceIndependentFlagsMask;
}

// The scope is the synchronous fixture callback on the input view's thread.
thread_local double dispatched_stamp;
thread_local long long dispatched_tag;

constexpr double stable_seconds = 0.8;
constexpr double hidden_seconds = 0.15;

enum class Transition { BeforeHide, Hiding, Restoring };

struct WindowSample {
    double time;
    NSInteger number;
    unsigned display;
    NSRect frame;
    pid_t pid, frontmost;
    bool hidden, ordered, active, key, first, suspended, modal, visible;

    bool focused() const { return active && key && first && !suspended && !modal && visible; }
    bool owns_foreground() const { return active && key && first && !modal && !hidden && ordered && frontmost == pid; }
    bool foreground() const { return owns_foreground() && !suspended && visible; }
    bool fully_hidden() const { return hidden && !ordered && !active && !key && !visible && frontmost != pid; }
};

WindowSample sample_window(NSWindow* window, CoastalInputView* view, bool restore_probe) {
    const auto frontmost = restore_probe ? NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier : 0;
    return {CACurrentMediaTime(), window.windowNumber,
            [window.screen.deviceDescription[@"NSScreenNumber"] unsignedIntValue], window.frame,
            restore_probe ? NSProcessInfo.processInfo.processIdentifier : 0, frontmost,
            restore_probe && NSApp.isHidden, restore_probe && window.isVisible,
            bool(NSApp.isActive), NSApp.keyWindow == window,
            window.firstResponder == view, bool([view gameInputSuspended]), NSApp.modalWindow != nil,
            bool(window.occlusionState & NSWindowOcclusionStateVisible)};
}

void record_restore_state(const char* stage, const WindowSample& sample) {
    std::fprintf(stdout, "FIXTURE_RESTORE_STATE %s %.9f %d %ld %u %.3f %.3f %.3f %.3f %d %d %d %d %d %d %d %d %d\n",
                 stage, sample.time, sample.pid, static_cast<long>(sample.number), sample.display,
                 NSMinX(sample.frame), NSMinY(sample.frame), NSWidth(sample.frame), NSHeight(sample.frame),
                 sample.hidden, sample.ordered, sample.active, sample.key, sample.first, sample.suspended,
                 sample.modal, sample.visible, sample.frontmost);
    std::fflush(stdout);
}

void record_display_mode(NSWindow* window, unsigned display) {
    CGDisplayModeRef mode = CGDisplayCopyDisplayMode(display);
    if (!mode) return;
    std::fprintf(stdout, "FIXTURE_DRAWABLE_DISPLAY %u %.6f %zu %zu %zu %zu %.6f\n",
                 display, window.backingScaleFactor, CGDisplayModeGetWidth(mode), CGDisplayModeGetHeight(mode),
                 CGDisplayModeGetPixelWidth(mode), CGDisplayModeGetPixelHeight(mode), CGDisplayModeGetRefreshRate(mode));
    CGDisplayModeRelease(mode);
}

}  // namespace

namespace coastal::macos_host::fixture_input {

bool enabled() noexcept {
    static const bool requested = [] {
        const auto* value = std::getenv("COASTAL_FIXTURE_LOCAL_SPACE_CONTROL");
        return value && std::string_view(value) == "1";
    }();
    return requested;
}

unsigned maximum_drawables() {
    const auto* setting = std::getenv("COASTAL_FIXTURE_MAX_DRAWABLES");
    if (!setting || !enabled()) return 0;
    const std::string_view value(setting);
    if (value == "2") return 2;
    if (value == "3") return 3;
    throw std::invalid_argument("Expected 2 or 3 fixture drawables");
}

void record_stage(const char* name) {
    std::fprintf(stdout, "FIXTURE_CONTROL_STAGE %s %.9f %d\n", name, CACurrentMediaTime(),
                 NSProcessInfo.processInfo.processIdentifier);
    std::fflush(stdout);
}

KeyDispatch::KeyDispatch(NSEvent* event, CoastalInputView* view, bool key_down) noexcept
    : sampled_(enabled() && key_down && is_space(event)) {
    if (!sampled_) return;
    const auto cg = event.CGEvent;
    const auto cg_stamp = cg ? CGEventGetTimestamp(cg) : 0;
    dispatched_stamp = event.timestamp;
    dispatched_tag = cg ? CGEventGetIntegerValueField(cg, kCGEventSourceUserData) : 0;
    std::fprintf(stdout, "FIXTURE_SPACE_VIEW %.9f %.9f %lld %u %d %d %d %d %lu %ld %ld %lu %llu\n",
                 CACurrentMediaTime(), dispatched_stamp, dispatched_tag, unsigned(event.keyCode),
                 [view gameInputSuspended] != NO, [event.characters isEqualToString:@" "] != NO,
                 [event.charactersIgnoringModifiers isEqualToString:@" "] != NO, event.isARepeat != NO,
                 static_cast<unsigned long>(event.type), static_cast<long>(event.windowNumber),
                 static_cast<long>(view.window.windowNumber), modifier_flags(event),
                 static_cast<unsigned long long>(cg_stamp));
}

KeyDispatch::~KeyDispatch() {
    if (!sampled_) return;
    dispatched_stamp = 0;
    dispatched_tag = 0;
}

void record_color_key(std::uint64_t generation, unsigned key_code) noexcept {
    std::fprintf(stdout, "FIXTURE_COLOR_KEY %llu %lld %u %.9f %.9f\n",
                 static_cast<unsigned long long>(generation), dispatched_tag, key_code,
                 dispatched_stamp, CACurrentMediaTime());
}

}  // namespace coastal::macos_host::fixture_input

@implementation CoastalFixtureInputProbe {
    __weak NSWindow* _window;
    __weak CoastalInputView* _view;
    id _monitor;
    NSTimer* _timer;
    double _stableSince, _enqueuedAt;
    NSRect _frame;
    NSInteger _number;
    unsigned _display, _focus;
    CoastalFixturePresentedDrawable _presentedDrawable;
    bool _hideAndRestore, _didHide, _didUnhide, _sawRestoredFocus;
    Transition _transition;
    double _hiddenSince, _restoredSince;
}

- (instancetype)initWithWindow:(NSWindow*)window
                          view:(CoastalInputView*)view
             presentedDrawable:(CoastalFixturePresentedDrawable)presentedDrawable {
    if (!(self = [super init])) return nil;
    _window = window;
    _view = view;
    const auto* restore = std::getenv("COASTAL_FIXTURE_HIDE_AND_RESTORE");
    _hideAndRestore = restore && std::string_view(restore) == "1";
    if (_hideAndRestore) {
        _presentedDrawable = [presentedDrawable copy];
        _transition = Transition::BeforeHide;
        auto* center = NSNotificationCenter.defaultCenter;
        [center addObserver:self selector:@selector(observeVisibility:)
                       name:NSApplicationDidHideNotification object:NSApp];
        [center addObserver:self selector:@selector(observeVisibility:)
                       name:NSApplicationDidUnhideNotification object:NSApp];
    }
    __weak CoastalFixtureInputProbe* weak = self;
    _monitor = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown
        handler:^NSEvent*(NSEvent* event) {
            [weak observeKey:event];
            return event;
        }];
    _timer = [NSTimer timerWithTimeInterval:0.025 repeats:YES block:^(NSTimer* timer) {
        (void)timer;
        [weak pollWindow];
    }];
    [NSRunLoop.mainRunLoop addTimer:_timer forMode:NSRunLoopCommonModes];
    return self;
}

- (void)stop {
    [_timer invalidate];
    _timer = nil;
    if (_monitor) [NSEvent removeMonitor:_monitor];
    _monitor = nil;
    if (_hideAndRestore) [NSNotificationCenter.defaultCenter removeObserver:self];
}

- (void)observeVisibility:(NSNotification*)notification {
    const bool hidden = [notification.name isEqualToString:NSApplicationDidHideNotification];
    if (hidden) _didHide = true;
    else _didUnhide = true;
    record_restore_state(hidden ? "did-hide" : "did-unhide", sample_window(_window, _view, true));
}

- (void)observeKey:(NSEvent*)event {
    if (!is_space(event)) return;
    const auto cg = event.CGEvent;
    const auto tag = cg ? CGEventGetIntegerValueField(cg, kCGEventSourceUserData) : 0;
    const auto stamp = cg ? CGEventGetTimestamp(cg) : 0;
    NSWindow* window = _window;
    std::fprintf(stdout, "FIXTURE_SPACE_LOCAL %.9f %.9f %lld %llu %u %ld %d %d %d %d %d %d %d %d %lu %ld %lu\n",
                 CACurrentMediaTime(), event.timestamp, static_cast<long long>(tag),
                 static_cast<unsigned long long>(stamp), unsigned(event.keyCode),
                 static_cast<long>(event.window.windowNumber), event.window == window,
                 NSApp.keyWindow == window, window.firstResponder == _view, [_view gameInputSuspended] != NO,
                 [event.characters isEqualToString:@" "] != NO,
                 [event.charactersIgnoringModifiers isEqualToString:@" "] != NO,
                 event.isARepeat != NO, NSApp.modalWindow != nil, static_cast<unsigned long>(event.type),
                 static_cast<long>(event.windowNumber), modifier_flags(event));
}

- (void)failWindowChange {
    coastal::macos_host::fixture_input::record_stage("window-changed");
    [self stop];
    [NSApp terminate:nil];
}

- (void)pollTransition:(const WindowSample&)sample {
    if (sample.number != _number || !NSEqualRects(sample.frame, _frame) ||
        (sample.display && sample.display != _display)) {
        [self failWindowChange];
        return;
    }
    if (_transition == Transition::Hiding) {
        if (_didHide && sample.fully_hidden() && !_didUnhide) {
            if (!_hiddenSince) _hiddenSince = sample.time;
            if (sample.time - _hiddenSince >= hidden_seconds) {
                _transition = Transition::Restoring;
                record_restore_state("restore-request", sample);
                [NSApp unhide:self];
            }
        } else if (_hiddenSince || _didUnhide) {
            [self failWindowChange];
        }
        return;
    }
    if (!_didUnhide || sample.display != _display || !sample.foreground()) {
        if (_sawRestoredFocus) {
            // AppKit can briefly suspend or occlude the same frontmost window while unhide settles.
            if (_didUnhide && sample.display == _display && sample.owns_foreground()) {
                _restoredSince = _stableSince = 0;
            } else {
                [self failWindowChange];
            }
        }
        return;
    }
    if (!_restoredSince) {
        _sawRestoredFocus = true;
        _restoredSince = _stableSince = sample.time;
        record_restore_state("restored", sample);
        return;
    }
    if (sample.time - _restoredSince < stable_seconds || sample.time < 32.0) return;
    const auto baseline = _presentedDrawable(_restoredSince);
    if (!baseline) return;
    const double observed_at = CACurrentMediaTime();
    const auto& row = baseline->row;
    std::fprintf(stdout, "FIXTURE_RESTORE_BASELINE %.9f %llu %llu %llu %.9f %.9f\n",
                 observed_at, static_cast<unsigned long long>(baseline->submission),
                 static_cast<unsigned long long>(row.commit), static_cast<unsigned long long>(row.drawable_id),
                 row.presented_at, row.presented_callback);
    std::fflush(stdout);
    [self enqueueSpace];
}

- (void)pollWindow {
    const auto sample = sample_window(_window, _view, _hideAndRestore);
    const unsigned focus = 1 + sample.active + (sample.key << 1) + (sample.first << 2) +
        (sample.suspended << 3) + (sample.modal << 4) + (sample.visible << 5);
    if (focus != _focus) {
        std::fprintf(stdout, "FIXTURE_SPACE_FOCUS %.9f %ld %d %d %d %d %d %d\n",
                     sample.time, static_cast<long>(sample.number), sample.active, sample.key, sample.first,
                     sample.suspended, sample.modal, sample.visible);
        std::fflush(stdout);
        _focus = focus;
    }
    const bool ready = sample.number > 0 && sample.display &&
        (_hideAndRestore ? sample.foreground() : sample.focused());
    const bool same_window = sample.number == _number && sample.display == _display && NSEqualRects(sample.frame, _frame);
    if (_hideAndRestore && _transition != Transition::BeforeHide) record_restore_state("poll", sample);
    if (_enqueuedAt) {
        if (!ready || !same_window) {
            [self failWindowChange];
        } else if (sample.time - _enqueuedAt >= 1.1) {
            std::fprintf(stdout, "FIXTURE_LOCAL_CONTROL_EXIT %.9f\n", sample.time);
            if (coastal::macos_host::fixture_input::maximum_drawables()) record_display_mode(_window, sample.display);
            [self stop];
            [NSApp terminate:nil];
        }
        return;
    }
    if (_hideAndRestore && _transition != Transition::BeforeHide) {
        [self pollTransition:sample];
        return;
    }
    if (!ready || !same_window || !_stableSince) {
        _stableSince = ready ? sample.time : 0;
        _number = sample.number;
        _display = sample.display;
        _frame = sample.frame;
        return;
    }
    if (sample.time - _stableSince >= stable_seconds && sample.time >= 32.0) {
        if (_hideAndRestore) {
            _transition = Transition::Hiding;
            record_restore_state("hide-request", sample);
            [NSApp hide:self];
        } else {
            [self enqueueSpace];
        }
    }
}

- (void)enqueueSpace {
    const auto created = CACurrentMediaTime();
    // AppKit may copy a queued event. A random native timestamp from 30–32
    // seconds earlier identifies it across copies. Use real host times below.
    constexpr std::uint64_t micros_per_second = 1'000'000;
    const auto marker = (static_cast<std::uint64_t>(created) - 31) * micros_per_second
        + 1 + arc4random_uniform(999'998);
    NSEvent* down = [NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint modifierFlags:0
                                  timestamp:double(marker) / micros_per_second windowNumber:_number context:nil
                                  characters:@" " charactersIgnoringModifiers:@" " isARepeat:NO keyCode:space_key];
    NSEvent* up = [NSEvent keyEventWithType:NSEventTypeKeyUp location:NSZeroPoint modifierFlags:0
                                timestamp:double(marker + 1'000) / micros_per_second windowNumber:_number context:nil
                                characters:@" " charactersIgnoringModifiers:@" " isARepeat:NO keyCode:space_key];
    if (!down || !up) return;
    const auto enqueue_begin = CACurrentMediaTime();
    [NSApp postEvent:down atStart:NO];
    _enqueuedAt = CACurrentMediaTime();
    [NSApp postEvent:up atStart:NO];
    std::fprintf(stdout, "FIXTURE_LOCAL_CONTROL_QUEUE_V3 %.9f %.9f %.9f %.9f %ld %u %.3f %.3f %.3f %.3f"
                         " %llu %.9f %lu %ld %u %d %lu %d %d\n",
                 created, enqueue_begin, _enqueuedAt, _stableSince, static_cast<long>(_number), _display,
                 NSMinX(_frame), NSMinY(_frame), NSWidth(_frame), NSHeight(_frame),
                 static_cast<unsigned long long>(marker), down.timestamp,
                 static_cast<unsigned long>(down.type), static_cast<long>(down.windowNumber),
                 unsigned(down.keyCode), down.isARepeat != NO, modifier_flags(down),
                 [down.characters isEqualToString:@" "] != NO,
                 [down.charactersIgnoringModifiers isEqualToString:@" "] != NO);
    coastal::macos_host::fixture_input::record_stage("space-queued");
}

@end
