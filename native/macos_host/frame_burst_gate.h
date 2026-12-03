// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <mach/mach_time.h>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace coastal::macos_host {

class FrameBurstGate {
public:
    explicit FrameBurstGate(const char* path) {
        if (!path) return;
        const auto file = std::string(path) + "/burst-gate.bin";
        const int fd = ::open(file.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) return;
        struct stat info{};
        if (::fstat(fd, &info) == 0 && S_ISREG(info.st_mode) &&
            info.st_uid == ::getuid() && (info.st_mode & 0077) == 0 && info.st_size == 16) {
            auto* data = ::mmap(nullptr, 16, PROT_READ, MAP_SHARED, fd, 0);
            if (data != MAP_FAILED) gate_ = static_cast<const std::uint64_t*>(data);
        }
        ::close(fd);
    }

    ~FrameBurstGate() {
        if (gate_) ::munmap(const_cast<std::uint64_t*>(gate_), 16);
    }

    FrameBurstGate(const FrameBurstGate&) = delete;
    FrameBurstGate& operator=(const FrameBurstGate&) = delete;

    static const char* output_directory() noexcept {
        const auto* path = std::getenv("COASTAL_FRAME_BURST_DIR");
        return path && path[0] == '/' ? path : nullptr;
    }

    std::uint64_t burst() const noexcept {
        if (!gate_) return 0;
        const auto begin = __atomic_load_n(gate_, __ATOMIC_ACQUIRE);
        if (!begin) return 0;
        const auto end = __atomic_load_n(gate_ + 1, __ATOMIC_ACQUIRE);
        const auto now = mach_absolute_time();
        return begin <= now && now < end &&
            begin == __atomic_load_n(gate_, __ATOMIC_ACQUIRE) ? begin : 0;
    }

private:
    const std::uint64_t* gate_{};
};

} // namespace coastal::macos_host
