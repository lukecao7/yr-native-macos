// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#import <AppKit/AppKit.h>

#include "session.h"

// Converts AppKit events to viewport pixels with a top-left origin.
@interface CoastalInputView : NSView
- (instancetype)initWithFrame:(NSRect)rect session:(coastal::macos_host::Session*)session;
- (coastal::macos_host::Viewport)inputViewport;
- (void)syncViewportTransition:(coastal::macos_host::Viewport)previousViewport;
- (void)refreshPointerPosition;
- (void)syncFrameCursor;
- (void)setGameInputSuspended:(BOOL)suspended;
- (BOOL)gameInputSuspended;
- (void)setPointerConfinementEnabled:(BOOL)enabled;
- (void)updateConstrainedPointer;
- (BOOL)pointerConfinementActive;
- (NSRect)pointerBoundsOnScreen;
@end
