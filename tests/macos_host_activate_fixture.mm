// SPDX-License-Identifier: GPL-3.0-only
#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>

#include <charconv>
#include <chrono>
#include <cstdio>
#include <libproc.h>
#include <string_view>
#include <sys/proc_info.h>
#include <unistd.h>

namespace {

NSString* canonical_path(NSString* path) {
    return path.stringByResolvingSymlinksInPath.precomposedStringWithCanonicalMapping;
}

bool owned_fixture(pid_t pid, pid_t runner, NSString* executable, proc_bsdinfo& info) {
    char path[PROC_PIDPATHINFO_MAXSIZE]{};
    if (proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &info, sizeof(info)) != static_cast<int>(sizeof(info)) ||
        info.pbi_pid != static_cast<unsigned>(pid) || info.pbi_ppid != static_cast<unsigned>(runner) ||
        info.pbi_pgid != static_cast<unsigned>(pid) || info.pbi_uid != geteuid() || !info.pbi_start_tvsec ||
        proc_pidpath(pid, path, sizeof(path)) <= 0) return false;
    return [canonical_path([NSString stringWithUTF8String:path]) isEqualToString:executable];
}

const char* activation_label(bool restoring) {
    return restoring ? "FIXTURE_RESTORE_ACTIVATION" : "FIXTURE_ACTIVATION";
}

int failure(bool restoring, pid_t pid, const char* reason) {
    std::fprintf(stderr, "%s_FAILED %d %s\n", activation_label(restoring), pid, reason);
    return 1;
}

int success(bool restoring, const char* action, pid_t pid, double started) {
    if (restoring) {
        std::printf("%s %s %d %.9f %.9f\n", activation_label(restoring), action, pid,
                    started, CACurrentMediaTime());
    } else {
        std::printf("%s %s %d\n", activation_label(restoring), action, pid);
    }
    return 0;
}

}  // namespace

int main(int argc, const char** argv) {
    @autoreleasepool {
        const bool restoring = argc == 4 && std::string_view(argv[3]) == "--after-unhide";
        if (argc != 3 && !restoring) return failure(false, 0, "Expected the fixture PID and absolute executable path.");
        pid_t pid = 0;
        const std::string_view text = argv[1];
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), pid);
        NSString* executable = canonical_path([NSString stringWithUTF8String:argv[2]]);
        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || pid <= 1 ||
            !executable.isAbsolutePath ||
            ![executable hasSuffix:@"/CoastalHostFixture.app/Contents/MacOS/CoastalMacHost"]) {
            return failure(restoring, pid, "Invalid fixture PID or executable path.");
        }

        const pid_t runner = getppid();
        proc_bsdinfo birth{};
        if (runner <= 1 || !owned_fixture(pid, runner, executable, birth)) {
            return failure(restoring, pid, "The target is not the runner's fixture process.");
        }

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
        do {
            NSRunningApplication* app = [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
            proc_bsdinfo current{};
            if (!owned_fixture(pid, runner, executable, current) ||
                current.pbi_start_tvsec != birth.pbi_start_tvsec ||
                current.pbi_start_tvusec != birth.pbi_start_tvusec) {
                return failure(restoring, pid, "The fixture process identity changed.");
            }
            if (app && !app.terminated && app.activationPolicy == NSApplicationActivationPolicyRegular &&
                (!restoring || !app.hidden)) {
                if (![app.bundleIdentifier isEqualToString:@"org.coastalcommand.host-fixture"] ||
                    ![canonical_path(app.executableURL.path) isEqualToString:executable]) {
                    return failure(restoring, pid, "The registered app identity differs from the fixture.");
                }
                const auto observing = restoring ? CACurrentMediaTime() : 0.;
                if (app.active && NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier == pid) {
                    return success(restoring, "already-active", pid, observing);
                }
                // This AppKit request addresses this registered app only.
                const auto requesting = restoring ? CACurrentMediaTime() : 0.;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
                const BOOL accepted = [app activateWithOptions:NSApplicationActivateIgnoringOtherApps];
#pragma clang diagnostic pop
                if (!accepted) return failure(restoring, pid, "AppKit declined the fixture activation request.");
                return success(restoring, "requested", pid, requesting);
            }
            [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
        } while (std::chrono::steady_clock::now() < deadline);
        return failure(restoring, pid, restoring ? "The restored fixture did not become visible within four seconds."
                                              : "The fixture did not register as a regular app within four seconds.");
    }
}
