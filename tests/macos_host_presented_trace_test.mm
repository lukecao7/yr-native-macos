// SPDX-License-Identifier: GPL-3.0-only
#import <Foundation/Foundation.h>
#include "macos_host/presented_trace.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace host = coastal::macos_host;
namespace {

void require(bool passed, const char* description) {
    if (!passed) throw std::runtime_error(description);
}

class History {
public:
    void add(double seconds) {
        if (!clock_.record(seconds)) return;
        const auto slot = (clock_.valid_count() - 1) % host::presentation_history_capacity;
        if (slot == slots_.size()) slots_.push_back({seconds, false});
        else slots_[slot] = {seconds, false};
    }

    bool save(const char* path) const {
        auto sorted = slots_;
        std::sort(sorted.begin(), sorted.end(),
                  [](const auto& a, const auto& b){return a.time < b.time;});
        return host::write_presented_trace(path, slots_, clock_.summarize_sorted(sorted));
    }
private:
    host::DisplayClock clock_;
    std::vector<host::PresentedFrame> slots_;
};

NSDictionary* read_trace(NSString* path) {
    NSData* data = [NSData dataWithContentsOfFile:path];
    require(data != nil, "Missing trace");
    id object = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
    require([object isKindOfClass:NSDictionary.class], "Trace is not JSON");
    return object;
}

void optional_exit_only(NSString* path) {
    History empty;
    std::string request = path.fileSystemRepresentation;
    require(host::take_exit_trace_path(false, request).empty(), "A live query consumed the exit path");
    require(![NSFileManager.defaultManager fileExistsAtPath:path], "File appeared before exit");
    const auto destination = host::take_exit_trace_path(true, request);
    require(destination == path.fileSystemRepresentation && empty.save(destination.c_str()), "No final trace");
    require(host::take_exit_trace_path(true, request).empty(), "Final path was issued twice");
    std::string opt_out;
    require(host::take_exit_trace_path(true, opt_out).empty(), "Opted-out run produced a trace path");
    NSDictionary* json = read_trace(path);
    require([json[@"positiveCallbacks"] isEqual:@0] && [json[@"callbackOrderSeconds"] isEqual:@[]] &&
            [json[@"truncated"] isEqual:@NO], "Incorrect empty snapshot");
}

void complete_trace(NSString* path) {
    History history;
    for (double value : {0., -1., std::numeric_limits<double>::infinity(),
                         std::numeric_limits<double>::quiet_NaN(), 10., 10., 12., 11., 13.}) {
        history.add(value);
    }
    require(!history.save(nullptr) && !history.save("relative.json"), "Expected an absolute path");
    require(history.save(path.fileSystemRepresentation), "Could not create trace");
    NSDictionary* json = read_trace(path);
    require([json[@"schema"] isEqual:@"coastal-presented-times.v1"] &&
            [json[@"clock"] isEqual:@"CAMetalDrawable.presentedTime"] &&
            [json[@"unit"] isEqual:@"host seconds"], "Wrong trace clock or schema");
    require([json[@"callbackOrderSeconds"] isEqual:@[@10, @10, @12, @11, @13]],
            "Sorted, deduplicated, or invalid callbacks entered the trace");
    require([json[@"positiveCallbacks"] isEqual:@5] && [json[@"invalidCallbacks"] isEqual:@4] &&
            [json[@"outOfOrderCallbacks"] isEqual:@1] && [json[@"adjacentDuplicates"] isEqual:@1] &&
            [json[@"retainedCallbacks"] isEqual:@5] && [json[@"firstRetainedCallbackIndex"] isEqual:@0] &&
            [json[@"truncated"] isEqual:@NO], "Incorrect complete-run counters");
    const auto before = [NSData dataWithContentsOfFile:path];
    require(!history.save(path.fileSystemRepresentation) &&
            [before isEqual:[NSData dataWithContentsOfFile:path]], "An existing trace was overwritten");
}

void drawable_trace(NSString* path) {
    host::DisplayClock display_clock;
    require(display_clock.record(15.), "A synthetic presentation was rejected");
    const std::array<host::PresentedFrame, 1> times{{{15., false}}};
    const std::array<host::DrawableTraceRow, 2> drawables{{
        {3, 22, 10., 10.5, 11., 11.5, 12., 13., 12.125, 12.75, 0., 14., true},
        {3, 23, 14.125, 14.25, 14.375, 14.5, 14.625, 0., 0., 0., 15., 15.25, false},
    }};
    const auto metrics = display_clock.summarize_sorted(times);
    require(!host::write_presented_trace(path.fileSystemRepresentation, times, metrics, drawables, 3),
            "Accepted an inconsistent drawable count");
    require(host::write_presented_trace(path.fileSystemRepresentation, times, metrics, drawables, 2),
            "Could not create drawable trace");
    NSDictionary* json = read_trace(path);
    NSDictionary* trace = json[@"drawables"];
    require([json[@"callbackOrderSeconds"] isEqual:@[@15]], "Drawable rows changed v1 presentation order");
    require([trace[@"requestMode"] isEqual:@"immediate"] && [trace[@"submittedDrawables"] isEqual:@2] &&
            [trace[@"firstRetainedSubmissionIndex"] isEqual:@0], "Wrong drawable trace header");
    require([trace[@"rows"] isEqual:@[
        @[@3, @22, @10, @10.5, @11, @11.5, @12, @13, @12.125, @12.75, @YES, @0, @14],
        @[@3, @23, @14.125, @14.25, @14.375, @14.5, @14.625, @0, @0, @0, @NO, @15, @15.25],
    ]], "Lost a retried drawable or mixed the GPU, request and display timestamps");
}

void bounded_trace(NSString* path) {
    constexpr std::size_t capacity = 32'769;
    constexpr auto valid = capacity*2 + 5;
    History history;
    // One duplicate and one reversed time occur in the retained part of a two-wrap run.
    const auto time_at = [](std::size_t index) {
        if (index == valid-4) --index;
        if (index == valid-2) index -= 2;
        return 100. + static_cast<double>(index) / 512.;
    };
    for (std::size_t i = 0; i < valid; ++i) history.add(time_at(i));
    history.add(-1.);
    require(history.save(path.fileSystemRepresentation), "Could not write wrapped trace");
    NSDictionary* json = read_trace(path);
    require([json[@"capacity"] unsignedLongLongValue] == capacity &&
            [json[@"positiveCallbacks"] unsignedLongLongValue] == valid &&
            [json[@"retainedCallbacks"] unsignedLongLongValue] == capacity &&
            [json[@"firstRetainedCallbackIndex"] unsignedLongLongValue] == valid-capacity &&
            [json[@"invalidCallbacks"] isEqual:@1] && [json[@"outOfOrderCallbacks"] isEqual:@1] &&
            [json[@"adjacentDuplicates"] isEqual:@1] && [json[@"truncated"] isEqual:@YES],
            "Wrapped trace lost its lifetime counters or omitted prefix");
    NSArray* seconds = json[@"callbackOrderSeconds"];
    require(seconds.count == capacity, "Unbounded or incomplete retained sequence");
    for (std::size_t i = 0; i < seconds.count; ++i) {
        require([seconds[i] doubleValue] == time_at(valid-capacity+i), "Incorrect callback order across wrap");
    }
}

void times_only_capacity() {
    constexpr std::size_t default_capacity = 131'072;
    require(!host::presented_times_only_requested(nullptr) &&
            !host::presented_times_only_requested("") &&
            !host::presented_times_only_requested("0") &&
             host::presented_times_only_requested("1"), "Long capture must be explicitly enabled");
    for (const char* value : {static_cast<const char*>(nullptr), "", "0", "-1", "+1", " 64", "64 ",
                              "3.5", "0x100", "12x", "524289", "18446744073709551616"}) {
        require(host::parse_presented_times_capacity(value) == default_capacity,
                "Invalid capacity did not fall back to the default");
    }
    require(host::parse_presented_times_capacity("1") == 1 &&
            host::parse_presented_times_capacity("262144") == 262'144 &&
            host::parse_presented_times_capacity("524288") == 524'288, "Valid capacity was rejected");
    host::PresentedTimesRing ring;
    require(!ring.enable(0) && !ring.enable(524'289) && !ring.enabled() && ring.capacity() == 0,
            "An unbounded or empty ring was allocated");
    require(ring.enable() && ring.capacity() == default_capacity, "The default ring size changed");
    ring.record(15.);
    require(ring.enable(default_capacity) && !ring.enable(1) && ring.count() == 1 &&
            ring.retained().front() == 15., "Repeated setup changed a running ring");
}

void long_times_only_trace(NSString* dir, std::size_t capacity, std::size_t minutes) {
    const auto complete_count = minutes * 60 * 60 + 1;
    const auto over_capacity = capacity + 17;
    host::PresentedTimesRing ring;
    ring.record(100.);
    require(!ring.enabled() && ring.capacity() == 0 && ring.count() == 0 && ring.retained().empty(),
            "A disabled run allocated a timestamp ring");
    require(ring.enable(capacity) && ring.capacity() == capacity, "Could not allocate the requested timestamp ring");

    host::DisplayClock clock;
    const auto time_at = [complete_count](std::size_t index) {
        // A duplicate and a reversed timestamp must survive in callback order.
        if (index == complete_count - 4) --index;
        if (index == complete_count - 2) index -= 2;
        return 100. + static_cast<double>(index) / 60.;
    };
    const auto add = [&](std::size_t begin, std::size_t end) {
        for (auto i = begin; i < end; ++i) {
            const auto seconds = time_at(i);
            require(clock.record(seconds) && clock.valid_count() == i + 1, "Incorrect clock index");
            ring.record(seconds);
        }
    };
    constexpr auto invalid_callbacks = 4;
    constexpr auto unreceived_callbacks = 2;
    const auto trace_path = [&](NSString* name) {
        return [dir stringByAppendingPathComponent:[NSString stringWithFormat:@"%@-%zu.json", name, capacity]];
    };
    const auto verify = [&](NSString* path, const host::PresentedTimesRing& retained, std::size_t count) {
        @autoreleasepool {
            const auto metrics = clock.summarize_sorted({});
            require(metrics.retained_callbacks == 0, "The summary unexpectedly supplied the extended ring");
            const auto submissions = count + invalid_callbacks + unreceived_callbacks;
            require(host::write_presented_times(path.fileSystemRepresentation, retained, metrics, submissions),
                    "Could not write the timestamp-only trace");
            NSDictionary* json = read_trace(path);
            const auto kept = std::min(count, capacity);
            require([json[@"capacity"] unsignedLongLongValue] == capacity &&
                    [json[@"positiveCallbacks"] unsignedLongLongValue] == count &&
                    [json[@"invalidCallbacks"] isEqual:@(invalid_callbacks)] &&
                    [json[@"adjacentDuplicates"] isEqual:@1] && [json[@"outOfOrderCallbacks"] isEqual:@1] &&
                    [json[@"submittedDrawables"] unsignedLongLongValue] == submissions &&
                    [json[@"unreceivedCallbacksAtSnapshot"] isEqual:@(unreceived_callbacks)] &&
                    [json[@"retainedCallbacks"] unsignedLongLongValue] == kept &&
                    [json[@"firstRetainedCallbackIndex"] unsignedLongLongValue] == count - kept &&
                    [json[@"truncated"] boolValue] == (count > capacity) &&
                    json[@"drawables"] == nil, "Timestamp-only trace has incorrect counts or drawable rows");
            NSArray* seconds = json[@"callbackOrderSeconds"];
            require(seconds.count == kept, "Incorrect timestamp-only sequence length");
            for (std::size_t i = 0; i < seconds.count; ++i) {
                require([seconds[i] doubleValue] == time_at(count - kept + i), "Lost the original callback order");
            }
            if (count == complete_count) {
                require([seconds.lastObject doubleValue] - [seconds.firstObject doubleValue] == minutes * 60.,
                        "The complete timestamp sequence did not cover the configured duration");
                const auto before = [NSData dataWithContentsOfFile:path];
                require(!host::write_presented_times(path.fileSystemRepresentation, retained, metrics, submissions) &&
                        [before isEqual:[NSData dataWithContentsOfFile:path]], "Timestamp-only trace was overwritten");
            }
        }
    };
    for (double invalid : {0., -1., std::numeric_limits<double>::infinity(),
                           std::numeric_limits<double>::quiet_NaN()}) {
        require(!clock.record(invalid), "An invalid displayed timestamp was accepted");
    }
    add(0, complete_count);
    auto inconsistent = clock.summarize_sorted({});
    ++inconsistent.valid_callbacks;
    NSString* invalid_path = trace_path(@"invalid-count");
    require(!host::write_presented_times(invalid_path.fileSystemRepresentation, ring, inconsistent,
                                         complete_count + invalid_callbacks + unreceived_callbacks) &&
            ![NSFileManager.defaultManager fileExistsAtPath:invalid_path],
            "A mismatched callback count wrote a timestamp-only trace");
    verify(trace_path(@"full"), ring, complete_count);
    add(complete_count, capacity);
    require(ring.count() == capacity && ring.retained().size() == capacity &&
            ring.retained().front() == time_at(0) && ring.retained().back() == time_at(capacity - 1),
            "Filling the ring exactly discarded a valid timestamp");
    add(capacity, capacity + 1);
    require(ring.count() == capacity + 1 && ring.retained().size() == capacity &&
            ring.retained().front() == time_at(capacity) && ring.retained()[1] == time_at(1),
            "The first wrap overwrote the wrong timestamp");
    add(capacity + 1, over_capacity);
    const auto detached = std::move(ring);
    require(!ring.enabled() && ring.capacity() == 0, "The detached ring can still receive callbacks");
    verify(trace_path(@"wrapped"), detached, over_capacity);
}

} // namespace

int main() {
    @autoreleasepool {
        auto* files = NSFileManager.defaultManager;
        NSString* dir = [files.temporaryDirectory.path stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
        if (![files createDirectoryAtPath:dir withIntermediateDirectories:NO attributes:nil error:nil]) return 1;
        int status = 0;
        try {
            optional_exit_only([dir stringByAppendingPathComponent:@"empty.json"]);
            complete_trace([dir stringByAppendingPathComponent:@"short.json"]);
            bounded_trace([dir stringByAppendingPathComponent:@"bounded.json"]);
            drawable_trace([dir stringByAppendingPathComponent:@"drawables.json"]);
            times_only_capacity();
            long_times_only_trace(dir, 131'072, 20);
            long_times_only_trace(dir, host::parse_presented_times_capacity("262144"), 60);
            std::cout << "MAC_HOST_PRESENTED_TRACE_PASS capacity=32769 callbacks=65543 ordered=true"
                         " truncated=true exitOnly=true exclusiveCreate=true"
                         " timesOnlyCapacity=131072 complete20MinuteCallbacks=72001 timesOnlyWrapped=true"
                         " configuredCapacity=262144 complete60MinuteCallbacks=216001 timesOnlyCountChecked=true\n";
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            status = 1;
        }
        [files removeItemAtPath:dir error:nil];
        return status;
    }
}
