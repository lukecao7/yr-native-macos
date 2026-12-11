// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>

namespace coastal::macos_host::fixture_input {

bool enabled() noexcept;
unsigned maximum_drawables();
void record_color_key(std::uint64_t generation, unsigned key_code) noexcept;

}  // namespace coastal::macos_host::fixture_input

#ifdef __OBJC__
#import <AppKit/AppKit.h>
#include <optional>
#include "presented_trace.h"
@class CoastalInputView;

using CoastalFixturePresentedDrawable =
    std::optional<coastal::macos_host::PresentedDrawableObservation> (^)(double hostTime);

@interface CoastalFixtureInputProbe : NSObject
- (instancetype)initWithWindow:(NSWindow*)window
                          view:(CoastalInputView*)view
             presentedDrawable:(CoastalFixturePresentedDrawable)presentedDrawable;
- (void)stop;
@end

namespace coastal::macos_host::fixture_input {

void record_stage(const char* name);

// The fixture runs its session callback synchronously from the input view.
// Carry diagnostic metadata only for the lifetime of that callback.
class KeyDispatch {
public:
    KeyDispatch(NSEvent* event, CoastalInputView* view, bool key_down) noexcept;
    ~KeyDispatch();
    KeyDispatch(const KeyDispatch&) = delete;
    KeyDispatch& operator=(const KeyDispatch&) = delete;

private:
    bool sampled_ = false;
};

}  // namespace coastal::macos_host::fixture_input
#endif
