// SPDX-License-Identifier: GPL-3.0-only
#import "metal_presenter.h"
#import "metal_scene.h"
#include "display_confirmation.h"
#include "presented_trace.h"
#include "presented_frame_bursts.h"
#include "viewport_geometry.h"

#ifdef COASTAL_FIXTURE_REPLAY
#include "fixture_input_probe.h"
#include <cstdio>
#endif

#import <CoreGraphics/CoreGraphics.h>
#import <Metal/Metal.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <mutex>
#include <new>
#include <stdexcept>
#include <vector>

namespace host = coastal::macos_host;

namespace {

constexpr MTLPixelFormat source_format = MTLPixelFormatRGBA8Unorm;
constexpr MTLPixelFormat drawable_format = MTLPixelFormatBGRA8Unorm;
constexpr std::size_t buffer_count = 3;
// Covers a complete five-minute 60 Hz endurance check with a fixed memory bound.
constexpr std::size_t presentation_samples = host::presentation_history_capacity;
constexpr std::uint32_t max_texture_dimension = 16384;

constexpr char shader_source[] = R"metal(
#include <metal_stdlib>
using namespace metal;

struct Vertex {
    float4 position [[position]];
    float2 uv;
};

vertex Vertex coastal_frame_vertex(uint index [[vertex_id]]) {
    const float2 corners[3] = {{0, 0}, {2, 0}, {0, 2}};
    float2 uv = corners[index];
    return {float4(uv * float2(2, -2) + float2(-1, 1), 0, 1), uv};
}

fragment half4 coastal_frame_fragment(Vertex input [[stage_in]],
                                      texture2d<half> frame [[texture(0)]],
                                      sampler lookup [[sampler(0)]]) {
    return half4(frame.sample(lookup, input.uv).rgb, half(1));
}
)metal";

id<MTLRenderPipelineState> make_pipeline(id<MTLDevice> device) {
    NSString* source = [NSString stringWithUTF8String:shader_source];
    NSError* error = nil;
    id<MTLLibrary> library = [device newLibraryWithSource:source options:nil error:&error];
    if (!library) {
        NSLog(@"Coastal Mac Host: Metal frame shader failed: %@", error.localizedDescription);
        return nil;
    }

    MTLRenderPipelineDescriptor* desc = [[MTLRenderPipelineDescriptor alloc] init];
    desc.vertexFunction = [library newFunctionWithName:@"coastal_frame_vertex"];
    desc.fragmentFunction = [library newFunctionWithName:@"coastal_frame_fragment"];
    desc.colorAttachments[0].pixelFormat = drawable_format;
    id<MTLRenderPipelineState> pipeline = [device newRenderPipelineStateWithDescriptor:desc error:&error];
    if (!pipeline) NSLog(@"Coastal Mac Host: Metal pipeline creation failed: %@", error.localizedDescription);
    return pipeline;
}

id<MTLSamplerState> make_frame_sampler(id<MTLDevice> device, MTLSamplerMinMagFilter filter) {
    MTLSamplerDescriptor* desc = [[MTLSamplerDescriptor alloc] init];
    desc.minFilter = filter;
    desc.magFilter = filter;
    desc.sAddressMode = MTLSamplerAddressModeClampToEdge;
    desc.tAddressMode = MTLSamplerAddressModeClampToEdge;
    return [device newSamplerStateWithDescriptor:desc];
}

struct FrameBuffer {
    id<MTLBuffer> pixels = nil;
    id<MTLTexture> texture = nil;
    id<MTLCommandBuffer> submission = nil;
    std::shared_ptr<const std::uint8_t> capture_source;
    std::shared_ptr<host::PresentedFrameBursts::Sample> readback;
    bool uses_texture_upload = false;
};

bool allocate_frame_pixels(id<MTLDevice> device, MTLTextureDescriptor* desc,
                           NSUInteger row_bytes, bool capture, FrameBuffer& frame) {
    const NSUInteger alignment = [device minimumLinearTextureAlignmentForPixelFormat:source_format];
    if (!alignment || desc.height > device.maxBufferLength / row_bytes) return false;
    frame.pixels = [device newBufferWithLength:row_bytes * desc.height options:MTLResourceStorageModeShared];
    if (!frame.pixels) return false;
    frame.uses_texture_upload = row_bytes % alignment != 0;
    if (frame.uses_texture_upload) {
        // Keep the CPU raster tightly packed even when Metal requires wider linear rows.
        frame.texture = [device newTextureWithDescriptor:desc];
    } else {
        frame.texture = [frame.pixels newTextureWithDescriptor:desc offset:0 bytesPerRow:row_bytes];
    }
    if (!frame.texture) return false;
    if (capture) {
        // Resizing replaces the slots. A queued copy retains its old Metal buffer.
        try {
            frame.capture_source = {static_cast<const std::uint8_t*>(frame.pixels.contents),
                                    [pixels = frame.pixels](const std::uint8_t*) { (void)pixels; }};
        } catch (const std::bad_alloc&) {
            // A capture without a source owner counts as missed.
        }
    }
    return true;
}

bool retire_submissions(std::array<FrameBuffer, buffer_count>& buffers) {
    for (auto& buffer : buffers) {
        if (!buffer.submission) continue;
        const auto status = buffer.submission.status;
        if (status == MTLCommandBufferStatusError) return false;
        if (status == MTLCommandBufferStatusCompleted) buffer.submission = nil;
    }
    return true;
}

using host::PresentedFrame;

std::optional<host::Percentiles> summarize_intervals(std::vector<std::chrono::nanoseconds>& values) {
    if (values.empty()) return std::nullopt;
    std::sort(values.begin(), values.end());
    const auto count = values.size();
    const auto nearest_rank = [&](std::size_t percentile) {
        return values[(count * percentile + 99) / 100 - 1];
    };
    return host::Percentiles{count, nearest_rank(50), nearest_rank(95), nearest_rank(99)};
}

// Callbacks retain this history independently of the window and presenter.
class PresentationHistory {
    struct DrawableHistory {
        std::vector<host::DrawableTraceRow> rows;
        std::uint64_t count = 0;
    };

public:
    void record_work(std::size_t kind, host::FrameClock::time_point started) {
        const auto elapsed=std::chrono::duration_cast<std::chrono::nanoseconds>(host::FrameClock::now()-started);
        const std::lock_guard lock(mutex_);
        work_[kind][work_count_[kind]++ % presentation_samples]=elapsed;
    }
    void enable_drawable_trace() {
        drawables_ = std::make_unique<DrawableHistory>();
        drawables_->rows.reserve(presentation_samples);
    }
    bool enable_times_only_trace(std::size_t capacity) noexcept { return trace_times_.enable(capacity); }

    std::uint64_t trace_drawable(std::uint64_t commit, std::uint64_t drawable_id) {
        const std::lock_guard lock(mutex_);
        const auto ordinal = drawables_->count++;
        const auto slot = ordinal % presentation_samples;
        auto& rows = drawables_->rows;
        if (slot == rows.size()) rows.emplace_back();
        rows[slot] = {commit, drawable_id};
        return ordinal;
    }

    template<class Update>
    void update_drawable(std::uint64_t ordinal, Update update) {
        const std::lock_guard lock(mutex_);
        if (auto* row = retained_drawable(ordinal)) update(*row);
    }

    void record(CFTimeInterval displayed_at, bool scene, host::FrameCommit commit,
                std::optional<std::uint64_t> observation, CFTimeInterval callback_time) {
        const std::lock_guard lock(mutex_);
        if (observation) {
            if (auto* row = retained_drawable(*observation)) {
                row->presented_at = displayed_at;
                row->presented_callback = callback_time;
            }
        }
        if (!clock_.record(displayed_at)) return;
        const auto index = clock_.valid_count() - 1;
        times_[index % times_.size()] = {displayed_at, scene};
        trace_times_.record(displayed_at);
        if (scene) ++scene_count_;
        if (commit.full_original_frame) {
            ++original_count_;
            if (displayed_at > last_original_time_) {
                last_original_time_ = displayed_at;
                last_original_objects_ = commit.active_objects;
            }
        }
    }

    std::optional<host::PresentedDrawableObservation> presented_drawable_submitted_after(double host_time) {
        const std::lock_guard lock(mutex_);
        if (!drawables_) return std::nullopt;
        const auto end = drawables_->count;
        const auto first = end - drawables_->rows.size();
        for (auto index = end; index > first;) {
            const auto& row = drawables_->rows[--index % presentation_samples];
            if (row.request_begin <= host_time) break;
            if (row.gpu_completed && row.presented_at >= row.commit_begin &&
                row.presented_callback >= row.presented_at) return host::PresentedDrawableObservation{index, row};
        }
        return std::nullopt;
    }

    host::MetalMetrics metrics(const std::string& trace_path, std::uint64_t submitted_frames) {
        host::MetalMetrics result;
        host::DisplayClock clock;
        std::vector<PresentedFrame> times;
        std::array<std::vector<std::chrono::nanoseconds>,2> work;
        host::PresentedTimesRing trace_times;
        std::vector<host::DrawableTraceRow> drawables;
        std::uint64_t total_drawables = 0;
        {
            const std::lock_guard lock(mutex_);
            clock = clock_;
            if (!trace_path.empty()) {
                // Detach the final time series without copying or holding the
                // lock during serialization. Late callbacks still update metrics.
                trace_times = std::move(trace_times_);
                if (drawables_) {
                    drawables = drawables_->rows;
                    total_drawables = drawables_->count;
                }
            }
            result.displayed_frames = clock.valid_count();
            result.displayed_original_frames = original_count_;
            result.last_original_active_objects = last_original_objects_;
            result.displayed_scene_frames = scene_count_;
            const auto size = std::min<std::uint64_t>(clock.valid_count(), times_.size());
            times.assign(times_.begin(), times_.begin() + size);
            for(std::size_t kind=0;kind<work.size();++kind){
                const auto count=std::min<std::uint64_t>(work_count_[kind],presentation_samples);
                work[kind].assign(work_[kind].begin(),work_[kind].begin()+count);
            }
        }
        result.drawable_acquire=summarize_intervals(work[0]);
        result.encode_submit=summarize_intervals(work[1]);
        // Export keeps callback order from this snapshot. Only an explicitly
        // requested exit trace needs the extra bounded copy before sorting.
        const bool export_drawables = !trace_path.empty() && !trace_times.enabled();
        const auto trace_ring = export_drawables ? times : std::vector<PresentedFrame>{};
        // Callback delivery order can differ from the actual display order.
        std::sort(times.begin(), times.end(), [](const PresentedFrame& a, const PresentedFrame& b) {
            return a.time < b.time;
        });
        result.display_clock = clock.summarize_sorted(times);
        bool trace_written = true;
        if (trace_times.enabled()) {
            trace_written = host::write_presented_times(trace_path.c_str(), trace_times,
                                                        result.display_clock, submitted_frames);
        } else if (export_drawables) {
            trace_written = host::write_presented_trace(trace_path.c_str(), trace_ring,
                                                        result.display_clock, drawables, total_drawables);
        }
        if (!trace_written) {
            NSLog(@"Could not create presentation trace. Choose a new absolute path in an existing directory.");
        }
        if (times.size() < 2) return result;
        std::vector<std::chrono::nanoseconds> intervals;
        std::vector<std::chrono::nanoseconds> scene_intervals;
        intervals.reserve(times.size() - 1);
        for (std::size_t i = 1; i < times.size(); ++i) {
            const auto& before = times[i - 1];
            const auto& after = times[i];
            const auto interval = std::chrono::nanoseconds(std::llround((after.time - before.time) * 1'000'000'000));
            intervals.push_back(interval);
            if (before.scene != after.scene) {
                ++result.mode_switches;
                result.max_switch_interval = std::max(result.max_switch_interval, interval);
            } else if (after.scene) {
                scene_intervals.push_back(interval);
            }
        }
        result.display_interval = summarize_intervals(intervals);
        result.scene_interval = summarize_intervals(scene_intervals);
        return result;
    }

private:
    // Callers hold mutex_ while reading the retained interval and the row.
    host::DrawableTraceRow* retained_drawable(std::uint64_t ordinal) noexcept {
        const auto count = drawables_->count;
        auto& rows = drawables_->rows;
        if (ordinal < count - rows.size() || ordinal >= count) return nullptr;
        return &rows[ordinal % presentation_samples];
    }

    std::mutex mutex_;
    std::array<PresentedFrame, presentation_samples> times_{};
    host::PresentedTimesRing trace_times_;
    std::unique_ptr<DrawableHistory> drawables_;
    host::DisplayClock clock_;
    std::uint64_t original_count_ = 0;
    CFTimeInterval last_original_time_ = 0;
    std::optional<std::uint64_t> last_original_objects_;
    std::uint64_t scene_count_ = 0;
    std::array<std::array<std::chrono::nanoseconds,presentation_samples>,2> work_{};
    std::array<std::uint64_t,2> work_count_{};
};

}  // namespace

@implementation CoastalMetalPresenter {
    CAMetalLayer* _layer;
    id<MTLCommandQueue> _queue;
    id<MTLRenderPipelineState> _pipeline;
    id<MTLSamplerState> _nearestSampler, _linearSampler;
    CoastalMetalScene* _scene;
    std::array<FrameBuffer, buffer_count> _buffers;
    std::shared_ptr<PresentationHistory> _history;
    std::unique_ptr<host::PresentedFrameBursts> _frameBursts;
    std::shared_ptr<host::DisplayConfirmation> _pendingDisplay;
    host::Viewport _viewport;
    std::size_t _byteCount;
    std::size_t _nextBuffer;
    std::size_t _writingBuffer;
    std::uint64_t _submittedFrames;
    std::uint64_t _submittedOriginalFrames;
    BOOL _finished;
    BOOL _traceDrawables;
    std::string _presentedTracePath;
#ifdef COASTAL_FIXTURE_REPLAY
    unsigned _fixtureDrawableLimit;
#endif
}

- (instancetype)initWithViewport:(host::Viewport)viewport {
    if (!(self = [super init])) return nil;
    if (@available(macOS 10.15.4, *)) {
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        if (!device || !device.hasUnifiedMemory || viewport.width == 0 || viewport.height == 0 ||
            viewport.width > max_texture_dimension || viewport.height > max_texture_dimension) {
            return nil;
        }

        const NSUInteger row_bytes = NSUInteger(viewport.width) * 4;
        _viewport = viewport;
        _byteCount = row_bytes * viewport.height;
        _queue = [device newCommandQueueWithMaxCommandBufferCount:buffer_count];
        _pipeline = make_pipeline(device);
        _nearestSampler = make_frame_sampler(device, MTLSamplerMinMagFilterNearest);
        _linearSampler = make_frame_sampler(device, MTLSamplerMinMagFilterLinear);
        if (!_queue || !_pipeline || !_nearestSampler || !_linearSampler) return nil;

        MTLTextureDescriptor* texture_desc =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:source_format
                                                               width:viewport.width
                                                              height:viewport.height
                                                           mipmapped:NO];
        texture_desc.storageMode = MTLStorageModeShared;
        texture_desc.usage = MTLTextureUsageShaderRead;
        const auto* capture_directory = host::FrameBurstGate::output_directory();
        for (auto& buffer : _buffers) {
            if (!allocate_frame_pixels(device, texture_desc, row_bytes, capture_directory != nullptr, buffer)) {
                NSLog(@"Coastal Mac Host: Metal shared frame allocation failed.");
                return nil;
            }
        }

        _layer = [CAMetalLayer layer];
        _layer.device = device;
        _layer.pixelFormat = drawable_format;
        _layer.framebufferOnly = YES;
#ifdef COASTAL_FIXTURE_REPLAY
        _fixtureDrawableLimit = host::fixture_input::maximum_drawables();
        _layer.maximumDrawableCount = _fixtureDrawableLimit ? _fixtureDrawableLimit : buffer_count;
        if (_fixtureDrawableLimit) {
            const auto adopted = _layer.maximumDrawableCount;
            std::fprintf(stdout, "FIXTURE_DRAWABLE_CONFIG %u %lu %zu %zu %llu %d %d\n", _fixtureDrawableLimit,
                         static_cast<unsigned long>(adopted), _buffers.size(), buffer_count,
                         static_cast<unsigned long long>(device.registryID),
                         _layer.displaySyncEnabled != NO, _layer.presentsWithTransaction != NO);
            std::fflush(stdout);
            if (adopted != _fixtureDrawableLimit) throw std::runtime_error("Metal drawable count differs from requested");
        }
#else
        _layer.maximumDrawableCount = buffer_count;
#endif
        _layer.drawableSize = CGSizeMake(viewport.width, viewport.height);
        // Frame bytes are already sRGB encoded. Both texture formats are plain
        // unorm so Metal preserves the values and Core Animation matches colors.
        CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        if (!space) return nil;
        _layer.colorspace = space;
        CGColorSpaceRelease(space);
        _history = std::make_shared<PresentationHistory>();
        if (capture_directory)
            _frameBursts = std::make_unique<host::PresentedFrameBursts>(capture_directory);
        if (const char* path = std::getenv("COASTAL_PRESENTED_TRACE"); path && path[0] == '/') {
            if (host::presented_times_only_requested(std::getenv("COASTAL_PRESENTED_TRACE_TIMES_ONLY"))) {
                const auto capacity = host::parse_presented_times_capacity(
                    std::getenv("COASTAL_PRESENTED_TRACE_CAPACITY"));
                if (_history->enable_times_only_trace(capacity)) _presentedTracePath = path;
                else NSLog(@"Could not allocate the requested presentation timestamp buffer.");
            } else {
                _presentedTracePath = path;
                _history->enable_drawable_trace();
                _traceDrawables = YES;
            }
        }
        return self;
    }
    return nil;
}

- (CAMetalLayer*)layer { return _layer; }
- (host::Viewport)viewport { return _viewport; }

- (BOOL)resizeViewport:(host::Viewport)viewport {
    if (_finished || !_layer || !_layer.device) return NO;
    if (viewport == _viewport) return YES;
    if (viewport.width == 0 || viewport.height == 0 ||
        viewport.width > max_texture_dimension || viewport.height > max_texture_dimension) {
        return NO;
    }
    id<MTLDevice> device = _layer.device;
    const NSUInteger row_bytes = NSUInteger(viewport.width) * 4;
    for (auto& buffer : _buffers) {
        if (buffer.submission) {
            [buffer.submission waitUntilCompleted];
            if (buffer.submission.status == MTLCommandBufferStatusError) {
                throw std::runtime_error("Metal frame execution failed.");
            }
            buffer.submission = nil;
        }
    }
    const std::size_t new_bytes = row_bytes * viewport.height;
    MTLTextureDescriptor* texture_desc =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:source_format
                                                           width:viewport.width
                                                          height:viewport.height
                                                       mipmapped:NO];
    texture_desc.storageMode = MTLStorageModeShared;
    texture_desc.usage = MTLTextureUsageShaderRead;
    std::array<FrameBuffer, buffer_count> replacement{};
    for (auto& buffer : replacement) {
        if (!allocate_frame_pixels(device, texture_desc, row_bytes, _frameBursts != nullptr, buffer)) return NO;
    }
    _buffers = std::move(replacement);
    _viewport = viewport;
    _byteCount = new_bytes;
    _nextBuffer = 0;
    _writingBuffer = 0;
    return YES;
}

- (void)setDrawableViewport:(host::Viewport)viewport {
    if (_finished || !_layer || !viewport.width || !viewport.height) return;
    const auto size = CGSizeMake(viewport.width, viewport.height);
    if (!CGSizeEqualToSize(_layer.drawableSize, size)) _layer.drawableSize = size;
}

- (std::span<std::uint8_t>)writablePixels {
    if (_finished || _pendingDisplay) return {};

    if (!retire_submissions(_buffers)) throw std::runtime_error("Metal frame execution failed.");

    for (std::size_t offset = 0; offset < buffer_count; ++offset) {
        const auto index = (_nextBuffer + offset) % buffer_count;
        auto& buffer = _buffers[index];
        if (buffer.submission || (buffer.readback && buffer.readback->copying())) continue;
        buffer.readback.reset();
        _writingBuffer = index;
        return {static_cast<std::uint8_t*>(buffer.pixels.contents), _byteCount};
    }
    return {};
}

- (BOOL)enableScene:(const std::shared_ptr<const coastal::rts::view3d::TerrainMesh>&)terrain {
    auto* renderer = [[CoastalMetalScene alloc] initWithDevice:_layer.device pixelFormat:_layer.pixelFormat];
    if (!renderer || ![renderer prepareTerrain:terrain]) return NO;
    _scene = renderer;
    return YES;
}

- (host::FramePresentation)presentFrame:(const host::Frame&)frame {
    if (_finished || !retire_submissions(_buffers)) return host::FramePresentation::Invalid;
    auto& buffer = _buffers[_writingBuffer];
    if (_pendingDisplay) {
        // An unavailable frame stays in FrameDelivery with the same RGBA slot.
        switch (_pendingDisplay->poll(frame.commit.index, buffer.submission == nil)) {
        case host::DisplayConfirmation::Poll::Waiting:
            return host::FramePresentation::Unavailable;
        case host::DisplayConfirmation::Poll::Displayed:
            _pendingDisplay.reset();
            return host::FramePresentation::Presented;
        case host::DisplayConfirmation::Poll::Retry:
            _pendingDisplay.reset();
            break;
        case host::DisplayConfirmation::Poll::WrongFrame:
            return host::FramePresentation::Invalid;
        }
    }

    const bool scene = frame.scene != nullptr;
    if (!scene && (frame.rgba.data() != buffer.pixels.contents || frame.rgba.size() != _byteCount)) return host::FramePresentation::Invalid;
    // Finish CPU simulation/raster work before reserving a scarce display
    // surface. The independent shared pixel slot needs no drawable.
    const auto acquire_started=host::FrameClock::now();
    id<CAMetalDrawable> drawable = [_layer nextDrawable];
    _history->record_work(0,acquire_started);
    const auto size = _layer.drawableSize;
    if (!drawable || drawable.texture.width != size.width || drawable.texture.height != size.height)
        return host::FramePresentation::Unavailable;
    const auto started=host::FrameClock::now();

    id<MTLCommandBuffer> command = [_queue commandBuffer];
    if (!command) return host::FramePresentation::Invalid;
    if (scene) {
        if (!_scene || ![_scene encodeScene:*frame.scene target:drawable.texture command:command slot:_writingBuffer]) {
            return host::FramePresentation::Invalid;
        }
    } else {
        if (buffer.uses_texture_upload) {
            [buffer.texture replaceRegion:MTLRegionMake2D(0, 0, _viewport.width, _viewport.height)
                              mipmapLevel:0 withBytes:frame.rgba.data() bytesPerRow:NSUInteger(_viewport.width) * 4];
        }
        MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
        auto* color = pass.colorAttachments[0];
        color.texture = drawable.texture;
        color.loadAction = MTLLoadActionDontCare;
        color.storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> encoder = [command renderCommandEncoderWithDescriptor:pass];
        if (!encoder) return host::FramePresentation::Invalid;
        [encoder setRenderPipelineState:_pipeline];
        [encoder setFragmentTexture:buffer.texture atIndex:0];
        const bool nearest = host::is_exact_integer_scale({0, 0, size.width, size.height}, _viewport);
        [encoder setFragmentSamplerState:nearest ? _nearestSampler : _linearSampler atIndex:0];
        [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [encoder endEncoding];
    }

    std::optional<std::uint64_t> observation;
    if (@available(macOS 10.15.4, *)) {
        const auto history = _history;
        const auto commit = frame.commit;
        if (_traceDrawables) {
            observation = history->trace_drawable(commit.index, drawable.drawableID);
            const auto ordinal = *observation;
            [command addScheduledHandler:^(id<MTLCommandBuffer>) {
                const auto entered = CACurrentMediaTime();
                history->update_drawable(ordinal, [&](host::DrawableTraceRow& row) {
                    row.scheduled_callback = entered;
                });
            }];
            [command addCompletedHandler:^(id<MTLCommandBuffer> finished) {
                const auto entered = CACurrentMediaTime();
                const auto gpu_start = finished.GPUStartTime, gpu_end = finished.GPUEndTime;
                const auto completed = finished.status == MTLCommandBufferStatusCompleted;
                history->update_drawable(ordinal, [&](host::DrawableTraceRow& row) {
                    row.gpu_callback = entered;
                    row.gpu_start = gpu_start;
                    row.gpu_end = gpu_end;
                    row.gpu_completed = completed;
                });
            }];
        }
        if (!scene && commit.requires_display_confirmation)
            _pendingDisplay = std::make_shared<host::DisplayConfirmation>(commit.index);
        const auto confirmation = _pendingDisplay;
        const auto sampled = _frameBursts ? _frameBursts->sample(frame, buffer.capture_source) : nullptr;
        // Retries use the same immutable bytes. A later copy finishes after
        // earlier ones. Keep the last copy when a retry is outside the gate.
        if (sampled) buffer.readback = sampled;
        [drawable addPresentedHandler:^(id<MTLDrawable> shown) {
            const auto callback_time = observation ? CACurrentMediaTime() : 0.;
            const auto presented_time = shown.presentedTime;
            history->record(presented_time, scene, commit, observation, callback_time);
            if (sampled) sampled->presented(presented_time);
            if (confirmation) confirmation->complete(presented_time);
        }];
    }
    const auto request_begin = observation ? CACurrentMediaTime() : 0.;
    [command presentDrawable:drawable];
    const auto request_return = observation ? CACurrentMediaTime() : 0.;
    const auto commit_begin = observation ? CACurrentMediaTime() : 0.;
    [command commit];
    if (observation) {
        const auto commit_return = CACurrentMediaTime();
        _history->update_drawable(*observation, [&](host::DrawableTraceRow& row) {
            row.request_begin = request_begin;
            row.request_return = request_return;
            row.commit_begin = commit_begin;
            row.commit_return = commit_return;
        });
    }
    ++_submittedFrames;
    if (frame.commit.full_original_frame) ++_submittedOriginalFrames;
    _history->record_work(1,started);
    buffer.submission = command;
    _nextBuffer = (_writingBuffer + 1) % buffer_count;
    // Poll confirmation on the next regular display pulse or fallback timer.
    return _pendingDisplay ? host::FramePresentation::Unavailable : host::FramePresentation::Presented;
}

- (std::optional<host::PresentedDrawableObservation>)presentedDrawableSubmittedAfter:(double)hostTime {
    return _history->presented_drawable_submitted_after(hostTime);
}

- (host::MetalMetrics)metrics {
    if (_finished && _frameBursts && !_frameBursts->export_samples())
        NSLog(@"Could not export the requested presented frame burst");
    auto metrics = _history->metrics(host::take_exit_trace_path(_finished, _presentedTracePath), _submittedFrames);
    metrics.submitted_frames = _submittedFrames;
    metrics.submitted_original_frames = _submittedOriginalFrames;
    return metrics;
}

- (void)finish {
#ifdef COASTAL_FIXTURE_REPLAY
    if (!_finished && _fixtureDrawableLimit) {
        const auto size = _layer.drawableSize;
        std::fprintf(stdout, "FIXTURE_DRAWABLE_FINAL %lu %.0f %.0f %d %d\n",
                     static_cast<unsigned long>(_layer.maximumDrawableCount), size.width, size.height,
                     _layer.displaySyncEnabled != NO, _layer.presentsWithTransaction != NO);
        std::fflush(stdout);
    }
#endif
    _finished = YES;
    _pendingDisplay.reset();
    for (auto& buffer : _buffers) {
        [buffer.submission waitUntilCompleted];
        buffer.submission = nil;
    }
}

@end
