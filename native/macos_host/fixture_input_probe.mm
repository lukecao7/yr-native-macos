// SPDX-License-Identifier: GPL-3.0-only
#include "fixture_input_probe.h"
#include "input_view.h"
#import <QuartzCore/QuartzCore.h>

#include <cstdio>
#include <cstdlib>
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

}  // namespace

namespace coastal::macos_host::fixture_input {

bool enabled() noexcept {
    static const bool requested = [] {
        const auto* value = std::getenv("COASTAL_FIXTURE_LOCAL_SPACE_CONTROL");
        return value && std::string_view(value) == "1";
    }();
    return requested;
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
}

- (instancetype)initWithWindow:(NSWindow*)window view:(CoastalInputView*)view {
    if (!(self = [super init])) return nil;
    _window = window;
    _view = view;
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

- (void)pollWindow {
    NSWindow* window = _window;
    const auto now = CACurrentMediaTime();
    const auto number = window.windowNumber;
    const auto display = [window.screen.deviceDescription[@"NSScreenNumber"] unsignedIntValue];
    const auto frame = window.frame;
    const bool active = NSApp.isActive;
    const bool key = NSApp.keyWindow == window;
    const bool first = window.firstResponder == _view;
    const bool suspended = [_view gameInputSuspended];
    const bool modal = NSApp.modalWindow != nil;
    const bool visible = window.occlusionState & NSWindowOcclusionStateVisible;
    const unsigned focus = 1 + active + (key << 1) + (first << 2) + (suspended << 3) +
        (modal << 4) + (visible << 5);
    if (focus != _focus) {
        std::fprintf(stdout, "FIXTURE_SPACE_FOCUS %.9f %ld %d %d %d %d %d %d\n",
                     now, static_cast<long>(number), active, key, first, suspended, modal, visible);
        std::fflush(stdout);
        _focus = focus;
    }
    const bool ready = window && active && key && first && !suspended && !modal && visible && number > 0 && display;
    const bool same_window = number == _number && display == _display && NSEqualRects(frame, _frame);
    if (_enqueuedAt) {
        if (!ready || !same_window) {
            coastal::macos_host::fixture_input::record_stage("window-changed");
        } else if (now - _enqueuedAt >= 1.1) {
            std::fprintf(stdout, "FIXTURE_LOCAL_CONTROL_EXIT %.9f\n", now);
        } else {
            return;
        }
        [self stop];
        [NSApp terminate:nil];
        return;
    }
    if (!ready || !same_window || !_stableSince) {
        _stableSince = ready ? now : 0;
        _number = number;
        _display = display;
        _frame = frame;
        return;
    }
    if (now - _stableSince >= 0.8 && now >= 32.0) [self enqueueSpace];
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
