// SPDX-License-Identifier: GPL-3.0-only
#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreVideo/CVDisplayLink.h>
#import <dispatch/dispatch.h>
#include <mach/mach_time.h>

#include "data_directory.h"
#include "frame_image.h"
#include "initial_window.h"
#include "input_view.h"
#include "metal_presenter.h"
#include "viewport_geometry.h"

#ifdef COASTAL_FIXTURE_REPLAY
#include "fixture_input_probe.h"
#include "script_replay.h"
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <exception>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace host = coastal::macos_host;

namespace {

void write_percentiles(const std::optional<host::Percentiles>& percentiles) {
    if (!percentiles) {
        std::cout << "null";
        return;
    }
    std::cout << "{\"samples\":" << percentiles->sample_count
              << ",\"p50Ns\":" << percentiles->p50.count()
              << ",\"p95Ns\":" << percentiles->p95.count()
              << ",\"p99Ns\":" << percentiles->p99.count() << '}';
}

void write_display_clock(const host::DisplayClockMetrics& clock) {
    std::ostringstream output;
    output << std::setprecision(std::numeric_limits<double>::max_digits10)
           << "{\"source\":\"CAMetalDrawable.presentedTime\",\"unit\":\"host seconds\""
           << ",\"validCallbacks\":" << clock.valid_callbacks
           << ",\"invalidCallbacks\":" << clock.invalid_callbacks
           << ",\"outOfOrderCallbacks\":" << clock.out_of_order
           << ",\"adjacentDuplicateCallbacks\":" << clock.adjacent_duplicates
           << ",\"retainedCallbacks\":" << clock.retained_callbacks;
    const auto quantity = [&output](const char* name, const auto& value) {
        output << ",\"" << name << "\":";
        if (value) output << *value; else output << "null";
    };
    quantity("firstPresentedTime", clock.first_seconds);
    quantity("lastPresentedTime", clock.last_seconds);
    quantity("uniqueTimes", clock.unique_times);
    quantity("duplicateCallbacks", clock.duplicate_callbacks);
    quantity("uniqueIntervals", clock.unique_intervals);
    quantity("elapsedSeconds", clock.elapsed_seconds);
    quantity("averageDisplayedFps", clock.average_fps);
    std::cout << output.str() << '}';
}

void write_metrics(const host::FrameMetrics& metrics, host::Viewport viewport = {},
                   const std::optional<host::MetalMetrics>& metal = std::nullopt) {
    const auto peakRss = host::process_peak_rss_bytes();
    std::cout << "MAC_HOST_METRICS {\"presenter\":";
    if (metal) std::cout << "\"metal-shared\"";
    else if (viewport.width) std::cout << "\"core-graphics\"";
    else std::cout << "null";
    std::cout << ",\"viewportWidth\":" << viewport.width
              << ",\"viewportHeight\":" << viewport.height
              << ",\"presentedFrames\":" << (metal ? metal->displayed_frames : metrics.presented_frames)
              << ",\"submittedFrames\":" << (metal ? metal->submitted_frames : metrics.presented_frames)
              << ",\"displayed3dFrames\":" << (metal ? metal->displayed_scene_frames : 0)
              << ",\"displayedModeSwitches\":" << (metal ? metal->mode_switches : 0)
              << ",\"maxSwitchIntervalNs\":" << (metal ? metal->max_switch_interval.count() : 0)
              << ",\"fullOriginalFrames\":" << (metal ? metal->displayed_original_frames : metrics.full_original_frames)
              << ",\"submittedFullOriginalFrames\":" << (metal ? metal->submitted_original_frames : metrics.full_original_frames)
              << ",\"lastOriginalActiveObjects\":";
    const auto original_objects = metal ? metal->last_original_active_objects : metrics.last_original_active_objects;
    if (original_objects) std::cout << *original_objects;
    else std::cout << "null";
    std::cout
              << ",\"activeObjects\":";
    if (metrics.active_objects) std::cout << *metrics.active_objects;
    else std::cout << "null";
    std::cout << ",\"firstHostFrameNs\":";
    if (metrics.first_present) std::cout << metrics.first_present->count();
    else std::cout << "null";
    std::cout << ",\"firstAppKitDrawNs\":";
    if (!metal && metrics.first_present) std::cout << metrics.first_present->count();
    else std::cout << "null";
    std::cout << ",\"frameWork\":";
    write_percentiles(metrics.frame_work);
    std::cout << ",\"presentationInterval\":";
    write_percentiles(metal ? metal->display_interval : metrics.presentation_interval);
    std::cout << ",\"physicalDisplayClock\":";
    if (metal) write_display_clock(metal->display_clock);
    else std::cout << "null";
    std::cout << ",\"display3dInterval\":";
    write_percentiles(metal ? metal->scene_interval : std::nullopt);
    std::cout << ",\"drawableAcquire\":";
    write_percentiles(metal ? metal->drawable_acquire : std::nullopt);
    std::cout << ",\"encodeAndSubmit\":";
    write_percentiles(metal ? metal->encode_submit : std::nullopt);
    std::cout << ",\"submissionInterval\":";
    write_percentiles(metrics.presentation_interval);
    std::cout << ",\"peakRssBytes\":";
    if (peakRss) std::cout << *peakRss;
    else std::cout << "null";
    std::cout << '}' << std::endl;
}

int startup_error(const std::string& error) {
    std::cerr << "Coastal Mac Host: " << error << '\n';
    write_metrics({});
    return 2;
}

NSString* const fullscreen_preference = @"CoastalFullscreen";

void install_app_menu(NSApplication* application) {
    NSMenu* bar = [[NSMenu alloc] init];
    NSMenuItem* entry = [[NSMenuItem alloc] init];
    NSMenu* menu = [[NSMenu alloc] init];
    NSString* name = [NSBundle.mainBundle objectForInfoDictionaryKey:@"CFBundleName"];
    if (!name) name = NSProcessInfo.processInfo.processName;
    NSMenuItem* hide = [menu addItemWithTitle:[@"Hide " stringByAppendingString:name]
                                      action:@selector(hide:) keyEquivalent:@"h"];
    hide.target = application;
    hide.keyEquivalentModifierMask = NSEventModifierFlagCommand;
    [menu addItem:NSMenuItem.separatorItem];
    NSMenuItem* quit = [menu addItemWithTitle:[@"Quit " stringByAppendingString:name]
                                      action:@selector(terminate:) keyEquivalent:@"q"];
    quit.target = application;
    [bar addItem:entry];
    entry.submenu = menu;
    application.mainMenu = bar;
}

NSMenuItem* install_file_menu(NSApplication* application, id target, SEL save, SEL load) {
    NSMenu* file = [[NSMenu alloc] initWithTitle:@"File"];
    [file addItemWithTitle:@"Save a Copy…" action:save keyEquivalent:@""].target = target;
    [file addItemWithTitle:@"Load Saved Progress…" action:load keyEquivalent:@""].target = target;
    NSMenuItem* entry = [[NSMenuItem alloc] initWithTitle:@"File" action:nil keyEquivalent:@""];
    entry.submenu = file;
    [application.mainMenu addItem:entry];
    return entry;
}

NSSavePanel* make_snapshot_panel(host::SnapshotOperation operation) {
    NSSavePanel* panel;
    if (operation == host::SnapshotOperation::Save) {
        panel = [NSSavePanel savePanel];
        panel.title = @"Save a Copy";
        panel.nameFieldStringValue = @"CoastalHost Copy.snapshot";
        panel.directoryURL = [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory
                                                                  inDomains:NSUserDomainMask].firstObject;
        panel.canCreateDirectories = YES;
        panel.allowsOtherFileTypes = NO;
        panel.canSelectHiddenExtension = NO;
        panel.extensionHidden = NO;
    } else {
        NSOpenPanel* open = [NSOpenPanel openPanel];
        open.title = @"Load Saved Progress";
        open.canChooseFiles = YES;
        open.canChooseDirectories = NO;
        open.allowsMultipleSelection = NO;
        panel = open;
    }
    // Match the filename extension without requiring a registered document
    // type or a newer macOS version than the host already requires.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    panel.allowedFileTypes = @[@"snapshot"];
#pragma clang diagnostic pop
    return panel;
}

NSMenuItem* install_view_menu(NSApplication* application, id target, SEL toggle) {
    NSMenu* view = [[NSMenu alloc] initWithTitle:@"View"];
    NSMenuItem* command = [view addItemWithTitle:@"Enter Full Screen" action:toggle keyEquivalent:@"f"];
    command.target = target;
    NSMenuItem* entry = [[NSMenuItem alloc] initWithTitle:@"View" action:nil keyEquivalent:@""];
    entry.submenu = view;
    [application.mainMenu addItem:entry];
    return command;
}

}  // namespace

@interface CoastalFrameView : CoastalInputView
- (host::Viewport)viewport;
- (BOOL)resizeViewport:(host::Viewport)viewport;
- (void)setDrawableViewport:(host::Viewport)viewport;
- (void)setUseNearestFilter:(BOOL)nearest;
- (std::optional<host::Frame>)advanceFrame;
- (void)resetFrameElapsed;
- (host::FramePresentation)presentFrame:(const host::Frame&)frame;
- (std::optional<host::MetalMetrics>)finishPresentation;
#ifdef COASTAL_FIXTURE_REPLAY
- (std::optional<host::PresentedDrawableObservation>)fixtureDrawableSubmittedAfter:(double)hostTime;
#endif
@end

@implementation CoastalFrameView {
    host::Session* _session;
    host::Viewport _viewport;
    CoastalMetalPresenter* _metal;
    CGColorSpaceRef _colorSpace;
    CGImageRef _image;
    host::FrameElapsedTime _elapsed;
    BOOL _drewImage;
    BOOL _useNearestFilter;
}

- (instancetype)initWithFrame:(NSRect)rect session:(host::Session*)session {
    if ((self = [super initWithFrame:rect session:session])) {
        _session = session;
        _viewport = session->viewport();
        _useNearestFilter = YES;
        if (session->supports_shared_frames()) {
            _metal = [[CoastalMetalPresenter alloc] initWithViewport:_viewport];
        }
        if (_metal) {
            _metal.layer.magnificationFilter = kCAFilterNearest;
            _metal.layer.minificationFilter = kCAFilterNearest;
            const auto terrain = session->terrain_for_metal();
            if (terrain) session->scene_available([_metal enableScene:terrain] == YES);
            self.layer = _metal.layer;
            self.wantsLayer = YES;
        } else {
            _colorSpace = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
            if (!_colorSpace) return nil;
        }
    }
    return self;
}

- (host::Viewport)viewport { return _viewport; }
- (host::Viewport)inputViewport { return _viewport; }

- (BOOL)resizeViewport:(host::Viewport)viewport {
    if (!viewport.width || !viewport.height) return NO;
    if (viewport == _viewport) return YES;
    if (_metal && ![_metal resizeViewport:viewport]) return NO;
    const auto previous = _viewport;
    _viewport = viewport;
    [self syncViewportTransition:previous];
    if (_image) {
        CGImageRelease(_image);
        _image = nullptr;
    }
    return YES;
}

- (void)setDrawableViewport:(host::Viewport)viewport {
    if (!_metal) return;
    const CGFloat scale = self.window.backingScaleFactor;
    if (scale > 0 && _metal.layer.contentsScale != scale) _metal.layer.contentsScale = scale;
    [_metal setDrawableViewport:viewport];
}

- (void)setUseNearestFilter:(BOOL)nearest {
    _useNearestFilter = nearest;
    if (_metal) {
        NSString* filter = nearest ? kCAFilterNearest : kCAFilterLinear;
        _metal.layer.magnificationFilter = filter;
        _metal.layer.minificationFilter = filter;
    }
}

- (void)dealloc {
    if (_image) CGImageRelease(_image);
    if (_colorSpace) CGColorSpaceRelease(_colorSpace);
}

- (BOOL)isOpaque { return YES; }

- (void)viewDidChangeBackingProperties {
    [super viewDidChangeBackingProperties];
    if (_metal) _metal.layer.contentsScale = self.window.backingScaleFactor;
}

- (std::optional<host::Frame>)advanceFrame {
    if (!_metal) {
        _session->set_frame_elapsed(_elapsed.sample());
        return _session->advance_frame();
    }
    const auto pixels = [_metal writablePixels];
    if (pixels.empty()) return std::nullopt;
    _session->set_frame_elapsed(_elapsed.sample());
    return _session->advance_frame_into(pixels, _viewport);
}

- (void)resetFrameElapsed {
    _elapsed.reset();
    _session->reset_frame_elapsed();
}

- (host::FramePresentation)presentFrame:(const host::Frame&)frame {
    [self syncFrameCursor];
    if (_metal) return [_metal presentFrame:frame];
    auto* image = host::create_rgba_frame_image(_viewport, frame, _colorSpace);
    if (!image) return host::FramePresentation::Invalid;
    if (_image) CGImageRelease(_image);
    _image = image;
    _drewImage = NO;
    self.needsDisplay = YES;
    [self displayIfNeeded];
    return _drewImage ? host::FramePresentation::Presented : host::FramePresentation::Invalid;
}

- (std::optional<host::MetalMetrics>)finishPresentation {
    if (!_metal) return std::nullopt;
    [_metal finish];
    return [_metal metrics];
}

#ifdef COASTAL_FIXTURE_REPLAY
- (std::optional<host::PresentedDrawableObservation>)fixtureDrawableSubmittedAfter:(double)hostTime {
    if (!_metal) return std::nullopt;
    return [_metal presentedDrawableSubmittedAfter:hostTime];
}
#endif

- (void)drawRect:(NSRect)dirtyRect {
    if (_metal) return;
    if (!_image) {
        [NSColor.blackColor setFill];
        NSRectFill(dirtyRect);
        return;
    }
    auto* context = NSGraphicsContext.currentContext.CGContext;
    if (!context) return;
    CGContextSetInterpolationQuality(context, _useNearestFilter ? kCGInterpolationNone : kCGInterpolationHigh);
    CGContextDrawImage(context, NSRectToCGRect(self.bounds), _image);
    _drewImage = YES;
}

@end

@interface CoastalGameCanvas : NSView
- (instancetype)initWithFrame:(NSRect)rect viewport:(host::Viewport)viewport
                      surface:(CoastalFrameView*)surface fillsWindow:(BOOL)fillsWindow;
- (void)setViewport:(host::Viewport)viewport;
@end

@implementation CoastalGameCanvas {
    host::Viewport _viewport;
    CoastalFrameView* _surface;
    BOOL _fillsWindow;
}

- (instancetype)initWithFrame:(NSRect)rect viewport:(host::Viewport)viewport
                      surface:(CoastalFrameView*)surface fillsWindow:(BOOL)fillsWindow {
    if ((self = [super initWithFrame:rect])) {
        _viewport = viewport;
        _surface = surface;
        _fillsWindow = fillsWindow;
        [self addSubview:surface];
    }
    return self;
}

- (void)setViewport:(host::Viewport)viewport {
    if (!viewport.width || !viewport.height || viewport == _viewport) return;
    _viewport = viewport;
    self.needsLayout = YES;
}

- (BOOL)isOpaque { return YES; }

- (void)setFrameSize:(NSSize)size {
    [super setFrameSize:size];
    self.needsLayout = YES;
}

- (void)viewDidChangeBackingProperties {
    [super viewDidChangeBackingProperties];
    self.needsLayout = YES;
}

- (void)layout {
    [super layout];
    const auto real = [self convertRectToBacking:self.bounds];
    const host::ViewportRect backing{NSMinX(real), NSMinY(real), NSWidth(real), NSHeight(real)};
    const auto fitted = _fillsWindow ? host::backing_rect(backing) : host::fit_viewport(backing, _viewport);
    _surface.frame = [self convertRectFromBacking:NSMakeRect(fitted.x, fitted.y, fitted.width, fitted.height)];
    const host::Viewport physical{std::uint32_t(fitted.width), std::uint32_t(fitted.height)};
    [_surface setDrawableViewport:_fillsWindow ? physical : _viewport];
    [_surface setUseNearestFilter:host::is_exact_integer_scale(fitted, _viewport)];
}

- (void)drawRect:(NSRect)dirtyRect {
    [NSColor.blackColor setFill];
    NSRectFill(dirtyRect);
}

@end

namespace {

void stop_application(NSApplication* application) {
    [application stop:nil];
    // A stop request outside event dispatch needs an event to wake -run.
    NSEvent* wake = [NSEvent otherEventWithType:NSEventTypeApplicationDefined location:NSZeroPoint
                            modifierFlags:0 timestamp:0 windowNumber:0 context:nil subtype:0 data1:0 data2:0];
    [application postEvent:wake atStart:NO];
}

std::unique_ptr<host::Session> open_session(const host::LaunchOptions& options, std::string& error) {
    std::unique_ptr<host::Session> session;
    try {
        session = host::create_session(options, error);
    } catch (const std::filesystem::filesystem_error& failure) {
        error = failure.what();
        return nullptr;
    }
    if (!session) {
        if (error.empty()) error = "The session runtime could not start.";
        return nullptr;
    }
    const auto viewport = session->viewport();
    constexpr auto maxBytes = std::uint64_t(std::numeric_limits<CFIndex>::max());
    if (viewport.width == 0 || viewport.height == 0 ||
        maxBytes / (std::uint64_t(viewport.width) * 4) < viewport.height ||
        session->frame_interval() <= host::FrameClock::duration::zero()) {
        error = "The session reported an invalid viewport or frame interval.";
        return nullptr;
    }
    return session;
}

std::unique_ptr<host::Session> open_launch_session(host::LaunchOptions& options, std::string& error) {
    if (!options.stress || !options.data_directory.empty()) {
        auto directory = host::resolve_data_directory(options.data_directory, error);
        if (!directory) return nullptr;
        options.data_directory = std::move(*directory);
    }
    return open_session(options, error);
}

}  // namespace

@interface CoastalStartupDelegate : NSObject <NSApplicationDelegate>
- (instancetype)initWithAttempt:(std::function<bool()>)attempt;
- (void)scheduleAttempt:(NSTimeInterval)delay;
- (void)startIfActive;
@end

@implementation CoastalStartupDelegate {
    std::function<bool()> _attempt;
    BOOL _starting;
    BOOL _finished;
}

- (instancetype)initWithAttempt:(std::function<bool()>)attempt {
    if ((self = [super init])) _attempt = std::move(attempt);
    return self;
}

- (void)scheduleAttempt:(NSTimeInterval)delay {
    if (_starting || _finished) return;
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(startIfActive) object:nil];
    [self performSelector:@selector(startIfActive) withObject:nil afterDelay:delay];
}

- (void)startIfActive {
    const auto action = host::interactive_ui_action(!_starting && !_finished);
    if (action == host::InitialWindowAction::Wait) return;
    if (action == host::InitialWindowAction::Retry) {
        // AppKit can report activation before the workspace changes its frontmost app.
        [self scheduleAttempt:0.05];
        return;
    }
    _starting = YES;
    _finished = _attempt() || _finished;
    _starting = NO;
    if (!_finished) [self scheduleAttempt:0];
}

- (void)applicationDidFinishLaunching:(NSNotification*)notification {
    (void)notification;
    [self scheduleAttempt:0];
}

- (void)applicationDidBecomeActive:(NSNotification*)notification {
    (void)notification;
    [self scheduleAttempt:0];
}

- (BOOL)applicationShouldHandleReopen:(NSApplication*)sender hasVisibleWindows:(BOOL)visible {
    (void)sender;
    (void)visible;
    [self scheduleAttempt:0];
    return NO;
}

- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication*)sender {
    _finished = YES;
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(startIfActive) object:nil];
    if (sender.modalWindow) [sender abortModal];
    stop_application(sender);
    return NSTerminateCancel;
}

@end

@interface CoastalAppDelegate : NSObject <NSApplicationDelegate, NSWindowDelegate, NSMenuItemValidation>
- (instancetype)initWithSession:(host::Session*)session
                      launchedAt:(host::FrameClock::time_point)launchedAt
                    stressWindow:(BOOL)stressWindow
                     windowSize:(std::optional<host::WindowSize>)windowSize
                  initiallyFull:(BOOL)initiallyFull
               persistWindowMode:(BOOL)persistWindowMode;
- (void)toggleWindowMode:(id)sender;
- (IBAction)saveCopy:(id)sender;
- (IBAction)loadSavedProgress:(id)sender;
- (void)start;
- (void)showSnapshotResult:(host::SnapshotResult)result;
- (void)makeInitialWindowKeyIfActive;
- (void)detach;
- (BOOL)startDisplayLink;
- (void)stopDisplayLink;
- (void)driveDisplayPulse:(std::uint64_t)outputHostTime;
- (void)frameReadyForDisplay:(std::uint64_t)outputHostTime;
- (void)renderFrameForDisplay:(std::uint64_t)outputHostTime;
- (void)writeSchedulingMetrics;
- (int)status;
- (host::FrameMetrics)metrics;
- (std::optional<host::MetalMetrics>)finishPresentation;
@end

namespace {

constexpr unsigned display_signal = 1, frame_ready_signal = 2;

struct DisplayPulseState {
    DisplayPulseState(CoastalAppDelegate* owner, host::FrameClock::duration interval)
        : target(owner), cadence(interval), fallback_period(interval) {}

    __weak CoastalAppDelegate* target;
    host::DisplayCadence cadence;
    const host::FrameClock::duration fallback_period;
    std::atomic<bool> active{true};
    std::atomic<unsigned> pending_signals{0};
    std::atomic<bool> waiting_for_frame{false};
    std::atomic<std::uint64_t> output_host_time{0};
    std::atomic<std::uint64_t> callbacks{0}, eligible_pulses{0}, coalesced_pulses{0};
    std::atomic<std::uint64_t> ready_notifications{0}, coalesced_ready{0};
};

// The dispatched block outlives this call: capture an owning value, never a
// reference to the callback's temporary shared_ptr argument.
bool post_main_signal(std::shared_ptr<DisplayPulseState> state,unsigned signal) {
    if (!state->active.load(std::memory_order_acquire)) return false;
    if (state->pending_signals.fetch_or(signal,std::memory_order_acq_rel)) return false;
    dispatch_async(dispatch_get_main_queue(), ^{
        const auto signals=state->pending_signals.exchange(0,std::memory_order_acq_rel);
        if (!state->active.load(std::memory_order_acquire)) return;
        CoastalAppDelegate* target=state->target;
        const auto output=state->output_host_time.load(std::memory_order_acquire);
        // A frame-ready hint never creates a new refresh pulse. If both reasons
        // merged, the real display pulse makes the single first attempt.
        if (signals&display_signal) [target driveDisplayPulse:output];
        else if (signals&frame_ready_signal) [target frameReadyForDisplay:output];
    });
    return true;
}

void notify_waiting_display(const std::shared_ptr<DisplayPulseState>& state) {
    state->ready_notifications.fetch_add(1,std::memory_order_relaxed);
    if (state->waiting_for_frame.exchange(false,std::memory_order_acq_rel) &&
        !post_main_signal(state,frame_ready_signal))
        state->coalesced_ready.fetch_add(1,std::memory_order_relaxed);
}

}  // namespace

@implementation CoastalAppDelegate {
    host::Session* _session;
    std::unique_ptr<host::FrameLoop> _loop;
    host::FrameDelivery _delivery;
    NSWindow* _window;
    CoastalGameCanvas* _canvas;
    CoastalFrameView* _surface;
    NSMenuItem* _fileMenu;
    NSMenuItem* _fullscreenItem;
    NSSavePanel* _snapshotPanel;
    NSString* _snapshotBaseTitle;
    NSString* _snapshotResultTitle;
    NSTimer* _snapshotResultTimer;
    std::shared_ptr<std::atomic<std::size_t>> _snapshotFailures;
    std::size_t _shownSnapshotFailures;
    id _displayShortcutMonitor;
#ifdef COASTAL_FIXTURE_REPLAY
    CoastalFixtureInputProbe* _fixtureInputProbe;
#endif
    BOOL _stressWindow, _initiallyFull, _persistWindowMode, _changingWindowMode, _focusAllowed;
    NSTimer* _timer;
    CVDisplayLinkRef _displayLink;
    std::shared_ptr<DisplayPulseState> _displayState;
    CGDirectDisplayID _displayID;
    double _hostSecondsPerTick;
    std::uint64_t _hostClockOriginTicks;
    host::FrameClock::time_point _hostClockOrigin;
    std::uint64_t _retryOutputTime;
    std::uint64_t _currentDisplayOutput;
    std::uint64_t _mainPulses, _readinessRetries, _emptyAttempts;
    std::uint64_t _readyWakeups, _ignoredReadySignals, _fallbackRetries;
    BOOL _usesReadyNotifications;
    BOOL _usedDisplayLink, _timerFallback;
    BOOL _snapshotPresentationPaused;
    BOOL _stopped;
    BOOL _initialWindowNeedsKey;
    int _status;
}

- (instancetype)initWithSession:(host::Session*)session
                      launchedAt:(host::FrameClock::time_point)launchedAt
                    stressWindow:(BOOL)stressWindow
                     windowSize:(std::optional<host::WindowSize>)windowSize
                  initiallyFull:(BOOL)initiallyFull
               persistWindowMode:(BOOL)persistWindowMode {
    if (!(self = [super init])) return nil;
    _session = session;
    _stressWindow = stressWindow;
    _initiallyFull = initiallyFull;
    _persistWindowMode = persistWindowMode;
    mach_timebase_info_data_t timebase{};
    if (mach_timebase_info(&timebase) != KERN_SUCCESS || !timebase.denom) return nil;
    _hostSecondsPerTick = double(timebase.numer) / double(timebase.denom) / 1'000'000'000.0;
    _hostClockOriginTicks = mach_absolute_time();
    _hostClockOrigin = host::FrameClock::now();
    _loop = std::make_unique<host::FrameLoop>(session->frame_interval(), launchedAt);
    const auto viewport = session->viewport();
    NSScreen* screen = NSScreen.mainScreen;
    const CGFloat scale = screen.backingScaleFactor;
    if (scale <= 0) return nil;
    NSWindowStyleMask style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable;
    NSSize size = NSMakeSize(viewport.width / scale, viewport.height / scale);
    if (!stressWindow) {
        style |= NSWindowStyleMaskResizable;
        const auto screenBounds = NSInsetRect(screen.visibleFrame, 16, 16);
        const auto available = [NSWindow contentRectForFrameRect:screenBounds styleMask:style];
        const auto content = host::initial_window_content_size({size.width, size.height},
            {NSWidth(available), NSHeight(available)}, windowSize);
        if (content.width <= 0 || content.height <= 0) return nil;
        size = NSMakeSize(content.width, content.height);
    }
    const auto rect = NSMakeRect(0, 0, size.width, size.height);
    _surface = [[CoastalFrameView alloc] initWithFrame:rect session:session];
    if (!_surface) return nil;
    [_surface setGameInputSuspended:!stressWindow];
    _window = [[NSWindow alloc] initWithContentRect:rect
                  styleMask:style
                  backing:NSBackingStoreBuffered defer:NO];
    _window.releasedWhenClosed = NO;
    // The engine restores games through its save files; no AppKit window archive is used.
    _window.restorable = NO;
    _window.title = NSProcessInfo.processInfo.processName;
    NSView* content = _surface;
    if (!stressWindow) {
        _canvas = [[CoastalGameCanvas alloc] initWithFrame:rect viewport:viewport
                                                surface:_surface fillsWindow:session->fills_window()];
        content = _canvas;
    }
    _window.contentView = content;
    _window.acceptsMouseMovedEvents = YES;
    _window.delegate = self;
    if (stressWindow) {
        const NSRect available = NSScreen.mainScreen.visibleFrame;
        _window.level = NSFloatingWindowLevel;
        _window.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces |
                                     NSWindowCollectionBehaviorFullScreenAuxiliary;
        [_window setFrameTopLeftPoint:NSMakePoint(NSMaxX(available) - NSWidth(_window.frame) - 16,
                                                  NSMaxY(available) - 16)];
    } else {
        _window.collectionBehavior |= NSWindowCollectionBehaviorFullScreenPrimary;
        _window.contentMinSize = NSMakeSize(400, 300);
        [_window center];
        if (session->supports_snapshot_files())
            _fileMenu = install_file_menu(NSApp, self, @selector(saveCopy:), @selector(loadSavedProgress:));
        _fullscreenItem = install_view_menu(NSApp, self, @selector(toggleWindowMode:));
        __weak CoastalAppDelegate* target = self;
        _displayShortcutMonitor = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown
            handler:^NSEvent*(NSEvent* event) {
                CoastalAppDelegate* owner = target;
                const auto flags = event.modifierFlags &
                    (NSEventModifierFlagControl | NSEventModifierFlagOption |
                     NSEventModifierFlagCommand | NSEventModifierFlagShift);
                const bool alternateReturn = flags == NSEventModifierFlagOption &&
                    (event.keyCode == 36 || event.keyCode == 76);
                const bool commandF = flags == NSEventModifierFlagCommand &&
                    [event.charactersIgnoringModifiers.lowercaseString isEqualToString:@"f"];
                if (!owner || (!alternateReturn && !commandF) || ![owner ownsWindowEvent:event]) return event;
                if (!event.isARepeat) [owner toggleWindowMode:nil];
                return nil;
            }];
    }
    return self;
}

- (void)start {
    if (!_stressWindow) {
        __weak CoastalAppDelegate* target = self;
        auto failures = std::make_shared<std::atomic<std::size_t>>(0);
        _snapshotFailures = failures;
        _session->set_snapshot_result_handler([target, failures](host::SnapshotResult result) {
            const bool failed = result == host::SnapshotResult::SaveFailed ||
                                result == host::SnapshotResult::LoadFailed;
            if (failed) failures->fetch_add(1, std::memory_order_relaxed);
            __weak CoastalAppDelegate* owner = target;
            dispatch_async(dispatch_get_main_queue(), ^{
                CoastalAppDelegate* delegate = owner;
                if (!delegate || delegate->_stopped || !delegate->_window) return;
                if (failed) ++delegate->_shownSnapshotFailures;
                [delegate showSnapshotResult:result];
            });
        });
    }
#ifdef COASTAL_FIXTURE_REPLAY
    if (host::fixture_input::enabled()) {
        __weak CoastalFrameView* surface = _surface;
        _fixtureInputProbe = [[CoastalFixtureInputProbe alloc] initWithWindow:_window view:_surface
            presentedDrawable:^std::optional<host::PresentedDrawableObservation>(double hostTime) {
                CoastalFrameView* view = surface;
                if (!view) return std::nullopt;
                return [view fixtureDrawableSubmittedAfter:hostTime];
            }];
    }
#endif
    _initialWindowNeedsKey = YES;
    [self publishDisplayMetrics];
    [self makeInitialWindowKeyIfActive];
}

- (void)clearSnapshotResult {
    [_snapshotResultTimer invalidate];
    _snapshotResultTimer = nil;
    if ([_window.title isEqual:_snapshotResultTitle]) _window.title = _snapshotBaseTitle;
    _snapshotBaseTitle = nil;
    _snapshotResultTitle = nil;
}

- (void)showSnapshotResult:(host::SnapshotResult)result {
    if (_stopped || !_window) return;
    NSString* label;
    switch (result) {
        case host::SnapshotResult::Saved: label = @"Saved"; break;
        case host::SnapshotResult::SaveFailed: label = @"Save failed"; break;
        case host::SnapshotResult::Loaded: label = @"Loaded"; break;
        case host::SnapshotResult::LoadFailed: label = @"Load failed"; break;
        default: return;
    }
    if (![_window.title isEqual:_snapshotResultTitle]) _snapshotBaseTitle = _window.title;
    _snapshotResultTitle = [NSString stringWithFormat:@"%@ · %@", label, _snapshotBaseTitle];
    _window.title = _snapshotResultTitle;
    [_snapshotResultTimer invalidate];
    __weak CoastalAppDelegate* target = self;
    _snapshotResultTimer = [NSTimer timerWithTimeInterval:3.0 repeats:NO block:^(NSTimer* timer) {
        CoastalAppDelegate* owner = target;
        if (owner && timer == owner->_snapshotResultTimer) [owner clearSnapshotResult];
    }];
    [NSRunLoop.mainRunLoop addTimer:_snapshotResultTimer forMode:NSRunLoopCommonModes];
}

- (BOOL)snapshotPanelIsOpen {
    return _fileMenu && (_snapshotPanel || _window.attachedSheet);
}

- (BOOL)canShowSnapshotPanel {
    return _fileMenu && !_stopped && !_changingWindowMode && _focusAllowed &&
        _window.isKeyWindow && _window.visible && !_window.miniaturized &&
        !NSApp.modalWindow && ![self snapshotPanelIsOpen] &&
        host::interactive_ui_action(true) == host::InitialWindowAction::Show;
}

- (void)showSnapshotPanelFailure:(host::SnapshotOperation)operation reason:(const char*)reason {
    const bool save = operation == host::SnapshotOperation::Save;
    std::cerr << (save ? "CoastalHost save: " : "CoastalHost load: ") << reason << '\n';
    [self showSnapshotResult:(save ? host::SnapshotResult::SaveFailed : host::SnapshotResult::LoadFailed)];
}

- (void)restoreGameInputAfterSheet {
    if (_stopped || [self snapshotPanelIsOpen]) return;
    if (_window.isKeyWindow) [_window makeFirstResponder:_surface];
    [self syncPointerConfinement];
}

- (void)resumeAfterSnapshotPanel {
    [_surface resetFrameElapsed];
    _session->set_snapshot_picker_open(false);
    [self resumeSnapshotPresentation];
    [self restoreGameInputAfterSheet];
}

- (void)cancelSnapshotPanel {
    NSSavePanel* panel = _snapshotPanel;
    _snapshotPanel = nil;
    [panel cancel:nil];
}

- (void)completeSnapshotPanel:(NSSavePanel*)panel
                   operation:(host::SnapshotOperation)operation
                     response:(NSModalResponse)response {
    if (!panel || panel != _snapshotPanel || _stopped) return;
    _snapshotPanel = nil;
    if (response == NSModalResponseOK) {
        NSURL* url = panel.URL;
        const char* path = url.isFileURL ? url.fileSystemRepresentation : nullptr;
        if (path) {
            try {
                _session->request_snapshot(operation, std::filesystem::path(path));
            } catch (const std::exception& error) {
                [self showSnapshotPanelFailure:operation reason:error.what()];
            }
        } else {
            [self showSnapshotPanelFailure:operation reason:"The selected file has no local path."];
        }
    }
    [self resumeAfterSnapshotPanel];
}

- (void)openSnapshotPanel:(host::SnapshotOperation)operation {
    if (![self canShowSnapshotPanel]) return;
    @try {
        NSSavePanel* panel = make_snapshot_panel(operation);
        if (!panel) {
            [self showSnapshotPanelFailure:operation reason:"Could not open the file picker."];
            return;
        }
        _snapshotPanel = panel;
        [self suspendPointerInput];
        _session->set_snapshot_picker_open(true);
        [self pauseSnapshotPresentation];
        __weak CoastalAppDelegate* target = self;
        __weak NSSavePanel* activePanel = panel;
        [panel beginSheetModalForWindow:_window completionHandler:^(NSModalResponse response) {
            [target completeSnapshotPanel:activePanel operation:operation response:response];
        }];
    } @catch (NSException* exception) {
        (void)exception;
        [self cancelSnapshotPanel];
        [self resumeAfterSnapshotPanel];
        [self showSnapshotPanelFailure:operation reason:"The file picker failed."];
    }
}

- (IBAction)saveCopy:(id)sender {
    (void)sender;
    [self openSnapshotPanel:host::SnapshotOperation::Save];
}

- (IBAction)loadSavedProgress:(id)sender {
    (void)sender;
    [self openSnapshotPanel:host::SnapshotOperation::Load];
}

- (void)makeInitialWindowKeyIfActive {
    const auto action = host::interactive_ui_action(_initialWindowNeedsKey && !_stopped);
    if (action == host::InitialWindowAction::Wait) return;

    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:_cmd object:nil];
    if (action == host::InitialWindowAction::Retry) {
        // AppKit can notify us before the workspace changes its frontmost app.
        [self performSelector:_cmd withObject:nil afterDelay:0.05];
        return;
    }
    _initialWindowNeedsKey = NO;
    _focusAllowed = YES;
    [_window makeKeyAndOrderFront:nil];
    [_window makeFirstResponder:_surface];
    if (_initiallyFull) {
        _initiallyFull = NO;
        [self toggleWindowMode:nil];
    } else {
        [self syncPointerConfinement];
    }
    if (![self startDisplayLink]) {
        _timerFallback = YES;
        [self scheduleFrame];
    }
}

- (void)applicationDidBecomeActive:(NSNotification*)notification {
    (void)notification;
    _focusAllowed = YES;
    [self makeInitialWindowKeyIfActive];
    [self syncPointerConfinement];
}

- (void)applicationWillResignActive:(NSNotification*)notification {
    (void)notification;
    _focusAllowed = NO;
    [self suspendPointerInput];
}

- (BOOL)windowIsFullscreen {
    return (_window.styleMask & NSWindowStyleMaskFullScreen) != 0;
}

- (BOOL)ownsWindowEvent:(NSEvent*)event {
    return (event.window == _window || (!event.window && _window.isKeyWindow)) &&
        !NSApp.modalWindow && ![self snapshotPanelIsOpen];
}

- (BOOL)canToggleWindowMode {
    return !_stressWindow && !_stopped && !_changingWindowMode && _window.isKeyWindow &&
        NSApp.isActive && !NSApp.modalWindow && ![self snapshotPanelIsOpen];
}

- (BOOL)validateMenuItem:(NSMenuItem*)item {
    if (item == _fullscreenItem) return [self canToggleWindowMode];
    if (item.action == @selector(saveCopy:) || item.action == @selector(loadSavedProgress:))
        return [self canShowSnapshotPanel];
    return YES;
}

- (void)toggleWindowMode:(id)sender {
    (void)sender;
    if (![self canToggleWindowMode]) return;
    [_window toggleFullScreen:nil];
}

- (void)suspendPointerInput {
    if (!_stressWindow) [_surface setGameInputSuspended:YES];
    [_surface setPointerConfinementEnabled:NO];
    _session->input_focus_lost();
}

- (void)syncPointerConfinement {
    [_canvas layoutSubtreeIfNeeded];
    const bool acceptsInput = !_stressWindow && !_stopped && !_changingWindowMode && _focusAllowed &&
        NSApp.isActive && !NSApp.modalWindow && ![self snapshotPanelIsOpen] && _window.isKeyWindow && _window.visible &&
        !_window.miniaturized && (_window.occlusionState & NSWindowOcclusionStateVisible);
    if (!acceptsInput) {
        if ([_surface pointerConfinementActive] || (!_stressWindow && ![_surface gameInputSuspended]))
            [self suspendPointerInput];
        return;
    }
    if ([_surface gameInputSuspended]) {
        [_surface setGameInputSuspended:NO];
        [_surface refreshPointerPosition];
    }
    if (_initiallyFull) {
        [_surface setPointerConfinementEnabled:NO];
        return;
    }
    if (![_surface pointerConfinementActive] && host::interactive_ui_action(true) == host::InitialWindowAction::Show) {
        [_surface setPointerConfinementEnabled:YES];
    }
    [_surface updateConstrainedPointer];
}

- (void)beginWindowModeTransition {
    _changingWindowMode = YES;
    [self suspendPointerInput];
}

- (void)publishDisplayMetrics {
    if (!_session || !_window || !_canvas) return;
    _canvas.needsLayout = YES;
    [_canvas layoutSubtreeIfNeeded];
    const auto real = [_canvas convertRectToBacking:_canvas.bounds];
    const auto backing = host::backing_rect({NSMinX(real), NSMinY(real), NSWidth(real), NSHeight(real)});
    const auto bw = static_cast<std::uint32_t>(backing.width);
    const auto bh = static_cast<std::uint32_t>(backing.height);
    const double scale = _window.backingScaleFactor > 0 ? _window.backingScaleFactor : 1.0;
    if (bw > 0 && bh > 0) _session->set_display_metrics(bw, bh, scale);
}

- (void)syncViewport:(host::Viewport)viewport {
    if (!viewport.width || !viewport.height || viewport == [_surface viewport]) return;
    if (![_surface resizeViewport:viewport]) throw std::runtime_error("Could not resize the session frame.");
    [_canvas setViewport:viewport];
    [_canvas layoutSubtreeIfNeeded];
    if (_window.isKeyWindow && ![self snapshotPanelIsOpen]) [_window makeFirstResponder:_surface];
    [_surface updateConstrainedPointer];
    [_surface refreshPointerPosition];
}

- (void)finishWindowModeTransition:(BOOL)completed {
    _changingWindowMode = NO;
    const BOOL full = [self windowIsFullscreen];
    if (completed && !_stopped && _persistWindowMode)
        [NSUserDefaults.standardUserDefaults setBool:full forKey:fullscreen_preference];
    _fullscreenItem.title = full ? @"Exit Full Screen" : @"Enter Full Screen";
    [self publishDisplayMetrics];
    [_surface resetFrameElapsed];
    [_window makeFirstResponder:_surface];
    [self syncPointerConfinement];
    [_surface refreshPointerPosition];
}

- (void)windowWillEnterFullScreen:(NSNotification*)note { (void)note; [self beginWindowModeTransition]; }
- (void)windowWillExitFullScreen:(NSNotification*)note { (void)note; [self beginWindowModeTransition]; }
- (void)windowDidEnterFullScreen:(NSNotification*)note { (void)note; [self finishWindowModeTransition:YES]; }
- (void)windowDidExitFullScreen:(NSNotification*)note { (void)note; [self finishWindowModeTransition:YES]; }
- (void)windowDidFailToEnterFullScreen:(NSWindow*)window { (void)window; [self finishWindowModeTransition:NO]; }
- (void)windowDidFailToExitFullScreen:(NSWindow*)window { (void)window; [self finishWindowModeTransition:NO]; }

- (BOOL)startDisplayLink {
    NSNumber* number = _window.screen.deviceDescription[@"NSScreenNumber"];
    _displayID = number ? number.unsignedIntValue : CGMainDisplayID();
    if (CVDisplayLinkCreateWithActiveCGDisplays(&_displayLink) != kCVReturnSuccess) return NO;
    if (CVDisplayLinkSetCurrentCGDisplay(_displayLink, _displayID) != kCVReturnSuccess) {
        [self stopDisplayLink];
        return NO;
    }
    _displayState = std::make_shared<DisplayPulseState>(self, _session->frame_interval());
    const auto state = _displayState;
    const auto result = CVDisplayLinkSetOutputHandler(_displayLink,
        ^CVReturn(CVDisplayLinkRef link, const CVTimeStamp* now, const CVTimeStamp* output,
                  CVOptionFlags flagsIn, CVOptionFlags* flagsOut) {
            (void)link; (void)now; (void)flagsIn; (void)flagsOut;
            if (!state->active.load(std::memory_order_acquire)) return kCVReturnSuccess;
            state->callbacks.fetch_add(1, std::memory_order_relaxed);
            auto refresh = state->fallback_period;
            if ((output->flags & kCVTimeStampVideoRefreshPeriodValid) &&
                output->videoRefreshPeriod > 0 && output->videoTimeScale > 0) {
                const auto seconds = double(output->videoRefreshPeriod) / output->videoTimeScale;
                if (std::isfinite(seconds) && seconds > 0 && seconds <= 1) {
                    refresh = std::chrono::duration_cast<host::FrameClock::duration>(
                        std::chrono::duration<double>(seconds));
                }
            }
            if (!state->cadence.accepts_refresh(refresh)) return kCVReturnSuccess;
            state->eligible_pulses.fetch_add(1, std::memory_order_relaxed);
            // CV hostTime and mach_absolute_time use the same clock. Without
            // a valid future timestamp the attempt simply has no retry budget.
            const auto outputTime = (output->flags & kCVTimeStampHostTimeValid) && output->hostTime
                ? output->hostTime : mach_absolute_time();
            state->output_host_time.store(outputTime, std::memory_order_release);
            if (!post_main_signal(state,display_signal)) {
                state->coalesced_pulses.fetch_add(1, std::memory_order_relaxed);
                return kCVReturnSuccess;
            }
            return kCVReturnSuccess;
        });
    _usesReadyNotifications=_session->supports_frame_ready_notifications();
    if (_usesReadyNotifications) {
        _session->set_frame_ready_handler([weak=std::weak_ptr<DisplayPulseState>(state)] {
            if (const auto state=weak.lock();state&&state->active.load(std::memory_order_acquire))
                notify_waiting_display(state);
        });
    }
    if (result != kCVReturnSuccess || CVDisplayLinkStart(_displayLink) != kCVReturnSuccess) {
        [self stopDisplayLink];
        return NO;
    }
    _usedDisplayLink = YES;
    return YES;
}

- (void)stopDisplayLink {
    if (_displayState) _displayState->active.store(false, std::memory_order_release);
    if (_session) _session->set_frame_ready_handler({});
    if (_displayLink) {
        CVDisplayLinkStop(_displayLink);
        CVDisplayLinkRelease(_displayLink);
        _displayLink = nullptr;
    }
}

- (void)dealloc {
    [_snapshotResultTimer invalidate];
    [self stopDisplayLink];
}

- (void)pauseSnapshotPresentation {
    _snapshotPresentationPaused = YES;
    [_timer invalidate];
    _timer = nil;
    if (!_displayLink) return;

    // Keep the last image and queued commits. The full simulation queue can
    // sleep until presentation drains it again.
    _displayState->active.store(false, std::memory_order_release);
    _displayState->waiting_for_frame.store(false, std::memory_order_release);
    CVDisplayLinkStop(_displayLink);
    // A queued main-thread signal may run after a very quick dismissal.
    // It may use a new pulse, but it must not reuse a pre-sheet timestamp.
    _displayState->output_host_time.store(0, std::memory_order_release);
}

- (void)resumeSnapshotPresentation {
    if (!_snapshotPresentationPaused || _stopped) return;
    _snapshotPresentationPaused = NO;
    // A presentation frees space for the worker to process the ordered file
    // operation and resume the simulation, even if its queue was full.
    if (_displayLink) {
        _displayState->active.store(true, std::memory_order_release);
        if (CVDisplayLinkStart(_displayLink) == kCVReturnSuccess) return;
        [self stopDisplayLink];
        _timerFallback = YES;
    }
    [self scheduleFrame];
}

- (void)driveDisplayPulse:(std::uint64_t)outputHostTime {
    if (_stopped || !_displayLink) return;
    ++_mainPulses;
    if (outputHostTime<=_currentDisplayOutput) return;
    _currentDisplayOutput=outputHostTime;
    if (_window.visible && !_window.miniaturized) {
        const auto offset = outputHostTime >= _hostClockOriginTicks
            ? double(outputHostTime - _hostClockOriginTicks) : -double(_hostClockOriginTicks - outputHostTime);
        _session->observe_display_pulse(_hostClockOrigin + std::chrono::duration_cast<host::FrameClock::duration>(
            std::chrono::duration<double>(offset * _hostSecondsPerTick)));
    }
    [_timer invalidate];
    _timer = nil;
    [self renderFrameForDisplay:outputHostTime];
}

- (void)frameReadyForDisplay:(std::uint64_t)outputHostTime {
    if (_stopped || !_displayLink) return;
    ++_readyWakeups;
    const auto now=mach_absolute_time();
    const auto remaining=outputHostTime>now?(outputHostTime-now)*_hostSecondsPerTick:0;
    if(outputHostTime!=_currentDisplayOutput||remaining<=0.001||!_loop->can_retry_display(outputHostTime)) {
        ++_ignoredReadySignals;
        return;
    }
    ++_readinessRetries;
    [self renderFrameForDisplay:outputHostTime];
}

- (void)scheduleFrame {
    if (_stopped || _snapshotPresentationPaused) return;
    const auto wait = std::chrono::duration<double>(_loop->next_due() - host::FrameClock::now()).count();
    _timer = [NSTimer timerWithTimeInterval:std::max(0.000001, wait) target:self
                                   selector:@selector(driveFrame:) userInfo:nil repeats:NO];
    [NSRunLoop.mainRunLoop addTimer:_timer forMode:NSRunLoopCommonModes];
}

- (void)driveFrame:(NSTimer*)timer {
    if (timer != _timer || _stopped) return;
    _timer = nil;
    if (_displayLink) {
        const auto now=mach_absolute_time();
        if(_retryOutputTime!=_currentDisplayOutput||_retryOutputTime<=now||
           (_retryOutputTime-now)*_hostSecondsPerTick<=0.001||!_loop->can_retry_display(_retryOutputTime))return;
        ++_readinessRetries;++_fallbackRetries;
    }
    [self renderFrameForDisplay:_displayLink ? _retryOutputTime : 0];
}

- (void)renderFrameForDisplay:(std::uint64_t)outputHostTime {
    if (_stopped || _snapshotPresentationPaused) return;
    @autoreleasepool {
        try {
            [self syncPointerConfinement];
            const auto step = [self]() -> std::optional<host::FrameCommit> {
                if (!_window.visible || _window.miniaturized) return std::nullopt;
                return _delivery.step(*_loop,
                    [self] {
                        [self syncViewport:_session->next_frame_viewport()];
                        // Arm before polling. A publish just before the poll is
                        // observed by the poll or by its one-shot wakeup.
                        if (_usesReadyNotifications) _displayState->waiting_for_frame.store(true,std::memory_order_release);
                        auto frame=[_surface advanceFrame];
                        if (frame && _usesReadyNotifications) _displayState->waiting_for_frame.store(false,std::memory_order_release);
                        return frame;
                    },
                    [self](const host::Frame& frame) {
                        [self syncViewport:frame.viewport];
                        return [_surface presentFrame:frame];
                    });
            };
            const auto result = outputHostTime ? _loop->display_tick(outputHostTime, step) : _loop->tick(step);
            if (_stopped) return;
            if (result == host::FrameTick::InvalidFrame) {
                throw std::runtime_error("The session reported a nonconsecutive frame.");
            }
            if (result == host::FrameTick::WaitingForFrame) ++_emptyAttempts;
            if (!_displayLink) {
                [self scheduleFrame];
            } else if (!_usesReadyNotifications && result == host::FrameTick::WaitingForFrame &&
                       _loop->can_retry_display(outputHostTime) &&
                       _window.visible && !_window.miniaturized) {
                const auto now = mach_absolute_time();
                const auto remaining = outputHostTime > now ? (outputHostTime - now) * _hostSecondsPerTick : 0;
                // A synchronous Session without notifications gets one bounded
                // retry. FrameLoop consumes the budget even if it is still empty.
                if (remaining > 0.0015) {
                    _retryOutputTime = outputHostTime;
                    _timer = [NSTimer timerWithTimeInterval:std::min(0.001, remaining - 0.001)
                                                    target:self selector:@selector(driveFrame:)
                                                  userInfo:nil repeats:NO];
                    [NSRunLoop.mainRunLoop addTimer:_timer forMode:NSRunLoopCommonModes];
                }
            }
        } catch (const std::exception& error) {
            std::cerr << "Coastal Mac Host: " << error.what() << '\n';
            [self stopWithStatus:1];
        } catch (...) {
            std::cerr << "Coastal Mac Host: session frame failed.\n";
            [self stopWithStatus:1];
        }
    }
}

- (void)stopWithStatus:(int)status {
    if (_stopped) return;
    _stopped = YES;
    _status = status;
    [self cancelSnapshotPanel];
    [self clearSnapshotResult];
    [self suspendPointerInput];
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(makeInitialWindowKeyIfActive) object:nil];
    [_timer invalidate];
    _timer = nil;
    [self stopDisplayLink];
    _loop->stop();
    if (_status == 0) {
        try {
            _session->finish_pending_inputs();
            // A failure whose notification missed the window is still a
            // failed exit; the runtime logs the underlying storage error.
            if (_snapshotFailures && _snapshotFailures->load(std::memory_order_relaxed) != _shownSnapshotFailures)
                _status = 1;
        } catch (const std::exception& error) {
            std::cerr << "Coastal Mac Host: " << error.what() << '\n';
            _status = 1;
        } catch (...) {
            std::cerr << "Coastal Mac Host: session shutdown failed.\n";
            _status = 1;
        }
    }
    stop_application(NSApp);
}

- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication*)sender {
    [self stopWithStatus:0];
    return NSTerminateCancel;
}

- (void)windowDidBecomeKey:(NSNotification*)notification {
    (void)notification;
    if (![self snapshotPanelIsOpen]) [_window makeFirstResponder:_surface];
    [self syncPointerConfinement];
}

- (void)windowDidEndSheet:(NSNotification*)notification {
    (void)notification;
    [self restoreGameInputAfterSheet];
}

- (void)windowDidResignKey:(NSNotification*)notification {
    (void)notification;
    [self suspendPointerInput];
}
- (void)windowDidResize:(NSNotification*)notification {
    (void)notification;
    [self publishDisplayMetrics];
    [self syncPointerConfinement];
    [_surface refreshPointerPosition];
}
- (void)windowWillMiniaturize:(NSNotification*)notification { (void)notification; [self suspendPointerInput]; }
- (void)windowDidDeminiaturize:(NSNotification*)notification { (void)notification; [_surface resetFrameElapsed]; }
- (void)applicationWillHide:(NSNotification*)notification { (void)notification; [self suspendPointerInput]; }
- (void)applicationDidUnhide:(NSNotification*)notification { (void)notification; [_surface resetFrameElapsed]; }

- (void)windowWillClose:(NSNotification*)notification { [self stopWithStatus:0]; }

- (void)windowDidChangeOcclusionState:(NSNotification*)notification {
    (void)notification;
    [self syncPointerConfinement];
}

- (void)windowDidChangeBackingProperties:(NSNotification*)notification {
    (void)notification;
    [self publishDisplayMetrics];
}

- (void)windowDidChangeScreen:(NSNotification*)notification {
    (void)notification;
    [self publishDisplayMetrics];
    if (!_displayLink || _stopped) return;
    NSNumber* number = _window.screen.deviceDescription[@"NSScreenNumber"];
    const auto display = number ? number.unsignedIntValue : CGMainDisplayID();
    if (display == _displayID) return;
    if (CVDisplayLinkSetCurrentCGDisplay(_displayLink, display) == kCVReturnSuccess) {
        _displayID = display;
    } else {
        [self stopDisplayLink];
        _timerFallback = YES;
        [_timer invalidate];
        [self scheduleFrame];
    }
}

- (void)writeSchedulingMetrics {
    std::cout << "MAC_HOST_SCHEDULER {\"source\":\""
              << (_timerFallback ? "timer-fallback" : (_usedDisplayLink ? "cv-display-link" : "timer"))
              << "\",\"displayId\":" << _displayID
              << ",\"requestedIntervalNs\":" << std::chrono::duration_cast<std::chrono::nanoseconds>(_session->frame_interval()).count()
              << ",\"displayCallbacks\":" << (_displayState ? _displayState->callbacks.load() : 0)
              << ",\"eligiblePulses\":" << (_displayState ? _displayState->eligible_pulses.load() : 0)
              << ",\"coalescedPulses\":" << (_displayState ? _displayState->coalesced_pulses.load() : 0)
              << ",\"mainPulses\":" << _mainPulses
              << ",\"frameReadyNotifications\":" << (_usesReadyNotifications?"true":"false")
              << ",\"readyNotifications\":" << (_displayState ? _displayState->ready_notifications.load() : 0)
              << ",\"coalescedReady\":" << (_displayState ? _displayState->coalesced_ready.load() : 0)
              << ",\"readyWakeups\":" << _readyWakeups
              << ",\"ignoredReadySignals\":" << _ignoredReadySignals
              << ",\"fallbackRetries\":" << _fallbackRetries
              << ",\"readinessRetries\":" << _readinessRetries
              << ",\"emptyAttempts\":" << _emptyAttempts << "}\n";
}

- (void)detach {
    _stopped = YES;
    [self cancelSnapshotPanel];
    [self clearSnapshotResult];
#ifdef COASTAL_FIXTURE_REPLAY
    [_fixtureInputProbe stop];
#endif
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(makeInitialWindowKeyIfActive) object:nil];
    [_timer invalidate];
    _timer = nil;
    [self stopDisplayLink];
    _loop->stop();
    [self suspendPointerInput];
    if (_displayShortcutMonitor) [NSEvent removeMonitor:_displayShortcutMonitor];
    if (_fileMenu) [NSApp.mainMenu removeItem:_fileMenu];
    _window.delegate = nil;
    _delivery.clear();
    [_window close];
    _window.contentView = nil;
    _canvas = nil;
    _surface = nil;
    _window = nil;
    _session = nullptr;
}

- (int)status { return _status; }
- (host::FrameMetrics)metrics { return _loop->metrics(); }
- (std::optional<host::MetalMetrics>)finishPresentation { return [_surface finishPresentation]; }
@end

int main(int argc, char** argv) {
    const auto launchedAt = host::FrameClock::now();
    @autoreleasepool {
        try {
#ifdef COASTAL_FIXTURE_REPLAY
            const bool fixtureProbe = host::fixture_input::enabled();
            if (fixtureProbe) host::fixture_input::record_stage("main-entry");
#endif
            std::vector<std::string_view> arguments(argv + 1, argv + argc);
            std::string error;
#ifdef COASTAL_FIXTURE_REPLAY
            auto options = host::parse_launch_options(arguments, error, host::FixtureReplay::Enabled);
#else
            auto options = host::parse_launch_options(arguments, error);
#endif
            if (!options) return startup_error(error);
            if (options->help) {
                std::cout << "Usage: CoastalMacHost [--data-dir DIRECTORY] [--save-dir DIRECTORY] [--skirmish-map FILE.map] [--strict-audit] [--threads=1|4|8] [--stress [--cycle-views]] [--adaptive-ai]\n"
                             "Saves: --save-dir selects an existing writable directory for F5/F9 (default: the data directory).\n"
                             "Display: --fullscreen or --windowed, optionally --window-size WIDTHxHEIGHT (points), --viewport WIDTHxHEIGHT (live raster ceiling in pixels).\n"
                             "Input: --mouse-mode modern|classic.\n";
#ifdef COASTAL_FIXTURE_REPLAY
                std::cout << "Windowless fixture replay: --script-file FILE|- --script-output NEW_DIRECTORY "
                             "with an explicit --data-dir.\n";
#endif
                return 0;
            }

            if (!options->save_directory.empty()) {
                auto directory = host::validate_save_directory(options->save_directory, error);
                if (!directory) return startup_error(error);
                options->save_directory = std::move(*directory);
            }

#ifdef COASTAL_FIXTURE_REPLAY
            if (fixtureProbe &&
                (options->data_directory.empty() || options->fullscreen != false ||
                 options->stress || !options->script_file.empty())) {
                return startup_error("The fixture input probe requires --data-dir and --windowed.");
            }
            if (!options->script_file.empty()) {
                auto directory = host::validate_data_directory(options->data_directory, error);
                if (!directory) return startup_error(error);
                options->data_directory = std::move(*directory);
                auto session = open_session(*options, error);
                if (!session) return startup_error(error);
                if (NSApp) return startup_error("AppKit was initialized before windowless fixture replay.");
                return host::replay_script(*options, *session);
            }
#endif

            const bool persistWindowMode = argc == 1;
            if (persistWindowMode)
                [NSUserDefaults.standardUserDefaults registerDefaults:@{fullscreen_preference: @YES}];
            const bool initiallyFull = options->fullscreen.value_or(
                persistWindowMode && [NSUserDefaults.standardUserDefaults boolForKey:fullscreen_preference]);

            std::unique_ptr<host::Session> session;
            if (!options->data_directory.empty() || options->stress) {
#ifdef COASTAL_FIXTURE_REPLAY
                if (fixtureProbe) host::fixture_input::record_stage("opening-generated-session");
#endif
                session = open_launch_session(*options, error);
                if (!session) return startup_error(error);
            }

#ifdef COASTAL_FIXTURE_REPLAY
            if (fixtureProbe) host::fixture_input::record_stage("creating-appkit");
#endif
            NSApplication* application = [NSApplication sharedApplication];
#ifdef COASTAL_FIXTURE_REPLAY
            if (fixtureProbe) host::fixture_input::record_stage("appkit-created");
#endif
            [application setActivationPolicy:NSApplicationActivationPolicyRegular];
            install_app_menu(application);
            CoastalAppDelegate* delegate = nil;
            id<NSObject> stressActivity = nil;
            int status = 0;
            bool triedSavedDirectory = false;
            bool retrySelection = false;
            const auto attemptStartup = [&]() {
#ifdef COASTAL_FIXTURE_REPLAY
                if (fixtureProbe) host::fixture_input::record_stage("startup-active");
#endif
                try {
                    if (!session && !triedSavedDirectory) {
                        triedSavedDirectory = true;
                        auto configured = *options;
                        session = open_launch_session(configured, error);
                        retrySelection = !session && !configured.data_directory.empty();
                        if (retrySelection) startup_error(error);
                    }
                    if (!session) {
                        const auto foreground = [] {
                            return host::interactive_ui_action(true) == host::InitialWindowAction::Show;
                        };
                        if (!foreground()) return false;
                        const auto selection = host::select_data_directory(
                            [&](auto& pickerError) { return host::choose_data_directory(retrySelection, pickerError); },
                            [&](const auto& directory, auto& validationError) {
                                auto configured = *options;
                                configured.data_directory = directory;
                                session = open_launch_session(configured, validationError);
                                return bool(session);
                            }, error);
                        if (selection == host::DirectorySelection::Rejected) {
                            startup_error(error);
                            retrySelection = true;
                            return false;
                        }
                        if (selection != host::DirectorySelection::Accepted) {
                            if (selection == host::DirectorySelection::Unavailable) {
                                if (!foreground()) return false;
                                status = startup_error(error);
                            }
                            stop_application(application);
                            return true;
                        }
                    }
                    delegate = [[CoastalAppDelegate alloc] initWithSession:session.get()
                                                               launchedAt:launchedAt
                                                             stressWindow:options->stress
                                                              windowSize:options->window_size
                                                           initiallyFull:initiallyFull
                                                        persistWindowMode:persistWindowMode];
                    if (delegate) {
                        application.delegate = delegate;
                        if (options->stress) {
                            stressActivity = [NSProcessInfo.processInfo
                                beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep
                                reason:@"CoastalHost display benchmark"];
                        }
#ifdef COASTAL_FIXTURE_REPLAY
                        if (fixtureProbe) host::fixture_input::record_stage("window-delegate-installed");
#endif
                        [delegate start];
                        return true;
                    }
                    status = startup_error("Could not create a Mac window.");
                } catch (const std::exception& failure) {
                    status = startup_error(failure.what());
                }
                stop_application(application);
                return true;
            };
            __attribute__((objc_precise_lifetime)) CoastalStartupDelegate* startup =
                [[CoastalStartupDelegate alloc] initWithAttempt:attemptStartup];
            application.delegate = startup;
            [startup scheduleAttempt:0];
#ifdef COASTAL_FIXTURE_REPLAY
            NSTimer* fixtureTimer = nil;
            __block bool fixtureDeadline = false;
            if (fixtureProbe) {
                constexpr double deadlineSeconds = 12.0;
                const auto elapsed = std::chrono::duration<double>(host::FrameClock::now() - launchedAt).count();
                fixtureTimer = [NSTimer timerWithTimeInterval:std::max(0.001, deadlineSeconds - elapsed)
                    repeats:NO block:^(NSTimer*) {
                        fixtureDeadline = true;
                        host::fixture_input::record_stage("self-deadline");
                        [application terminate:nil];
                    }];
                [NSRunLoop.mainRunLoop addTimer:fixtureTimer forMode:NSRunLoopCommonModes];
                host::fixture_input::record_stage("before-event-loop");
            }
#endif
            std::optional<host::MetalMetrics> metal;
            @try {
                [application run];
#ifdef COASTAL_FIXTURE_REPLAY
                if (fixtureProbe) host::fixture_input::record_stage("event-loop-returned");
#endif
                if (delegate) {
                    metal = [delegate finishPresentation];
                    [delegate writeSchedulingMetrics];
                }
            } @finally {
#ifdef COASTAL_FIXTURE_REPLAY
                [fixtureTimer invalidate];
#endif
                if (stressActivity) [NSProcessInfo.processInfo endActivity:stressActivity];
                application.delegate = nil;
                [delegate detach];
            }
#ifdef COASTAL_FIXTURE_REPLAY
            if (fixtureDeadline) return 2;
#endif
            if (!delegate) return status;
            const auto viewport = session->viewport();
            const auto metrics = [delegate metrics];
            session.reset();
            write_metrics(metrics, viewport, metal);
            return [delegate status];
        } catch (const std::exception& error) {
            return startup_error(error.what());
        }
    }
}
