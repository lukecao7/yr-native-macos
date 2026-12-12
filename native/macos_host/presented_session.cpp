// SPDX-License-Identifier: GPL-3.0-only
#include "presented_session.h"
#include "viewport_geometry.h"
#include "display_camera_clock.h"
#include "rts_3d/scene.h"
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <exception>
#include <functional>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#if defined(__APPLE__)
#include <pthread.h>
#include <pthread/qos.h>
#endif

namespace coastal::macos_host {
namespace host=coastal::macos_host;
namespace {
constexpr std::size_t ready_limit = 2;
enum class ProducerState { Running, FinishingInputs, Stopping };

void configure_producer_qos()noexcept{
#if defined(__APPLE__)
    int before_relative=0,after_relative=0;
    qos_class_t before=QOS_CLASS_UNSPECIFIED,after=QOS_CLASS_UNSPECIFIED;
    const int read_before=pthread_get_qos_class_np(pthread_self(),&before,&before_relative);
    const bool attempted=before!=QOS_CLASS_USER_INTERACTIVE;
    const int result=attempted?pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED,0):0;
    const int read_after=pthread_get_qos_class_np(pthread_self(),&after,&after_relative);
    try{
        std::cout<<"COASTAL_PRODUCER_QOS {\"thread\":\"producer\",\"beforeClass\":"<<unsigned(before)
            <<",\"beforeRelative\":"<<before_relative<<",\"requestedClass\":"<<unsigned(QOS_CLASS_USER_INITIATED)
            <<",\"setAttempted\":"<<(attempted?"true":"false")<<",\"setResult\":"<<result
            <<",\"afterClass\":"<<unsigned(after)<<",\"afterRelative\":"<<after_relative
            <<",\"readBeforeResult\":"<<read_before<<",\"readAfterResult\":"<<read_after<<"}\n";
    }catch(...){}
#endif
}
struct ReadyHandler {
    explicit ReadyHandler(host::Session::FrameReadyHandler callback):callback(std::move(callback)){}
    const host::Session::FrameReadyHandler callback;
    std::atomic<bool> active{true};
};
struct Packet {
    bool software_cursor = false;
    bool control_secondary_click = false;
    host::FrameCommit commit{};
    host::Viewport viewport{};
    std::vector<std::uint8_t> pixels;
    std::optional<coastal::rts::view3d::SceneFrame> scene;
};
constexpr std::uint64_t packed_viewport(host::Viewport viewport) noexcept {
    return (std::uint64_t(viewport.width) << 32) | viewport.height;
}

class PresentedSession final:public host::Session {
public:
    PresentedSession(std::unique_ptr<host::Session> session, ProducerPacing pacing):session_(std::move(session)), pacing_(pacing),
        viewport_(packed_viewport(session_->viewport())),
        interval_(session_->frame_interval()),terrain_(session_->terrain_for_metal()),
        fills_window_(session_->fills_window()),snapshot_files_(session_->supports_snapshot_files()),
        software_cursor_(session_->has_software_cursor()),
        control_secondary_click_(session_->maps_control_left_to_secondary_click()){}
    ~PresentedSession()override{
        stop_producer(false);
        // Diagnostic output must never make destruction terminate the host.
        try{
            std::sort(produce_ns_.begin(),produce_ns_.end());
            const auto percentile=[&](std::size_t percent){return produce_ns_.empty()?std::uint64_t(0):produce_ns_[(produce_ns_.size()*percent+99)/100-1];};
            std::cout<<"COASTAL_PIPELINE {\"produced\":"<<produced_<<",\"delivered\":"<<delivered_<<",\"emptyPolls\":"<<empty_polls_
                <<",\"fullQueueWaits\":"<<full_waits_<<",\"packetAllocations\":"<<pool_.size()<<",\"peakReady\":"<<peak_ready_
                <<",\"production\":{\"samples\":"<<produce_ns_.size()<<",\"p50Ns\":"<<percentile(50)<<",\"p95Ns\":"<<percentile(95)<<",\"p99Ns\":"<<percentile(99)
                <<",\"maxNs\":"<<(produce_ns_.empty()?0:produce_ns_.back())<<"}}\n";
        }catch(...){}
    }
    host::Viewport viewport()const noexcept override{
        const auto packed = viewport_.load(std::memory_order_acquire);
        return {std::uint32_t(packed >> 32), std::uint32_t(packed)};
    }
    host::Viewport next_frame_viewport()const noexcept override{
        std::lock_guard lock(mutex_);
        if(!ready_.empty()&&ready_.front()->viewport.width&&ready_.front()->viewport.height)
            return ready_.front()->viewport;
        return viewport();
    }
    bool fills_window() const noexcept override { return fills_window_; }
    void set_display_metrics(std::uint32_t backing_width,std::uint32_t backing_height,double backing_scale)noexcept override{
        enqueue([backing_width,backing_height,backing_scale](host::Session& s){
            s.set_display_metrics(backing_width,backing_height,backing_scale);
        });
    }
    host::FrameClock::duration frame_interval()const noexcept override{return interval_;}
    bool has_software_cursor()const noexcept override {return software_cursor_.load(std::memory_order_acquire);}
    bool maps_control_left_to_secondary_click()const noexcept override {return control_secondary_click_.load(std::memory_order_acquire);}
    bool supports_shared_frames()const noexcept override{return true;}
    bool supports_frame_ready_notifications()const noexcept override{return true;}
    void set_frame_ready_handler(FrameReadyHandler callback)noexcept override{
        std::shared_ptr<ReadyHandler> retired,notify;
        try{
            auto next=callback?std::make_shared<ReadyHandler>(std::move(callback)):nullptr;
            {
                std::lock_guard lock(mutex_);
                retired=std::move(ready_handler_);
                if(retired)retired->active.store(false,std::memory_order_release);
                if(state_==ProducerState::Running)ready_handler_=std::move(next);
                if(!ready_.empty())notify=ready_handler_;
            }
            // Also signal frames that predate registration; never call host
            // code or destroy its former callback while holding our mutex.
            notify_ready(notify);
        }catch(...){fail(std::current_exception());}
    }
    void set_snapshot_result_handler(SnapshotResultHandler handler) noexcept override {
        enqueue([handler = std::move(handler)](host::Session& session) mutable {
            session.set_snapshot_result_handler(std::move(handler));
        });
    }
    bool supports_snapshot_files() const noexcept override { return snapshot_files_; }
    void set_snapshot_picker_open(bool open) noexcept override {
        enqueue([open](host::Session& session) { session.set_snapshot_picker_open(open); });
    }
    void request_snapshot(SnapshotOperation operation, std::filesystem::path path) noexcept override {
        enqueue([operation, path = std::move(path)](host::Session& session) mutable {
            session.request_snapshot(operation, std::move(path));
        });
    }
    void finish_pending_inputs() override {
        stop_producer(true);
        if (error_) std::rethrow_exception(error_);
    }
    std::shared_ptr<const coastal::rts::view3d::TerrainMesh> terrain_for_metal()override{
        return terrain_;
    }
    void scene_available(bool available)noexcept override{
        enqueue([available](host::Session& s){s.scene_available(available);});
    }
    std::optional<host::Frame> advance_frame()override{return take({});}
    std::optional<host::Frame> advance_frame_into(std::span<std::uint8_t> target)override{return take(target);}
    std::optional<host::Frame> advance_frame_into(std::span<std::uint8_t> target, host::Viewport viewport) override {
        return take(target, viewport);
    }
    void pointer_event(host::PointerEvent event) noexcept override {
        enqueue([this, event](host::Session& session) mutable {
            sync_input_coordinates(event, session);
            session.pointer_event(event);
            control_secondary_click_.store(session.maps_control_left_to_secondary_click(), std::memory_order_release);
        });
    }
    void scroll_event(host::ScrollEvent event) noexcept override {
        enqueue([event](host::Session& session) mutable {
            sync_input_coordinates(event, session);
            session.scroll_event(event);
        });
    }
    void key_event(host::KeyEvent e)noexcept override{
        try{
            const std::string characters(e.characters),plain(e.characters_ignoring_modifiers);
            enqueue([this,e,characters,plain](host::Session& s)mutable{e.characters=characters;e.characters_ignoring_modifiers=plain;s.key_event(e);control_secondary_click_.store(s.maps_control_left_to_secondary_click(),std::memory_order_release);});
        }catch(...){fail(std::current_exception());}
    }
    void input_focus_lost()noexcept override{enqueue([this](host::Session& s){s.input_focus_lost();control_secondary_click_.store(s.maps_control_left_to_secondary_click(),std::memory_order_release);});}
    void reset_frame_elapsed() noexcept override {
        std::lock_guard lock(mutex_);
        reset_clock_ = true;
    }
    void observe_display_pulse(host::FrameClock::time_point pulse) noexcept override {
        std::lock_guard lock(mutex_);
        camera_clock_.observe(pulse);
    }
private:
    template<class Event>
    static void sync_input_coordinates(Event& event, const host::Session& session) noexcept {
        if (!event.input_viewport.width || !event.input_viewport.height || !session.fills_window()) return;
        const auto viewport = session.viewport();
        const auto point = host::remap_viewport_point({event.x, event.y}, event.input_viewport, viewport);
        event.x = point.x;
        event.y = point.y;
        event.input_viewport = viewport;
    }

    void notify_ready(const std::shared_ptr<ReadyHandler>& handler)noexcept{
        if(!handler||!handler->active.load(std::memory_order_acquire))return;
        try{handler->callback();}catch(...){fail(std::current_exception());}
    }
    void stop_producer(bool finish_inputs) {
        set_frame_ready_handler({});
        {
            std::lock_guard lock(mutex_);
            if (finish_inputs && state_ == ProducerState::Running) {
                state_ = ProducerState::FinishingInputs;
                if (!producer_.joinable() && !inputs_.empty())
                    producer_ = std::thread([this] { produce(); });
            } else {
                state_ = ProducerState::Stopping;
            }
        }
        condition_.notify_all();
        if (producer_.joinable()) producer_.join();
    }

    void fail(std::exception_ptr error)noexcept{
        {
            std::lock_guard lock(mutex_);
            if (!error_) error_ = error;
            state_ = ProducerState::Stopping;
        }
        condition_.notify_all();
    }
    template<class F>void enqueue(F event)noexcept{
        try {
            {
                std::lock_guard lock(mutex_);
                if (state_ != ProducerState::Running) return;
                inputs_.emplace_back(std::move(event));
            }
            condition_.notify_all();
        } catch (...) { fail(std::current_exception()); }
    }
    std::optional<host::Frame> take(std::span<std::uint8_t> target, host::Viewport viewport = {}){
        std::shared_ptr<Packet> packet;
        {
            std::lock_guard lock(mutex_);
            if(error_)std::rethrow_exception(error_);
            if (state_ != ProducerState::Running) return std::nullopt;
            if(!producer_.joinable())producer_=std::thread([this]{produce();});
            if(ready_.empty()){++empty_polls_;return std::nullopt;}
            const auto& front = ready_.front();
            if (viewport.width && viewport.height && front->viewport != viewport) return std::nullopt;
            if(!front->scene&&!front->pixels.empty()&&!target.empty()&&target.size()!=front->pixels.size()){
                return std::nullopt;
            }
            packet=std::move(ready_.front());ready_.pop_front();
            if(packet->viewport.width&&packet->viewport.height){
                viewport_.store(packed_viewport(packet->viewport),std::memory_order_release);
            }
            software_cursor_.store(packet->software_cursor,std::memory_order_release);
            control_secondary_click_.store(packet->control_secondary_click,std::memory_order_release);
            ++delivered_;
        }
        condition_.notify_all();
        std::span<const std::uint8_t> pixels=packet->scene?std::span<const std::uint8_t>{}:std::span<const std::uint8_t>{packet->pixels};
        if(!pixels.empty()&&!target.empty()){
            std::copy(pixels.begin(),pixels.end(),target.begin());pixels=target;
            // The host owns and recycles this borrowed target. The packet owns
            // only its source copy, so it cannot promise target immutability.
            return host::Frame{packet->commit,pixels,{},nullptr,packet->viewport};
        }
        return host::Frame{packet->commit,pixels,packet,packet->scene?&*packet->scene:nullptr,packet->viewport};
    }
    void produce()noexcept{
        try{
            configure_producer_qos();
            auto due=host::FrameClock::now();
            FrameElapsedTime clock;
            const auto stop_rendering = [&] { return state_ != ProducerState::Running; };
            for(;;){
                std::deque<std::function<void(host::Session&)>> inputs;
                std::optional<host::FrameClock::time_point> camera_sample;
                bool reset_elapsed = false;
                bool final_input_batch = false;
                bool input_only = false;
                {
                    std::unique_lock lock(mutex_);
                    if(ready_.size()>=ready_limit)++full_waits_;
                    condition_.wait(lock, [&] {
                        // Preserve the resume boundary. A pending reset precedes
                        // both input dispatch and sampling the next frame.
                        return stop_rendering() || ready_.size() < ready_limit ||
                            (pacing_ == ProducerPacing::WallClockBackpressure &&
                             !reset_clock_ && !inputs_.empty());
                    });
                    if (!stop_rendering() && pacing_ == ProducerPacing::RuntimeInterval)
                        condition_.wait_until(lock, due, stop_rendering);
                    if (state_ == ProducerState::Stopping) return;
                    inputs.swap(inputs_);
                    final_input_batch = state_ == ProducerState::FinishingInputs;
                    input_only = ready_.size() >= ready_limit;
                    if (!final_input_batch && !input_only) {
                        reset_elapsed = std::exchange(reset_clock_, false);
                        if (reset_elapsed) camera_clock_.reset();
                        camera_sample = camera_clock_.sample(host::FrameClock::now(), interval_, ready_limit);
                    }
                }
                const auto began=host::FrameClock::now();
                if (reset_elapsed) {
                    clock.reset();
                    session_->reset_frame_elapsed();
                }
                for(auto& event:inputs)event(*session_);
                if (final_input_batch) return;
                // The producer owns input even while the display holds both
                // frames. Only a free slot may advance the simulation clock.
                if (input_only) continue;
                const auto current_viewport=session_->viewport();
                const std::size_t frame_bytes=std::size_t(current_viewport.width)*current_viewport.height*4;
                std::shared_ptr<Packet> packet;
                while(!packet){
                    for(const auto& cached:pool_)if(cached.use_count()==1){packet=cached;break;}
                    if(!packet&&pool_.size()<4){packet=std::make_shared<Packet>();pool_.push_back(packet);}
                    if (!packet) {
                        std::unique_lock lock(mutex_);
                        if (stop_rendering()) break;
                        condition_.wait_for(lock, std::chrono::milliseconds(1));
                    }
                }
                {
                    std::lock_guard lock(mutex_);
                    // A shutdown can arrive while the private input batch is
                    // executing or while the host holds all available packets.
                    // Let the next iteration collect any later queued inputs.
                    if (stop_rendering()) continue;
                }
                if(packet->pixels.size()!=frame_bytes)packet->pixels.resize(frame_bytes);
                // The producer owns simulation and can run ahead of the UI.
                // Sampling here includes waits for both cadence and storage.
                session_->set_frame_elapsed(clock.sample());
                if (camera_sample) session_->set_camera_sample_time(*camera_sample);
                auto frame=session_->supports_shared_frames()?session_->advance_frame_into(packet->pixels):session_->advance_frame();
                if(frame){
                    const auto produced_viewport=frame->viewport.width&&frame->viewport.height?frame->viewport:session_->viewport();
                    packet->software_cursor=session_->has_software_cursor();
                    packet->control_secondary_click=session_->maps_control_left_to_secondary_click();
                    control_secondary_click_.store(packet->control_secondary_click,std::memory_order_release);
                    packet->commit=frame->commit;
                    packet->viewport=produced_viewport;
                    if(frame->scene)packet->scene=*frame->scene;
                    else {packet->scene.reset();if(frame->rgba.data()!=packet->pixels.data())packet->pixels.assign(frame->rgba.begin(),frame->rgba.end());}
                    const auto elapsed=std::chrono::duration_cast<std::chrono::nanoseconds>(host::FrameClock::now()-began).count();
                    if(produce_ns_.size()<65536)produce_ns_.push_back(elapsed);
                    ++produced_;
                    std::shared_ptr<ReadyHandler> notify;
                    {
                        std::lock_guard lock(mutex_);if(stop_rendering())continue;
                        ready_.push_back(std::move(packet));peak_ready_=std::max(peak_ready_,ready_.size());
                        notify=ready_handler_;
                    }
                    notify_ready(notify);
                } else if (pacing_ == ProducerPacing::WallClockBackpressure) {
                    // An empty frame leaves no FIFO entry for the host to release.
                    // Sleep until input, shutdown, or the runtime's next retry.
                    std::unique_lock lock(mutex_);
                    condition_.wait_for(lock, interval_, [&]{return stop_rendering() || !inputs_.empty();});
                }
                if (pacing_ == ProducerPacing::RuntimeInterval) {
                    due += interval_;
                    if (due < host::FrameClock::now() - interval_) due = host::FrameClock::now();
                }
            }
        }catch(...){fail(std::current_exception());}
    }
    std::unique_ptr<host::Session> session_;
    const ProducerPacing pacing_;
    std::atomic<std::uint64_t> viewport_;
    host::FrameClock::duration interval_;
    const std::shared_ptr<const coastal::rts::view3d::TerrainMesh> terrain_;
    const bool fills_window_;
    const bool snapshot_files_;
    std::atomic<bool> software_cursor_;
    std::atomic<bool> control_secondary_click_;
    bool reset_clock_ = false; // Protected by mutex_ together with inputs_.
    DisplayCameraClock camera_clock_;
    mutable std::mutex mutex_;
    std::condition_variable condition_;
    std::deque<std::function<void(host::Session&)>> inputs_;
    std::deque<std::shared_ptr<Packet>> ready_;
    std::vector<std::shared_ptr<Packet>> pool_;
    std::vector<std::uint64_t> produce_ns_;
    std::uint64_t produced_=0,delivered_=0,empty_polls_=0,full_waits_=0;
    std::size_t peak_ready_=0;
    std::thread producer_;
    std::exception_ptr error_;
    std::shared_ptr<ReadyHandler> ready_handler_;
    ProducerState state_ = ProducerState::Running;
};
}
std::unique_ptr<host::Session> make_presented_session(std::unique_ptr<host::Session> session){
    return make_presented_session(std::move(session), ProducerPacing::RuntimeInterval);
}
std::unique_ptr<host::Session> make_presented_session(std::unique_ptr<host::Session> session, ProducerPacing pacing){
    return session?std::make_unique<PresentedSession>(std::move(session), pacing):nullptr;
}
}
