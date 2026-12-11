// SPDX-License-Identifier: GPL-3.0-only
#include "macos_host/session.h"
#include "rts_core/snapshot.h"

#include <array>
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/utsname.h>
#include <unistd.h>

namespace fs = std::filesystem;
namespace host = coastal::macos_host;
namespace rts = coastal::rts;

namespace {

constexpr unsigned leg = 36;
constexpr unsigned fifo_depth = 2;
constexpr std::uint16_t save_key = 96, load_key = 101, pause_key = 35;

void require(bool condition, std::string_view reason) {
    if (!condition) throw std::runtime_error(std::string(reason));
}

ino_t file_identity(const fs::path& file) {
    struct stat record {};
    return ::stat(file.c_str(), &record) == 0 ? record.st_ino : 0;
}

void report_process() {
#if defined(__arm64__) || defined(__aarch64__)
    constexpr auto architecture = "arm64";
#elif defined(__x86_64__)
    constexpr auto architecture = "x86_64";
#else
#error Unsupported macOS test architecture
#endif
    struct utsname machine {};
    require(::uname(&machine) == 0, "Cannot query the running architecture.");
    int translated = -1;
    std::size_t size = sizeof(translated);
    require(::sysctlbyname("sysctl.proc_translated", &translated, &size, nullptr, 0) == 0,
            "Cannot determine whether this process is translated.");
    std::cout << "SAVE_INTEROP_PROCESS " << ::getpid() << ' ' << architecture
              << ' ' << machine.machine << ' ' << translated << std::endl;
}

class Replay {
public:
    explicit Replay(const host::LaunchOptions& options) {
        std::string error;
        session_ = host::create_session(options, error);
        require(session_ != nullptr, error);
        require(session_->supports_frame_ready_notifications(), "Expected the public presented session.");
        session_->set_frame_ready_handler([this] {
            std::lock_guard lock(mutex_);
            ++produced_;
            changed_.notify_one();
        });
        session_->set_snapshot_result_handler([this](host::SnapshotResult result) {
            std::lock_guard lock(mutex_);
            if (result_count_ < results_.size()) results_[result_count_] = result;
            ++result_count_;
            changed_.notify_one();
        });
    }

    void key(std::uint16_t code, std::string_view characters = {}) {
        session_->key_event({host::KeyEvent::Phase::Down, code, 0, false, characters, characters});
    }

    void start() {
        require(!session_->advance_frame(), "The worker should start with an empty frame queue.");
    }

    // A full queue blocks the worker. The next input batch then runs before
    // the tick enabled by releasing one frame.
    void fill(unsigned frames) {
        while (delivered_ < frames - fifo_depth) consume();
        std::unique_lock lock(mutex_);
        wait(lock, [&] { return produced_ >= frames; });
        require(produced_ == frames, "Unexpected number of prepared frames.");
    }

    void consume() {
        {
            std::unique_lock lock(mutex_);
            wait(lock, [&] { return produced_ > delivered_; });
        }
        const auto frame = session_->advance_frame();
        require(frame && frame->commit.index == delivered_, "A frame was lost or out of order.");
        ++delivered_;
    }

    void expect(host::SnapshotResult result) {
        std::unique_lock lock(mutex_);
        wait(lock, [&] { return result_count_ > checked_; });
        require(checked_ < results_.size() && results_[checked_] == result,
                "The ordinary F5/F9 callback reported an unexpected result.");
        ++checked_;
        lock.unlock();
        std::cout << "SAVE_INTEROP_RESULT "
                  << (result == host::SnapshotResult::Loaded ? "Loaded" : "Saved") << std::endl;
    }

private:
    template <typename Predicate>
    void wait(std::unique_lock<std::mutex>& lock, Predicate predicate) {
        require(changed_.wait_for(lock, std::chrono::seconds(15), predicate),
                "The host session did not produce the expected frame or save result.");
    }

    std::mutex mutex_;
    std::condition_variable changed_;
    unsigned produced_ = 0, delivered_ = 0, result_count_ = 0, checked_ = 0;
    std::array<host::SnapshotResult, 3> results_{};
    // Join the worker before destroying the members it can still call.
    std::unique_ptr<host::Session> session_;
};

void verify_save(const fs::path& file, ino_t previous, unsigned step, bool paused) {
    const auto inode = file_identity(file);
    require(inode && inode != previous, "F5 did not replace the save file.");
    std::string error;
    const auto world = rts::load_world(file, error);
    require(world.has_value(), error);
    require(world->step == step, "Saved match progress differs from the expected step.");
    require(world->side(rts::Side::Blue).production_paused == paused,
            "The saved match did not retain the expected player production state.");
    std::cout << "SAVE_INTEROP_CHECKPOINT " << step << std::endl;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        report_process();
        require(argc == 4, "Usage: save_interop_test fresh|resume DATA_DIR SAVE_DIR");
        const std::string_view mode = argv[1];
        const bool fresh = mode == "fresh";
        require(fresh || mode == "resume", "Expected fresh or resume.");
        host::LaunchOptions options;
        options.data_directory = argv[2];
        options.save_directory = argv[3];
        options.skirmish_map = "Basin.map";
        options.strict_audit = true;
        const auto save = options.save_directory / "CoastalHost.snapshot";
        const auto start_inode = file_identity(save);
        require((start_inode == 0) == fresh, "Unexpected input save for this case.");

        Replay replay(options);
        if (fresh) {
            replay.key(pause_key, "p");
            replay.start();
            replay.fill(leg);
            replay.key(save_key);
            replay.key(pause_key, "p");
            replay.consume();
        } else {
            // Capture F9's restored state before the first new tick.
            replay.key(load_key);
            replay.key(save_key);
            replay.key(pause_key, "p");
            replay.start();
            replay.expect(host::SnapshotResult::Loaded);
        }
        replay.expect(host::SnapshotResult::Saved);
        verify_save(save, start_inode, leg, true);
        fs::copy_file(save, options.save_directory / "step-36.snapshot");

        replay.fill(fresh ? 2 * leg : leg);
        const auto first_inode = file_identity(save);
        replay.key(save_key);
        replay.consume();
        replay.expect(host::SnapshotResult::Saved);
        verify_save(save, first_inode, 2 * leg, false);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
