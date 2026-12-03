#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#include <stdbool.h>
#include <stdio.h>

@interface FlippedDocument : NSView
@end
@implementation FlippedDocument
- (BOOL)isFlipped { return YES; }
@end

static bool step(NSScrollView *scroll, int horizontal, int vertical, CGScrollEventUnit unit) {
    NSClipView *clip = scroll.contentView;
    [clip scrollToPoint:NSMakePoint(250, 250)];
    [scroll reflectScrolledClipView:clip];
    const NSPoint before = clip.bounds.origin;
    CGEventRef cg = CGEventCreateScrollWheelEvent(NULL, unit, 2, vertical, horizontal);
    if (!cg) return false;
    NSEvent *event = [NSEvent eventWithCGEvent:cg];
    if (!event) { CFRelease(cg); return false; }
    [scroll scrollWheel:event];
    [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];
    const NSPoint after = clip.bounds.origin;
    const double dx = after.x - before.x, dy = after.y - before.y;
    printf("clipFlipped=%d windowVisible=%d precise=%d inverted=%d delta=(%.3f,%.3f) "
           "before=(%.3f,%.3f) clipOriginChange=(%.3f,%.3f) clipSize=(%.0f,%.0f)\n", clip.isFlipped, scroll.window.isVisible,
           event.hasPreciseScrollingDeltas, event.isDirectionInvertedFromDevice,
           event.scrollingDeltaX, event.scrollingDeltaY, before.x, before.y, dx, dy, clip.bounds.size.width, clip.bounds.size.height);
    const bool precise = unit == kCGScrollEventUnitPixel;
    const bool correct = precise
        ? event.hasPreciseScrollingDeltas && dx == -event.scrollingDeltaX && dy == -event.scrollingDeltaY
        : !event.hasPreciseScrollingDeltas;
    CFRelease(cg);
    return clip.isFlipped && !scroll.window.isVisible && correct;
}

int main(void) {
    @autoreleasepool {
        setbuf(stdout, NULL);
        [NSApplication sharedApplication];
        NSScrollView *scroll = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, 0, 300, 240)];
        NSWindow *window = [[NSWindow alloc]
            initWithContentRect:scroll.frame styleMask:NSWindowStyleMaskBorderless
            backing:NSBackingStoreBuffered defer:YES];
        window.contentView = scroll;
        scroll.usesPredominantAxisScrolling = NO;
        scroll.hasHorizontalScroller = YES;
        scroll.hasVerticalScroller = YES;
        scroll.horizontalScrollElasticity = NSScrollElasticityNone;
        scroll.verticalScrollElasticity = NSScrollElasticityNone;
        scroll.documentView = [[FlippedDocument alloc] initWithFrame:NSMakeRect(0, 0, 1000, 1000)];
        const bool right = step(scroll, 18, 0, kCGScrollEventUnitPixel);
        const bool down = step(scroll, 0, 27, kCGScrollEventUnitPixel);
        const bool left = step(scroll, -18, 0, kCGScrollEventUnitPixel);
        const bool up = step(scroll, 0, -27, kCGScrollEventUnitPixel);
        const bool diagonal = step(scroll, 18, -27, kCGScrollEventUnitPixel);
        const bool coarse = step(scroll, 2, 3, kCGScrollEventUnitLine);
        return right && down && left && up && diagonal && coarse ? 0 : 1;
    }
}
