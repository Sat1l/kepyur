#import <AppKit/AppKit.h>
#include "video.h"
#include "datalink.h"

@interface VideoView : NSView
// Called by the radio on its decoder threads. The source pixels expire on return.
- (void)presentFrame:(const kp::Frame &)frame;
- (void)setStablePlayback:(BOOL)stable;
- (BOOL)enableOBSOutput:(BOOL)enabled failure:(NSString **)failure;
- (void)updateOsd:(const hdz::Osd &)osd generation:(uint32_t)generation;
- (void)clearPicture;
@end
