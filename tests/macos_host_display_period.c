// SPDX-License-Identifier: GPL-3.0-only
// Measure the physical display clock independently of any application submissions.
#include <CoreGraphics/CoreGraphics.h>
#include <CoreVideo/CoreVideo.h>
#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static CVReturn pulse(CVDisplayLinkRef link, const CVTimeStamp *now, const CVTimeStamp *next,
                      CVOptionFlags input, CVOptionFlags *output, void *context) {
    (void)link; (void)now; (void)next; (void)input; (void)output; (void)context;
    return kCVReturnSuccess;
}

int main(int argc, char **argv) {
    CGDirectDisplayID display = CGMainDisplayID();
    if (argc == 2) {
        char *end = NULL;
        errno = 0;
        const unsigned long id = strtoul(argv[1], &end, 10);
        if (errno || end == argv[1] || *end || id == 0 || id > UINT32_MAX) {
            fputs("Expected a positive decimal display identifier.\n", stderr);
            return 2;
        }
        display = (CGDirectDisplayID)id;
    } else if (argc != 1) {
        fputs("Usage: display-period [display-id]\n", stderr);
        return 2;
    }

    CGDisplayModeRef mode = CGDisplayCopyDisplayMode(display);
    if (!mode) {
        fputs("No active mode for the requested display.\n", stderr);
        return 1;
    }
    const double mode_hz = CGDisplayModeGetRefreshRate(mode);
    CGDisplayModeRelease(mode);

    CVDisplayLinkRef link = NULL;
    CVReturn status = CVDisplayLinkCreateWithCGDisplay(display, &link);
    if (status == kCVReturnSuccess) status = CVDisplayLinkSetOutputCallback(link, pulse, NULL);
    if (status == kCVReturnSuccess) status = CVDisplayLinkStart(link);
    if (status != kCVReturnSuccess) {
        fprintf(stderr, "Cannot sample display %u (CoreVideo %d).\n", display, status);
        if (link) CVDisplayLinkRelease(link);
        return 1;
    }
    struct timespec remaining = {1, 100000000};
    while (nanosleep(&remaining, &remaining) == -1 && errno == EINTR) {}
    const double period = CVDisplayLinkGetActualOutputVideoRefreshPeriod(link);
    const CVTime nominal = CVDisplayLinkGetNominalOutputVideoRefreshPeriod(link);
    CVDisplayLinkStop(link);
    CVDisplayLinkRelease(link);
    if (!isfinite(period) || period <= 0) {
        fputs("CoreVideo did not report a measured refresh period.\n", stderr);
        return 1;
    }
    printf("{\"displayId\":%u,\"modeHz\":", display);
    if (isfinite(mode_hz) && mode_hz > 0) printf("%.10f", mode_hz);
    else fputs("null", stdout);
    printf(",\"actualPeriodNs\":%.5f,\"nominalValue\":%lld,\"nominalScale\":%d}\n",
           period * 1e9, (long long)nominal.timeValue, (int)nominal.timeScale);
    return 0;
}
