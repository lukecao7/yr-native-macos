// SPDX-License-Identifier: GPL-3.0-only
#include "macos_host/display_camera_clock.h"
#include "macos_host/presented_session.h"
#include "macos_host/viewport_geometry.h"
#include "rts_3d/scene.h"
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <thread>
#include <vector>
using namespace std::chrono_literals;
namespace host=coastal::macos_host;
namespace {
void require(bool okay,const char* reason){if(!okay)throw std::runtime_error(reason);}
struct Control{
    std::mutex mutex;std::condition_variable changed;
    bool entered=false,released=false,fail_frame=false;
    std::string key;bool scene=false;std::size_t terrain_calls=0;
    std::thread::id terrain_thread,frame_thread,input_thread;
    std::thread::id clock_thread;
    std::size_t clock_samples=0,clock_starts=0;
    std::chrono::nanoseconds elapsed{}, last_elapsed{};
    bool wait_for_key=false;
    std::array<host::FrameClock::time_point,2> first_camera_samples{};
    std::size_t camera_sample_count=0,camera_resets=0;
    std::thread::id camera_thread;
};
struct ReleaseOnExit{
    std::shared_ptr<Control> state;
    ~ReleaseOnExit(){std::lock_guard lock(state->mutex);state->released=true;state->changed.notify_all();}
};
class Fake final:public host::Session{
public:
    bool has_software_cursor()const noexcept override {return frames_%2==1;}
    explicit Fake(std::shared_ptr<Control> state, host::FrameClock::duration interval=3ms)
        : state_(std::move(state)), interval_(interval) {}
    host::Viewport viewport()const noexcept override{return {2,2};}
    host::FrameClock::duration frame_interval()const noexcept override{return interval_;}
    void set_frame_elapsed(std::chrono::nanoseconds value) noexcept override {
        std::lock_guard lock(state_->mutex);
        state_->clock_thread = std::this_thread::get_id();
        ++state_->clock_samples;
        if (value == 0ns) ++state_->clock_starts;
        state_->elapsed += value;
        state_->last_elapsed = value;
    }
    void set_camera_sample_time(host::FrameClock::time_point value) noexcept override {
        std::lock_guard lock(state_->mutex);
        state_->camera_thread=std::this_thread::get_id();
        if(state_->camera_sample_count<state_->first_camera_samples.size())
            state_->first_camera_samples[state_->camera_sample_count]=value;
        ++state_->camera_sample_count;
    }
    void reset_frame_elapsed() noexcept override {
        std::lock_guard lock(state_->mutex);
        ++state_->camera_resets;
    }
    std::shared_ptr<const coastal::rts::view3d::TerrainMesh> terrain_for_metal()override{
        std::lock_guard lock(state_->mutex);++state_->terrain_calls;state_->terrain_thread=std::this_thread::get_id();return terrain_;
    }
    void pointer_event(host::PointerEvent)noexcept override{}
    void scene_available(bool ready)noexcept override{std::lock_guard lock(state_->mutex);state_->scene=ready;}
    void key_event(host::KeyEvent event) noexcept override {
        std::lock_guard lock(state_->mutex);
        state_->input_thread = std::this_thread::get_id();
        state_->key = event.characters;
        state_->changed.notify_all();
    }
    std::optional<host::Frame> advance_frame()override{
        {
            std::unique_lock lock(state_->mutex);
            state_->entered=true;state_->frame_thread=std::this_thread::get_id();state_->changed.notify_all();
            state_->changed.wait(lock,[&]{return state_->released;});
            if(state_->fail_frame)throw std::runtime_error("synthetic frame failure");
            if(state_->wait_for_key && state_->key.empty())return std::nullopt;
        }
        const auto index=frames_++;pixels_.assign(16,std::uint8_t(index+1));scene_.step=index;
        return host::Frame{{index,1200,true},index%2?std::span<const std::uint8_t>{}:std::span<const std::uint8_t>{pixels_},{},index%2?&scene_:nullptr};
    }
private:std::shared_ptr<Control> state_;host::FrameClock::duration interval_;std::shared_ptr<const coastal::rts::view3d::TerrainMesh> terrain_=std::make_shared<coastal::rts::view3d::TerrainMesh>();std::vector<std::uint8_t> pixels_;coastal::rts::view3d::SceneFrame scene_;std::uint64_t frames_=0;
};
host::Frame wait_frame(host::Session& s,std::span<std::uint8_t> target={}){
    const auto end=host::FrameClock::now()+2s;
    while(host::FrameClock::now()<end){if(auto f=target.empty()?s.advance_frame():s.advance_frame_into(target))return *f;std::this_thread::sleep_for(1ms);}
    throw std::runtime_error("producer did not publish a frame");
}
void immutable_frames_and_inputs(){
    auto state=std::make_shared<Control>();auto session=host::make_presented_session(std::make_unique<Fake>(state));
    ReleaseOnExit release{state};
    const auto terrain=session->terrain_for_metal();require(bool(terrain),"setup terrain missing");
    session->scene_available(true);
    {std::string text="borrowed-key";session->key_event({host::KeyEvent::Phase::Down,9,0,false,text,text});}
    require(!session->advance_frame(),"a blocked producer returned a fabricated frame");
    {std::unique_lock lock(state->mutex);require(state->changed.wait_for(lock,2s,[&]{return state->entered;}),"producer never started");}
    require(session->terrain_for_metal()==terrain&&session->terrain_for_metal()==terrain,"later terrain query changed the setup snapshot");
    const auto before=host::FrameClock::now();require(!session->advance_frame(),"blocked producer unexpectedly became ready");
    require(host::FrameClock::now()-before<20ms,"GUI waited for simulation work");
    {std::lock_guard lock(state->mutex);require(state->scene&&state->key=="borrowed-key","setup/input order or borrowed key lifetime changed");require(state->terrain_calls==1&&state->terrain_thread==std::this_thread::get_id()&&state->frame_thread!=std::this_thread::get_id(),"terrain query reached the worker-owned runtime after setup");state->released=true;state->changed.notify_all();}
    const auto first=wait_frame(*session);require(first.commit.index==0&&first.rgba_owner&&first.rgba.front()==1,"first immutable frame invalid");
    require(session->has_software_cursor(),"first delivered frame lost its software cursor");
    const auto second=wait_frame(*session);require(second.commit.index==1&&second.scene&&second.scene->step==1&&second.rgba_owner,"owned 3D scene missing");
    require(!session->has_software_cursor(),"second delivered frame retained the previous cursor");
    const auto third=wait_frame(*session);require(third.commit.index==2&&third.rgba.front()==3,"producer dropped or repeated a commit");
    require(first.rgba.front()==1&&second.scene->step==1,"new production mutated a pending presentation");
    session.reset();require(first.rgba.front()==1&&second.scene->step==1,"shutdown invalidated retained frame storage");
}
void borrowed_target_frames(){
    auto state=std::make_shared<Control>();state->released=true;
    auto session=host::make_presented_session(std::make_unique<Fake>(state));
    std::array<std::uint8_t,16> target{};
    const auto first=wait_frame(*session,target);
    require(first.commit.index==0&&first.rgba.data()==target.data()&&first.rgba.size()==target.size()&&first.rgba.front()==1&&!first.rgba_owner&&!first.scene,"copied host target advertises a false immutable owner");
    const auto second=wait_frame(*session,target);
    require(second.commit.index==1&&second.rgba.empty()&&second.rgba_owner&&second.scene&&second.scene->step==1,"target path failed to retain an immutable scene");
    const auto third=wait_frame(*session,target);
    require(third.commit.index==2&&third.rgba.data()==target.data()&&third.rgba.front()==3&&!third.rgba_owner,"host target was not reused as borrowed storage");
    session.reset();require(second.scene->step==1,"target-path scene lifetime ended at shutdown");
}
void producer_error(){
    auto state=std::make_shared<Control>();state->released=true;state->fail_frame=true;
    auto session=host::make_presented_session(std::make_unique<Fake>(state));
    bool forwarded=false;
    try{(void)wait_frame(*session);}catch(const std::runtime_error& error){forwarded=std::string(error.what())=="synthetic frame failure";}
    require(forwarded,"producer exception was lost or escaped its thread");
}
class SnapshotSession final : public host::Session {
public:
    struct History {
        std::vector<std::string> inputs;
        std::vector<host::SnapshotResult> results;
        std::uint64_t frames = 0;
        std::thread::id input_thread;
    };

    SnapshotSession(History& history, std::shared_ptr<Control> gate = {})
        : history_(history), gate_(std::move(gate)) {}

    host::Viewport viewport() const noexcept override { return {1, 1}; }
    host::FrameClock::duration frame_interval() const noexcept override { return 2ms; }
    void pointer_event(host::PointerEvent) noexcept override {}
    bool supports_snapshot_files() const noexcept override { return true; }
    void set_snapshot_result_handler(SnapshotResultHandler handler) noexcept override {
        result_ = std::move(handler);
    }
    void key_event(host::KeyEvent event) noexcept override {
        history_.input_thread = std::this_thread::get_id();
        history_.inputs.emplace_back(event.characters);
        if (event.characters == "pause") {
            std::unique_lock lock(gate_->mutex);
            gate_->entered = true;
            gate_->changed.notify_all();
            gate_->changed.wait(lock, [&] { return gate_->released; });
        } else if (event.characters == "quick" && result_) {
            result_(host::SnapshotResult::Saved);
        }
    }
    void request_snapshot(host::SnapshotOperation operation, std::filesystem::path path) noexcept override {
        history_.inputs.push_back(path.string());
        if (!result_) return;
        if (operation == host::SnapshotOperation::Load) result_(host::SnapshotResult::Loaded);
        else if (path == "blocked") result_(host::SnapshotResult::SaveFailed);
        else result_(host::SnapshotResult::Saved);
    }
    std::optional<host::Frame> advance_frame() override {
        return host::Frame{{history_.frames++, 1, false}, pixels_};
    }

private:
    History& history_;
    std::shared_ptr<Control> gate_;
    SnapshotResultHandler result_;
    std::array<std::uint8_t, 4> pixels_{};
};

void send_key(host::Session& session, std::string_view characters) {
    session.key_event({host::KeyEvent::Phase::Down, 0, 0, false, characters, characters});
}

void finish_inputs_before_first_frame() {
    SnapshotSession::History history;
    auto session = host::make_presented_session(std::make_unique<SnapshotSession>(history));
    session->set_snapshot_result_handler([&](host::SnapshotResult result) { history.results.push_back(result); });
    send_key(*session, "quick");
    session->request_snapshot(host::SnapshotOperation::Load, "load");
    session->request_snapshot(host::SnapshotOperation::Save, "blocked");
    session->finish_pending_inputs();
    require(history.inputs == std::vector<std::string>{"quick", "load", "blocked"},
            "An unstarted producer lost the input order");
    require(history.results == std::vector{host::SnapshotResult::Saved, host::SnapshotResult::Loaded,
                                           host::SnapshotResult::SaveFailed},
            "Finishing inputs lost or changed actual snapshot outcomes");
    require(history.input_thread != std::this_thread::get_id() && history.frames == 0,
            "Finishing must use the input owner and must not render a frame");
    send_key(*session, "rejected");
    require(!session->advance_frame(), "A finished producer must not restart");
    session->finish_pending_inputs();
    require(history.inputs.size() == 3, "A finished producer ran more inputs");

    auto unused = host::make_presented_session(std::make_unique<SnapshotSession>(history));
    unused->finish_pending_inputs();
    require(history.frames == 0, "Finishing an unused session must remain frame-free");
}

void finish_inputs_with_full_ready_frames() {
    SnapshotSession::History history;
    std::promise<void> filled;
    auto ready = filled.get_future();
    std::size_t notifications = 0;
    auto session = host::make_presented_session(std::make_unique<SnapshotSession>(history));
    session->set_frame_ready_handler([&] { if (++notifications == 2) filled.set_value(); });
    (void)session->advance_frame();
    require(ready.wait_for(2s) == std::future_status::ready, "The ready queue did not fill");
    session->set_snapshot_result_handler([&](host::SnapshotResult result) { history.results.push_back(result); });
    session->request_snapshot(host::SnapshotOperation::Save, "named");
    send_key(*session, "quick");
    session->finish_pending_inputs();
    require(history.frames == 2 && notifications == 2, "Finishing inputs published an extra frame");
    require(history.inputs == std::vector<std::string>{"named", "quick"} &&
            history.results == std::vector(2, host::SnapshotResult::Saved),
            "A full ready queue lost or reordered accepted saves");
}

void finish_inputs_with_worker_batch_and_retained_frames() {
    SnapshotSession::History history;
    std::promise<void> filled;
    auto ready = filled.get_future();
    std::size_t notifications = 0;
    auto gate = std::make_shared<Control>();
    auto session = host::make_presented_session(std::make_unique<SnapshotSession>(history, gate),
                                               host::ProducerPacing::WallClockBackpressure);
    ReleaseOnExit release{gate};
    session->set_frame_ready_handler([&] { if (++notifications == 4) filled.set_value(); });
    const auto first = wait_frame(*session);
    const auto second = wait_frame(*session);
    require(ready.wait_for(2s) == std::future_status::ready, "Four owned frames were not published");

    send_key(*session, "pause");
    session->request_snapshot(host::SnapshotOperation::Save, "private");
    const auto third = wait_frame(*session);
    {
        std::unique_lock lock(gate->mutex);
        require(gate->changed.wait_for(lock, 2s, [&] { return gate->entered; }),
                "The producer did not take the first input batch");
    }
    session->request_snapshot(host::SnapshotOperation::Load, "later");
    {
        std::lock_guard lock(gate->mutex);
        gate->released = true;
        gate->changed.notify_all();
    }
    // All four frame packets remain owned by either the test or the ready queue.
    session->finish_pending_inputs();
    require(history.frames == 4 && first.rgba.size() == 4 && second.rgba.size() == 4 && third.rgba.size() == 4,
            "Finishing inputs waited for or invalidated retained frame packets");
    require(history.inputs == std::vector<std::string>{"pause", "private", "later"},
            "Finishing lost or reordered the private and later input batches");
}

void failed_producer_does_not_finish_queued_inputs() {
    auto state = std::make_shared<Control>();
    state->fail_frame = true;
    auto session = host::make_presented_session(std::make_unique<Fake>(state));
    ReleaseOnExit release{state};
    (void)session->advance_frame();
    {
        std::unique_lock lock(state->mutex);
        require(state->changed.wait_for(lock, 2s, [&] { return state->entered; }), "The failing frame did not start");
        send_key(*session, "discard");
        state->released = true;
        state->changed.notify_all();
    }
    bool forwarded = false;
    try {
        session->finish_pending_inputs();
    } catch (const std::runtime_error& error) {
        forwarded = std::string_view(error.what()) == "synthetic frame failure";
    }
    require(forwarded && state->key.empty(), "Shutdown lost a producer error or replayed queued input after it");
}

void elapsed_time_belongs_to_the_producer() {
    auto state=std::make_shared<Control>();
    state->released=true;
    auto session=host::make_presented_session(std::make_unique<Fake>(state));
    wait_frame(*session);
    wait_frame(*session);
    {
        std::lock_guard lock(state->mutex);
        require(state->clock_samples>=2 && state->clock_starts==1 && state->elapsed>0ns,
                "A running producer must initialize once and receive physical elapsed time");
        require(state->clock_thread==state->frame_thread && state->clock_thread!=std::this_thread::get_id(),
                "The simulation owner must sample its own clock");
    }
    session->reset_frame_elapsed();
    // Consume any pictures already published before the main thread resumed.
    const auto deadline=host::FrameClock::now()+2s;
    while(host::FrameClock::now()<deadline) {
        wait_frame(*session);
        std::lock_guard lock(state->mutex);
        if(state->clock_starts==2)return;
    }
    throw std::runtime_error("Resuming did not reset the clock on the simulation owner");
}
void wall_clock_backpressure() {
    const host::LaunchOptions defaults;
    require(defaults.producer_pacing == host::ProducerPacing::RuntimeInterval, "Default pacing changed");
    auto state = std::make_shared<Control>();
    state->released = true;
    const auto session = host::make_presented_session(std::make_unique<Fake>(state, 5s),
                                                      host::ProducerPacing::WallClockBackpressure);
    // Nominal cadence is deliberately much longer than the test deadline.
    (void)session->advance_frame();
    {
        std::unique_lock lock(state->mutex);
        require(state->changed.wait_for(lock, 1s, [&]{return state->clock_samples == 2;}),
                "Producer did not fill both FIFO slots");
        require(!state->changed.wait_for(lock, 30ms, [&]{return state->clock_samples > 2;}),
                "A full FIFO advanced the simulation");
    }
    require(wait_frame(*session).commit.index == 0, "First queued commit was replaced");
    {
        std::unique_lock lock(state->mutex);
        require(state->changed.wait_for(lock, 1s, [&]{return state->clock_samples == 3;}),
                "Consumer release did not unblock the producer");
        require(state->last_elapsed >= 25ms, "Elapsed time omitted the wait for FIFO space");
    }
    require(wait_frame(*session).commit.index == 1, "Second queued commit was skipped");
    require(wait_frame(*session).commit.index == 2, "Released FIFO lost its next commit");
}
void full_wall_clock_queue_accepts_input() {
    auto state = std::make_shared<Control>();
    state->released = true;
    auto session = host::make_presented_session(std::make_unique<Fake>(state, 5s),
                                               host::ProducerPacing::WallClockBackpressure);
    (void)session->advance_frame();
    {
        std::unique_lock lock(state->mutex);
        require(state->changed.wait_for(lock, 2s, [&] { return state->clock_samples == 2; }),
                "Window did not prepare both frames");
    }
    send_key(*session, "first");
    {
        std::unique_lock lock(state->mutex);
        require(state->changed.wait_for(lock, 2s, [&] { return state->key == "first"; }),
                "Full window queue blocked input until the next display read");
        require(state->input_thread == state->frame_thread && state->clock_samples == 2,
                "Input advanced the clock or moved off the frame producer");
    }
    session->reset_frame_elapsed();
    send_key(*session, "after-resume");
    {
        std::unique_lock lock(state->mutex);
        require(!state->changed.wait_for(lock, 30ms, [&] { return state->key != "first"; }),
                "An input overtook a pending clock reset");
    }
    auto first = wait_frame(*session);
    auto second = wait_frame(*session);
    auto third = wait_frame(*session);
    require(first.commit.index == 0 && first.rgba.front() == 1 &&
            second.commit.index == 1 && second.scene && second.scene->step == 1 &&
            third.commit.index == 2, "Dispatch changed the queue contents or frame order");
    std::lock_guard lock(state->mutex);
    require(state->key == "after-resume" && state->camera_resets == 1 && state->clock_starts == 2,
            "Resume lost the pending key or reset the clock more than once");
}

void empty_wall_clock_session_waits_for_input() {
    auto state = std::make_shared<Control>();
    state->released = true;
    state->wait_for_key = true;
    auto session = host::make_presented_session(std::make_unique<Fake>(state, 5s),
                                                host::ProducerPacing::WallClockBackpressure);
    (void)session->advance_frame();
    {
        std::unique_lock lock(state->mutex);
        require(state->changed.wait_for(lock, 1s, [&]{return state->entered;}), "No first attempt");
        require(!state->changed.wait_for(lock, 30ms, [&]{return state->clock_samples > 1;}),
                "Empty session retried continuously");
    }
    session->key_event({host::KeyEvent::Phase::Down, 1, 0, false, "go", "go"});
    require(wait_frame(*session).commit.index == 0, "Input failed to wake idle producer");
}
void revoked_handler_does_not_receive_a_later_publication(){
    auto state=std::make_shared<Control>();
    auto inner=std::make_unique<Fake>(state);
    require(!inner->supports_frame_ready_notifications(),"a synchronous session opted into notifications by default");
    auto session=host::make_presented_session(std::move(inner));
    ReleaseOnExit release{state};
    require(session->supports_frame_ready_notifications(),"the publisher does not advertise ready notifications");
    const auto calls=std::make_shared<std::atomic<unsigned>>(0);
    session->set_frame_ready_handler([calls]{++*calls;});
    require(!session->advance_frame(),"a blocked publisher fabricated a ready frame");
    {std::unique_lock lock(state->mutex);require(state->changed.wait_for(lock,2s,[&]{return state->entered;}),"publisher never entered its frame");}
    session->set_frame_ready_handler({});
    {std::lock_guard lock(state->mutex);state->released=true;state->changed.notify_all();}
    const auto frame=wait_frame(*session);
    require(frame.commit.index==0,"revoking notifications lost the actual frame");
    session.reset();
    require(calls->load()==0,"a revoked registration received a later publication");
}
struct HostInbox{
    std::mutex mutex;std::condition_variable changed;
    std::vector<std::function<void()>> queued;
    std::thread::id publisher;
    std::atomic<bool> active{true};
};
void queued_ready_notifications_do_not_retain_a_closed_host(){
    auto state=std::make_shared<Control>();
    auto session=host::make_presented_session(std::make_unique<Fake>(state));
    ReleaseOnExit release{state};
    auto inbox=std::make_shared<HostInbox>();
    auto applied=std::make_shared<std::atomic<unsigned>>(0);
    const auto weak=std::weak_ptr<HostInbox>(inbox);
    session->set_frame_ready_handler([weak,applied]{
        if(const auto host=weak.lock()){
            {std::lock_guard lock(host->mutex);host->publisher=std::this_thread::get_id();
                host->queued.push_back([weak,applied]{if(const auto live=weak.lock();live&&live->active.load())++*applied;});}
            host->changed.notify_all();
        }
    });
    require(!session->advance_frame(),"the notifier fabricated an initial frame");
    {std::lock_guard lock(state->mutex);state->released=true;state->changed.notify_all();}
    std::function<void()> live_notification;
    {std::unique_lock lock(inbox->mutex);require(inbox->changed.wait_for(lock,2s,[&]{return inbox->queued.size()>=2;}),"publications did not notify the host");
        require(inbox->publisher!=std::this_thread::get_id(),"ready notification did not run on its publisher");
        live_notification=std::move(inbox->queued.front());inbox->queued.erase(inbox->queued.begin());}
    live_notification();
    require(applied->load()==1,"a live publisher notification was not delivered");
    inbox->active.store(false);
    session->set_frame_ready_handler({});
    // The host still has an unexecuted notification. Joining must not
    // require main-queue work or keep the closed callback target alive.
    session.reset();
    std::vector<std::function<void()>> delayed;
    {std::lock_guard lock(inbox->mutex);delayed.swap(inbox->queued);}
    inbox.reset();
    require(weak.expired(),"queued notification retained the closed host");
    for(auto& notification:delayed)notification();
    require(applied->load()==1,"a late publisher callback reached the closed host");
}
class BrokenOutput final:public std::streambuf{
    int_type overflow(int_type)override{throw std::runtime_error("synthetic diagnostic failure");}
    std::streamsize xsputn(const char*,std::streamsize)override{throw std::runtime_error("synthetic diagnostic failure");}
};
void display_camera_samples_follow_fifo_slots() {
    host::DisplayCameraClock camera;
    const host::FrameClock::time_point began{1s};
    constexpr auto period=16'666'667ns;
    require(!camera.sample(began,period,2),"camera time exists before a display pulse");

    auto pulse=began+2*period;
    camera.observe(pulse);
    const auto first=camera.sample(began,period,2);
    const auto second=camera.sample(began+2ms,period,2);
    require(first&&second&&*first==began-period&&*second==began,
            "two ready pictures did not reserve consecutive sample times");

    // The display has a regular cadence even when worker starts jitter.
    constexpr std::array starts{19ms,39ms,51ms,75ms,90ms,105ms,121ms};
    auto previous=*second;
    for(const auto start:starts){
        pulse+=period;
        camera.observe(pulse);
        const auto sample=camera.sample(began+start,period,2);
        require(sample&&*sample-previous==period,"producer jitter leaked into a ready camera frame");
        require(*sample<=began+start,"camera consumed a sample beyond the input cutoff");
        previous=*sample;
    }

    // One already planned picture can cover the first pulse. Two further
    // missed slots remain elapsed time in the next real FIFO picture.
    pulse+=4*period;
    camera.observe(pulse);
    camera.observe(pulse-period); // a stale notification must never move the clock back
    const auto recovered=camera.sample(pulse-20ms,period,2);
    require(recovered&&*recovered-previous==3*period,"two missed slots disappeared from the sampling clock");

    camera.observe(pulse+period);
    const auto cutoff=*recovered+1ms;
    const auto bounded=camera.sample(cutoff,period,2);
    require(bounded&&*bounded==cutoff,"camera read physical input from the future");

    // Resume uses a new time origin. Neither time spent paused nor a stale
    // pre-pause sampling horizon runs through the first resumed picture.
    camera.reset();
    camera.observe(pulse+500*period);
    const auto resumed=camera.sample(began+9s,period,2);
    require(resumed&&*resumed==began+9s-period,"camera reset retained the stale presentation phase");
    camera.reset();
    const auto no_reserve=camera.sample(began+10s,period,0);
    require(no_reserve&&*no_reserve==began+10s,"zero ready capacity underflowed the sampling lead");
}

void camera_clock_belongs_to_the_default_presented_session() {
    const auto state=std::make_shared<Control>();
    state->released=true;
    const auto period=3ms;
    auto session=host::make_presented_session(std::make_unique<Fake>(state, period));
    const auto began=host::FrameClock::now();
    const auto pulse=began+period;
    session->observe_display_pulse(pulse);
    require(wait_frame(*session).commit.index==0 && wait_frame(*session).commit.index==1,
            "camera clock interrupted the public ready FIFO");
    {
        std::lock_guard lock(state->mutex);
        require(state->camera_sample_count>=2 && state->camera_thread==state->frame_thread &&
                state->camera_thread!=std::this_thread::get_id() &&
                state->first_camera_samples[1]-state->first_camera_samples[0]==period &&
                state->first_camera_samples[0]>=began-period,
                "the public default producer did not pass successive physical camera samples");
    }
    session->reset_frame_elapsed();
    const auto deadline=host::FrameClock::now()+2s;
    while(host::FrameClock::now()<deadline) {
        (void)wait_frame(*session);
        std::lock_guard lock(state->mutex);
        if(state->camera_resets==1&&state->clock_starts==2)return;
    }
    throw std::runtime_error("the public frame owner did not reset its camera clock after resume");
}
void high_dpi_match_geometry() {
    using host::ViewScaleMode;
    const auto fixed = host::fit_match_presentation({3840,2160},{1600,1200},2,ViewScaleMode::Auto);
    require(fixed.viewport==host::Viewport{3840,2160} && fixed.ui_scale==5 &&
            std::abs(fixed.world_zoom/2.4-1.5)<1e-9 && std::abs(fixed.raster_per_backing_pixel-2.4)<1e-9,
            "4K rendering in an 800x600-point Retina window preserves the on-screen world and sidebar sizes");
    const auto unity=host::fit_match_presentation({1600,900},{1600,1200},2,ViewScaleMode::Auto);
    require(unity.ui_scale==2 && unity.world_zoom==1.5 && unity.raster_per_backing_pixel==1,
            "native and supersampled surfaces share a logical presentation");
    const auto retina = host::compute_match_presentation(2560, 1664, 2, ViewScaleMode::Auto);
    require(retina.viewport == host::Viewport{2560, 1664} && retina.ui_scale == 2 &&
            retina.world_zoom == 1.5, "Retina Auto keeps the backing size and two physical pixels per UI point");
    for (const auto mode : {ViewScaleMode::Auto, ViewScaleMode::Wider, ViewScaleMode::ClassicClose}) {
        const auto uhd = host::compute_match_presentation(3840, 2160, 2, mode);
        require(uhd.viewport == host::Viewport{3840, 2160} && uhd.ui_scale == 2,
                "world zoom does not rescale the physical frame or sidebar");
        const auto fitted = host::fit_viewport({0, 0, 3840, 2160}, uhd.viewport);
        require(fitted.width == 3840 && fitted.height == 2160 &&
                host::is_exact_integer_scale(fitted, uhd.viewport), "UHD pixels map one to one to the fitted display");
        const double expected_zoom = mode == ViewScaleMode::Wider ? 1.0 :
            mode == ViewScaleMode::ClassicClose ? 2.0 : 1.5;
        require(uhd.world_zoom == expected_zoom, "UHD uses the selected world zoom");
    }
    const auto native_uhd = host::compute_match_presentation(3840, 2160, 1, ViewScaleMode::Auto);
    require(native_uhd.ui_scale == 1 && native_uhd.world_zoom == 1.5,
            "a 1x UHD display still supports independent world and UI scales");
    const auto classic = host::compute_match_presentation(3840, 2160, 2, ViewScaleMode::Classic43);
    const auto fitted = host::fit_viewport({0, 0, 3840, 2160}, classic.viewport);
    require(classic.viewport == host::Viewport{2880, 2160} && fitted.x == 480 && fitted.y == 0 &&
            fitted.width == 2880 && fitted.height == 2160, "classic 4:3 keeps its aspect and centers at native resolution");

    const auto window = host::compute_match_presentation(2165, 1203, 2, ViewScaleMode::Wider);
    require(window.viewport == host::Viewport{2165, 1203}, "window resize keeps exact physical dimensions");
    const auto ui = host::MatchUiTransform::right_aligned(int(window.viewport.width), window.ui_scale);
    const int left = ui.logical_width(int(window.viewport.width)) - 168;
    const auto edge = ui.physical({double(left), 0});
    require(edge.x == 2165 - 336 && ui.logical_height(int(window.viewport.height)) == 602,
            "odd backing widths keep the sidebar flush with the right edge");
    const auto hit = ui.logical({edge.x + 26.5, edge.y + 14.25});
    require(hit.x == left + 13.25 && hit.y == 7.125 &&
            ui.logical({edge.x - 0.5, edge.y}).x < left,
            "physical pointer uses the same sidebar transform and half-open boundary as painting");
}
void live_drawable_geometry() {
    const auto backing = host::backing_rect({0.25, 0.75, 1601.5, 1255.5});
    require(backing.x == 0 && backing.y == 1 && backing.width == 1602 && backing.height == 1255,
            "Backing geometry rounds both edges to the physical pixel grid");
    require(host::live_raster_viewport({2165, 1203}, host::maximum_live_raster) == host::Viewport{2165, 1203},
            "A live Retina raster keeps odd drawable dimensions exactly");
    require(host::live_raster_viewport({1600, 1200}, {1920, 1080}) == host::Viewport{1440, 1080},
            "The explicit raster ceiling keeps the window aspect when scaling down");
    require(host::live_raster_viewport({800, 600}, {3840, 2160}) == host::Viewport{800, 600},
            "A larger ceiling prevents oversampling small windows");
    require(host::live_raster_viewport({400, 300}, host::maximum_live_raster) == host::Viewport{640, 480},
            "A small drawable scales uniformly to the minimum raster size");
}

void input_and_equal_area_rasters_follow_resize() {
    class ResizingSession final : public host::Session {
    public:
        host::Viewport viewport() const noexcept override { return viewport_; }
        bool fills_window() const noexcept override { return true; }
        host::FrameClock::duration frame_interval() const noexcept override { return 1ms; }
        void set_display_metrics(std::uint32_t width, std::uint32_t height, double) noexcept override {
            viewport_ = {width, height};
        }
        std::optional<host::Frame> advance_frame() override {
            return host::Frame{{index_++, 1, false}, pixels_};
        }
        void pointer_event(host::PointerEvent event) noexcept override {
            if (event.input_viewport.width) pointer = event;
            else unstamped = event;
        }
        void scroll_event(host::ScrollEvent event) noexcept override { scroll = event; }

        host::PointerEvent pointer{}, unstamped{};
        host::ScrollEvent scroll{};
    private:
        host::Viewport viewport_{8, 6};
        std::uint64_t index_ = 0;
        std::array<std::uint8_t, 8 * 6 * 4> pixels_{};
    };

    constexpr host::Viewport old{8, 6}, next{12, 4};
    auto inner = std::make_unique<ResizingSession>();
    const auto* recorded = inner.get();
    auto session = host::make_presented_session(std::move(inner));
    require(session->fills_window(), "The producer exposes the runtime's window-fill preference");
    session->set_display_metrics(next.width, next.height, 2);
    session->pointer_event({host::PointerEvent::Phase::Up, 1, -2, 7.5, 128, 2, old});
    session->pointer_event({host::PointerEvent::Phase::Move, 0, 2, 3});
    session->scroll_event({4, 3, -1, 2, -3, 4, 512, 2, 4, true, false, old});

    std::array<std::uint8_t, 8 * 6 * 4> target{};
    require(!session->advance_frame_into(target, old), "An obsolete target starts the producer without a frame");
    const auto deadline = host::FrameClock::now() + 2s;
    while (session->next_frame_viewport() != next && host::FrameClock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
    }
    require(session->next_frame_viewport() == next, "The resized frame is available for delivery");
    require(!session->advance_frame_into(target, old) && session->viewport() == old,
            "Equal byte counts do not let a resized frame use an obsolete target");
    const auto frame = session->advance_frame_into(target, next);
    require(frame && frame->commit.index == 0 && frame->viewport == next && frame->rgba.data() == target.data(),
            "Retrying with the new target shape delivers the original frame");
    require(recorded->pointer.input_viewport == next && recorded->pointer.x == -3 && recorded->pointer.y == 5 &&
            recorded->pointer.phase == host::PointerEvent::Phase::Up && recorded->pointer.button == 1 &&
            recorded->pointer.modifiers == 128 && recorded->pointer.click_count == 2,
            "Pointer location follows the new raster and preserves drag boundary and click metadata");
    require(recorded->unstamped.input_viewport == host::Viewport{} &&
            recorded->unstamped.x == 2 && recorded->unstamped.y == 3,
            "Viewport-free input retains its source coordinates");
    require(recorded->scroll.input_viewport == next && recorded->scroll.x == 6 && recorded->scroll.y == 2 &&
            recorded->scroll.delta_x == -1 && recorded->scroll.scrolling_delta_y == 4 &&
            recorded->scroll.phase == 2 && recorded->scroll.momentum_phase == 4 && recorded->scroll.precise,
            "Scroll location follows the new raster and the physical scroll data stays intact");
}

void dynamic_viewport_resize_tracks_fifo(){
    class ResizingSession final : public host::Session {
    public:
        host::Viewport viewport() const noexcept override { return vp_; }
        host::FrameClock::duration frame_interval() const noexcept override { return 1ms; }
        bool supports_shared_frames() const noexcept override { return true; }
        void set_display_metrics(std::uint32_t bw, std::uint32_t bh, double) noexcept override {
            if (bw >= 3840 && bh >= 2160) vp_ = {1920, 1080};
        }
        std::optional<host::Frame> advance_frame() override { return std::nullopt; }
        std::optional<host::Frame> advance_frame_into(std::span<std::uint8_t> target) override {
            const std::size_t need = std::size_t(vp_.width) * vp_.height * 4;
            if (target.size() != need) return std::nullopt;
            std::fill(target.begin(), target.end(), static_cast<std::uint8_t>(index_ & 0xff));
            return host::Frame{{index_++, 1, true}, target, {}, nullptr, vp_};
        }
        void pointer_event(host::PointerEvent) noexcept override {}
    private:
        host::Viewport vp_{800, 600};
        std::uint64_t index_ = 0;
    };
    auto session = host::make_presented_session(std::make_unique<ResizingSession>(), host::ProducerPacing::WallClockBackpressure);
    require(session->viewport() == host::Viewport{800, 600}, "initial viewport should be 800x600");
    std::vector<std::uint8_t> buf800(800 * 600 * 4);
    const auto deadline1 = host::FrameClock::now() + 2s;
    std::optional<host::Frame> first;
    while (!first && host::FrameClock::now() < deadline1) {
        first = session->advance_frame_into(buf800);
        if (!first) std::this_thread::sleep_for(1ms);
    }
    require(first.has_value() && first->viewport == host::Viewport{800, 600}, "first frame should deliver at 800x600");
    std::promise<void> reading;
    auto ready = reading.get_future();
    auto reader = std::async(std::launch::async, [&] {
        reading.set_value();
        const auto until = host::FrameClock::now() + 2s;
        while (host::FrameClock::now() < until) {
            const auto value = session->viewport();
            if (value == host::Viewport{1920, 1080}) return true;
            if (value != host::Viewport{800, 600}) return false;
            std::this_thread::yield();
        }
        return false;
    });
    ready.wait();
    session->set_display_metrics(3840, 2160, 2.0);
    const auto deadline2 = host::FrameClock::now() + 2s;
    std::optional<host::Frame> resized;
    std::vector<std::uint8_t> buf;
    while (!resized && host::FrameClock::now() < deadline2) {
        const auto next_vp = session->next_frame_viewport();
        buf.resize(std::size_t(next_vp.width) * next_vp.height * 4);
        auto candidate = session->advance_frame_into(buf);
        if (candidate && candidate->viewport == host::Viewport{1920, 1080}) {
            resized = std::move(candidate);
            break;
        }
        if (!candidate) std::this_thread::sleep_for(1ms);
    }
    require(reader.get(), "concurrent viewport read mixed two framebuffer sizes");
    require(resized.has_value() && session->viewport() == host::Viewport{1920, 1080},
            "presented session should propagate dynamic viewport resize through FIFO");
}
void diagnostic_failure(){
    auto session=host::make_presented_session(std::make_unique<Fake>(std::make_shared<Control>()));
    BrokenOutput broken;
    const auto mask=std::cout.exceptions();auto* original=std::cout.rdbuf(&broken);
    std::cout.exceptions(std::ios::badbit|std::ios::failbit);
    session.reset();
    std::cout.exceptions(std::ios::goodbit);std::cout.clear();std::cout.rdbuf(original);std::cout.exceptions(mask);
}
}
int main(){try{
    high_dpi_match_geometry();live_drawable_geometry();input_and_equal_area_rasters_follow_resize();
    immutable_frames_and_inputs();borrowed_target_frames();producer_error();
    finish_inputs_before_first_frame();finish_inputs_with_full_ready_frames();
    finish_inputs_with_worker_batch_and_retained_frames();failed_producer_does_not_finish_queued_inputs();
    elapsed_time_belongs_to_the_producer();wall_clock_backpressure();full_wall_clock_queue_accepts_input();
    empty_wall_clock_session_waits_for_input();
    display_camera_samples_follow_fifo_slots();camera_clock_belongs_to_the_default_presented_session();
    revoked_handler_does_not_receive_a_later_publication();queued_ready_notifications_do_not_retain_a_closed_host();
    dynamic_viewport_resize_tracks_fifo();diagnostic_failure();
    std::cout<<"MAC_HOST_PRESENTED_SESSION_PASS nonblocking=true immutablePixels=true immutableScene=true inputsOwned=true sequential=true cleanJoin=true borrowedTarget=true cachedTerrain=true forwardedError=true diagnosticNoThrow=true wallFifo=true emptyWait=true inputWake=true readyNotification=true handlerRevoked=true lateHostCallbackSafe=true cameraFifoClock=true pendingInputOrder=true noShutdownFrames=true failureStopsInput=true\n";
    return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
