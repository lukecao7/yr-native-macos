// SPDX-License-Identifier: GPL-3.0-only
#import <AppKit/AppKit.h>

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

int failure(pid_t pid, const char* reason) {
    std::fprintf(stderr, "FIXTURE_ACTIVATION_FAILED %d %s\n", pid, reason);
    return 1;
}

}  // namespace

int main(int argc, const char** argv) {
    @autoreleasepool {
        if (argc != 3) return failure(0, "Expected the fixture PID and absolute executable path.");
        pid_t pid = 0;
        const std::string_view text = argv[1];
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), pid);
        NSString* executable = canonical_path([NSString stringWithUTF8String:argv[2]]);
        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || pid <= 1 ||
            !executable.isAbsolutePath ||
            ![executable hasSuffix:@"/CoastalHostFixture.app/Contents/MacOS/CoastalMacHost"]) {
            return failure(pid, "Invalid fixture PID or executable path.");
        }

        const pid_t runner = getppid();
        proc_bsdinfo birth{};
        if (runner <= 1 || !owned_fixture(pid, runner, executable, birth)) {
            return failure(pid, "The target is not the runner's fixture process.");
        }

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
        do {
            NSRunningApplication* app = [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
            proc_bsdinfo current{};
            if (!owned_fixture(pid, runner, executable, current) ||
                current.pbi_start_tvsec != birth.pbi_start_tvsec ||
                current.pbi_start_tvusec != birth.pbi_start_tvusec) {
                return failure(pid, "The fixture process identity changed.");
            }
            if (app && !app.terminated && app.activationPolicy == NSApplicationActivationPolicyRegular) {
                if (![app.bundleIdentifier isEqualToString:@"org.coastalcommand.host-fixture"] ||
                    ![canonical_path(app.executableURL.path) isEqualToString:executable]) {
                    return failure(pid, "The registered app identity differs from the fixture.");
                }
                if (app.active && NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier == pid) {
                    std::printf("FIXTURE_ACTIVATION already-active %d\n", pid);
                    return 0;
                }
                // This AppKit request addresses this registered app only.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
                const BOOL accepted = [app activateWithOptions:NSApplicationActivateIgnoringOtherApps];
#pragma clang diagnostic pop
                if (!accepted) return failure(pid, "AppKit declined the fixture activation request.");
                std::printf("FIXTURE_ACTIVATION requested %d\n", pid);
                return 0;
            }
            [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
        } while (std::chrono::steady_clock::now() < deadline);
        return failure(pid, "The fixture did not register as a regular app within four seconds.");
    }
}
