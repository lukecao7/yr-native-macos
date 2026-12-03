// SPDX-License-Identifier: GPL-3.0-only
#include "macos_host/presented_frame_bursts.h"

#include <array>
#include <cassert>
#include <chrono>
#include <filesystem>
#include <iterator>
#include <thread>

int main() {
    namespace fs = std::filesystem;
    namespace host = coastal::macos_host;
    char temp[] = "/tmp/coastal-frame-burst-XXXXXX";
    const fs::path dir(::mkdtemp(temp));
    const auto gate_file = dir / "burst-gate.bin";
    const int fd = ::open(gate_file.c_str(), O_CREAT | O_EXCL | O_RDWR, 0600);
    assert(fd >= 0 && ::ftruncate(fd, 16) == 0);
    host::PresentedFrameBursts capture(dir.c_str());
    auto pixel = std::make_shared<std::array<std::uint8_t, 4>>(
        std::array<std::uint8_t, 4>{17, 34, 51, 255});
    auto source = std::shared_ptr<const std::uint8_t>(pixel, pixel->data());
    host::Frame frame{};
    frame.rgba = *pixel;
    frame.viewport = {1, 1};
    frame.commit.index = 5;
    assert(!capture.sample(frame, source));

    const std::array<std::uint64_t, 2> interval{mach_absolute_time(), UINT64_MAX};
    assert(::pwrite(fd, interval.data(), sizeof(interval), 0) == sizeof(interval));
    assert(!capture.sample(frame, {}));
    assert(!capture.sample(frame, {pixel, pixel->data() + 1}));
    auto first = capture.sample(frame, source);
    assert(first);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (first->copying() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    assert(!first->copying());
    (*pixel)[0] = 99;
    ++frame.commit.index;
    auto unshown = capture.sample(frame, source);
    assert(unshown);
    unshown->presented(0);
    // A retried commit uses the same source bytes and a separate callback.
    auto last = capture.sample(frame, source);
    assert(last);
    last->presented(1.5);
    first->presented(1.25);
    ++frame.commit.index;
    auto pending = capture.sample(frame, source);
    assert(pending);
    frame.rgba = {};
    pixel.reset();
    source.reset();
    assert(capture.export_samples() && capture.export_samples());
    assert(!unshown->copying() && !last->copying() && !pending->copying());

    std::ifstream raw(dir / "presented-frames/native-bursts.rgba", std::ios::binary);
    const std::vector<std::uint8_t> bytes(std::istreambuf_iterator<char>(raw), {});
    assert(bytes == (std::vector<std::uint8_t>{17, 34, 51, 255, 99, 34, 51, 255}));
    std::ifstream ledger(dir / "presented-frames/native-bursts.jsonl");
    std::string header, a, b, c, d;
    assert(std::getline(ledger, header) && std::getline(ledger, a) &&
           std::getline(ledger, b) && std::getline(ledger, c) && std::getline(ledger, d));
    assert(header.find("\"missedSamples\":2") != header.npos);
    assert(a.find("\"presentedHostNs\":1250000000") != a.npos);
    assert(b.find("\"commit\":6") != b.npos && c.find("\"commit\":6") != c.npos);
    assert(b.find("\"offset\":4,\"bytes\":0") != b.npos);
    assert(c.find("\"offset\":4,\"bytes\":4") != c.npos);
    assert(c.find("\"presentedHostNs\":1500000000") != c.npos);
    assert(b.find("\"callbackReceived\":true") != b.npos);
    assert(d.find("\"callbackReceived\":false") != d.npos && d.find("\"offset\":8,\"bytes\":0") != d.npos);
    assert(!std::getline(ledger, d));
    ::close(fd);
    fs::remove_all(dir);
}
