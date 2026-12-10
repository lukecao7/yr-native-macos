// SPDX-License-Identifier: GPL-3.0-only
#import <Foundation/Foundation.h>

#include "presented_trace.h"
#include <cmath>
#include <cstring>

namespace coastal::macos_host {
namespace {

template<class TimeAt>
NSMutableDictionary* presented_report(std::size_t capacity, std::size_t retained,
                                      const DisplayClockMetrics& metrics, TimeAt time_at) {
    const auto total = metrics.valid_callbacks;
    const auto omitted = total - retained;
    const auto first_slot = omitted ? total % capacity : 0;
    NSMutableArray<NSNumber*>* seconds = [NSMutableArray arrayWithCapacity:retained];
    for (std::size_t i = 0; i < retained; ++i) {
        [seconds addObject:@(time_at((first_slot + i) % retained))];
    }
    return [@{
        @"schema": @"coastal-presented-times.v1",
        @"clock": @"CAMetalDrawable.presentedTime",
        @"unit": @"host seconds",
        @"pid": @(NSProcessInfo.processInfo.processIdentifier),
        @"capacity": @(capacity),
        @"positiveCallbacks": @(total),
        @"invalidCallbacks": @(metrics.invalid_callbacks),
        @"outOfOrderCallbacks": @(metrics.out_of_order),
        @"adjacentDuplicates": @(metrics.adjacent_duplicates),
        @"retainedCallbacks": @(retained),
        @"firstRetainedCallbackIndex": @(omitted),
        @"truncated": @(omitted != 0),
        @"callbackOrderSeconds": seconds,
    } mutableCopy];
}

bool write_report(NSDictionary* report, const char* path) {
    NSString* destination = [NSFileManager.defaultManager stringWithFileSystemRepresentation:path
                                                                                       length:std::strlen(path)];
    NSData* bytes = [NSJSONSerialization dataWithJSONObject:report options:0 error:nil];
    return bytes && [bytes writeToFile:destination options:NSDataWritingWithoutOverwriting error:nil];
}

} // namespace

bool write_presented_trace(const char* path, std::span<const PresentedFrame> ring,
                           const DisplayClockMetrics& metrics,
                           std::span<const DrawableTraceRow> drawables,
                           std::uint64_t total_drawables) {
    if (!path || path[0] != '/') return false;
    const auto total = metrics.valid_callbacks;
    if (ring.size() != std::min<std::uint64_t>(total, presentation_history_capacity) ||
        metrics.retained_callbacks != ring.size() ||
        drawables.size() != std::min<std::uint64_t>(total_drawables, presentation_history_capacity)) return false;

    @autoreleasepool {
        NSMutableDictionary* report = presented_report(presentation_history_capacity, ring.size(), metrics,
                                                       [&](std::size_t index) { return ring[index].time; });
        if (!drawables.empty()) {
            const auto omitted_drawables = total_drawables - drawables.size();
            const auto first_drawable_slot = omitted_drawables ? total_drawables % presentation_history_capacity : 0;
            NSMutableArray<NSArray<NSNumber*>*>* rows = [NSMutableArray arrayWithCapacity:drawables.size()];
            const auto time = [](double value) { return std::isfinite(value) && value > 0 ? value : 0.; };
            for (std::size_t i = 0; i < drawables.size(); ++i) {
                const auto& row = drawables[(first_drawable_slot + i) % drawables.size()];
                [rows addObject:@[@(row.commit), @(row.drawable_id),
                    @(time(row.request_begin)), @(time(row.request_return)),
                    @(time(row.commit_begin)), @(time(row.commit_return)),
                    @(time(row.scheduled_callback)), @(time(row.gpu_callback)),
                    @(time(row.gpu_start)), @(time(row.gpu_end)), @(row.gpu_completed),
                    @(time(row.presented_at)), @(time(row.presented_callback))]];
            }
            report[@"drawables"] = @{
                @"clock": @"Metal host seconds (Mach absolute time)",
                @"requestMode": @"immediate",
                @"submittedDrawables": @(total_drawables),
                @"firstRetainedSubmissionIndex": @(omitted_drawables),
                @"columns": @[@"commit", @"drawableID", @"presentRequestBegin", @"presentRequestReturn",
                    @"commitBegin", @"commitReturn", @"scheduledCallback", @"gpuCallback",
                    @"gpuStart", @"gpuEnd", @"gpuCompleted", @"presentedAt", @"presentedCallback"],
                @"rows": rows,
            };
        }
        return write_report(report, path);
    }
}

bool write_presented_times(const char* path, const PresentedTimesRing& ring,
                           const DisplayClockMetrics& metrics, std::uint64_t submitted_drawables) {
    if (!path || path[0] != '/' || !ring.enabled() || ring.count() != metrics.valid_callbacks) return false;
    const auto total = metrics.valid_callbacks + metrics.invalid_callbacks;
    if (submitted_drawables < total) return false;

    @autoreleasepool {
        const auto times = ring.retained();
        NSMutableDictionary* report = presented_report(presented_times_capacity, times.size(), metrics,
                                                       [&](std::size_t index) { return times[index]; });
        report[@"submittedDrawables"] = @(submitted_drawables);
        report[@"unreceivedCallbacksAtSnapshot"] = @(submitted_drawables - total);
        return write_report(report, path);
    }
}

} // namespace coastal::macos_host
