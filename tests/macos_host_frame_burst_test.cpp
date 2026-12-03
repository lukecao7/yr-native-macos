// SPDX-License-Identifier: GPL-3.0-only
#include "macos_host/presented_frame_bursts.h"

#include <array>
#include <cassert>
#include <filesystem>
#include <iterator>

int main() {
    namespace fs = std::filesystem;
    namespace host = coastal::macos_host;
    char temp[] = "/tmp/coastal-frame-burst-XXXXXX";
    const fs::path dir(::mkdtemp(temp));
    const auto gate_file = dir / "burst-gate.bin";
    const int fd = ::open(gate_file.c_str(), O_CREAT | O_EXCL | O_RDWR, 0600);
    assert(fd >= 0 && ::ftruncate(fd, 16) == 0);
    host::PresentedFrameBursts capture(dir.c_str());
    std::array<std::uint8_t, 4> pixel{17, 34, 51, 255};
    host::Frame frame{};
    frame.rgba = pixel;
    frame.viewport = {1, 1};
    frame.commit.index = 5;
    assert(!capture.sample(frame));

    const std::array<std::uint64_t, 2> interval{mach_absolute_time(), UINT64_MAX};
    assert(::pwrite(fd, interval.data(), sizeof(interval), 0) == sizeof(interval));
    auto first = capture.sample(frame);
    assert(first);
    first->presented(1.25);
    pixel[0] = 99;
    ++frame.commit.index;
    auto unshown = capture.sample(frame);
    assert(unshown);
    unshown->presented(0);
    ++frame.commit.index;
    auto last = capture.sample(frame);
    assert(last);
    last->presented(1.5);
    ++frame.commit.index;
    auto pending = capture.sample(frame);
    assert(pending);
    assert(capture.export_samples() && capture.export_samples());

    std::ifstream raw(dir / "presented-frames/native-bursts.rgba", std::ios::binary);
    const std::vector<std::uint8_t> bytes(std::istreambuf_iterator<char>(raw), {});
    assert(bytes == (std::vector<std::uint8_t>{17, 34, 51, 255, 99, 34, 51, 255}));
    std::ifstream ledger(dir / "presented-frames/native-bursts.jsonl");
    std::string header, a, b, c, d;
    assert(std::getline(ledger, header) && std::getline(ledger, a) &&
           std::getline(ledger, b) && std::getline(ledger, c) && std::getline(ledger, d));
    assert(a.find("\"presentedHostNs\":1250000000") != a.npos);
    assert(b.find("\"offset\":4,\"bytes\":0") != b.npos);
    assert(c.find("\"offset\":4,\"bytes\":4") != c.npos);
    assert(b.find("\"callbackReceived\":true") != b.npos);
    assert(d.find("\"callbackReceived\":false") != d.npos && d.find("\"offset\":8,\"bytes\":0") != d.npos);
    ::close(fd);
    fs::remove_all(dir);
}
