#import "VideoView.h"
#import "OBSOutput.h"
#import <Accelerate/Accelerate.h>
#import <AVFoundation/AVFoundation.h>
#include "PlaybackTiming.h"
#include <mutex>

@interface OsdView : NSView {
@public
  hdz::Osd screen;
}
@end

@implementation OsdView {
  NSImage *_font;
}
- (instancetype)initWithFrame:(NSRect)frame {
  if ((self = [super initWithFrame:frame])) {
    NSURL *url = [NSBundle.mainBundle URLForResource:@"BTFL_000" withExtension:@"bmp"];
    NSBitmapImageRep *bmp = [NSBitmapImageRep imageRepWithData:[NSData dataWithContentsOfURL:url]];
    if (bmp.CGImage) {
      const CGFloat key[] = {127, 127, 127, 127, 127, 127};
      CGImageRef font = CGImageCreateWithMaskingColors(bmp.CGImage, key);
      if (font) {
        _font = [[NSImage alloc] initWithCGImage:font size:NSMakeSize(384, 1152)];
        CGImageRelease(font);
      }
    }
  }
  return self;
}
- (void)drawRect:(NSRect)dirty {
  if (!_font || !screen.cols) return;
  const NSSize size = self.bounds.size;
  CGFloat scale = MIN(size.width / 1280, size.height / 720);
  const CGFloat w = 24 * scale, h = 36 * scale;
  CGFloat x = size.width / 2 + (screen.cols == 50 ? -620 : -screen.cols * 12) * scale;
  CGFloat top = size.height / 2 + (screen.rows == 18 ? 320 : screen.rows * 18) * scale;
  for (int r = 0; r < screen.rows; ++r) {
    for (int c = 0; c < screen.cols; ++c) {
      const int glyph = screen.cell[r][c] & 511;
      if (!glyph) continue;
      NSRect src = NSMakeRect((glyph % 16) * 24, 1152 - (glyph / 16 + 1) * 36, 24, 36);
      NSRect dest = NSMakeRect(x + c*w, top - (r+1)*h, w, h);
      [_font drawInRect:dest fromRect:src operation:NSCompositingOperationSourceOver fraction:1];
    }
  }
}
@end

@implementation VideoView {
  AVSampleBufferDisplayLayer *_display;
  AVSampleBufferVideoRenderer *_renderer;
  OsdView *_osd;
  OBSOutput *_obsOutput;
  uint32_t _osdGeneration;
  std::mutex _frameLock;
  PlaybackTiming _timing;
  BOOL _stablePlayback;
  bool _previewQueued;
  CVPixelBufferPoolRef _pool;
  CMVideoFormatDescriptionRef _format;
  CVPixelBufferRef _lastNanoPixels;
  int _width, _height;
}
- (instancetype)initWithFrame:(NSRect)frame {
  if ((self = [super initWithFrame:frame])) {
    self.wantsLayer = YES;
    self.layer.backgroundColor = NSColor.blackColor.CGColor;
    _display = [AVSampleBufferDisplayLayer layer];
    _display.videoGravity = AVLayerVideoGravityResize;
    [self.layer addSublayer:_display];
    _renderer = _display.sampleBufferRenderer;
    _osd = [[OsdView alloc] initWithFrame:self.bounds];
    _osd.wantsLayer = YES;
    [self addSubview:_osd];
  }
  return self;
}
- (void)layout {
  [super layout];
  const NSRect b = self.bounds;
  const CGFloat w = MIN(b.size.width, b.size.height * 4 / 3), h = w * 3 / 4;
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  _display.frame = CGRectMake(NSMidX(b) - w/2, NSMidY(b) - h/2, w, h);
  [CATransaction commit];
  _osd.frame = NSMakeRect(0, NSMidY(b) - h/2, b.size.width, h);
  _osd.needsDisplay = YES;
}
- (void)updateOsd:(const hdz::Osd &)osd generation:(uint32_t)generation {
  if (generation == _osdGeneration && _osd->screen.cols == osd.cols) return;
  _osdGeneration = generation;
  _osd->screen = osd;
  _osd.needsDisplay = YES;
}
- (void)rememberNanoPixels:(CVPixelBufferRef)pixels {
  if (pixels) CVPixelBufferRetain(pixels);
  if (_lastNanoPixels) CVPixelBufferRelease(_lastNanoPixels);
  _lastNanoPixels = pixels;
}
- (BOOL)enqueuePixels:(CVPixelBufferRef)pixels at:(CMTime)pts immediately:(BOOL)immediately {
  if (!_format) CMVideoFormatDescriptionCreateForImageBuffer(nil, pixels, &_format);
  CMSampleTimingInfo timing{kCMTimeInvalid, pts, kCMTimeInvalid};
  CMSampleBufferRef sample = nullptr;
  if (!_format || CMSampleBufferCreateReadyWithImageBuffer(nil, pixels, _format, &timing, &sample)) return NO;
  if (immediately) {
    auto props = (CFMutableDictionaryRef)CFArrayGetValueAtIndex(CMSampleBufferGetSampleAttachmentsArray(sample, true), 0);
    CFDictionarySetValue(props, kCMSampleAttachmentKey_DisplayImmediately, kCFBooleanTrue);
  }
  [_renderer enqueueSampleBuffer:sample];
  CFRelease(sample);
  return YES;
}
- (void)clearPicture {
  std::lock_guard guard(_frameLock);
  _timing = {};
  _previewQueued = false;
  [self rememberNanoPixels:nullptr];
  [_renderer flushWithRemovalOfDisplayedImage:YES completionHandler:nil];
  [_obsOutput clearPicture];
  _osd->screen = {};
  _osd.needsDisplay = YES;
}
- (void)setStablePlayback:(BOOL)stable {
  std::lock_guard guard(_frameLock);
  if (_stablePlayback == stable) return;
  _stablePlayback = stable;
  _timing = {};
  [_renderer flush];
  // Keep the accepted picture on screen if the signal fades as playback switches.
  if (stable && _lastNanoPixels &&
      [self enqueuePixels:_lastNanoPixels at:CMClockGetTime(CMClockGetHostTimeClock()) immediately:YES])
    _previewQueued = false;
}
- (BOOL)enableOBSOutput:(BOOL)enabled failure:(NSString **)failure {
  OBSOutput *output = enabled ? [[OBSOutput alloc] initWithFailure:failure] : nil;
  if (enabled && !output) return NO;
  std::lock_guard guard(_frameLock);
  _obsOutput = output;
  return YES;
}
- (void)dealloc {
  if (_lastNanoPixels) CVPixelBufferRelease(_lastNanoPixels);
  if (_pool) CVPixelBufferPoolRelease(_pool);
  if (_format) CFRelease(_format);
}
- (void)presentFrame:(const kp::Frame &)frame {
  @autoreleasepool {
    std::lock_guard guard(_frameLock);
    const bool complete = frame.finished();
    if ((_stablePlayback && !complete && !frame.restored) || (frame.restored && !_previewQueued)) return;
    if (_renderer.status == AVQueuedSampleBufferRenderingStatusFailed) {
      [_renderer flush];
      _timing = {};
    }
    // Give each displayed preview one resolution even when the renderer is full.
    const bool resolvesPreview = _previewQueued && (complete || frame.restored);
    bool display = resolvesPreview || _renderer.readyForMoreMediaData;
    const bool output = complete && [_obsOutput hasClients];
    if (!display && !output) return;
    if (!_pool || _width != frame.width || _height != frame.height) {
      if (_pool) {
        [_renderer flush];
        _timing = {};
        CVPixelBufferPoolRelease(_pool);
      }
      if (_format) CFRelease(_format);
      [self rememberNanoPixels:nullptr];
      _pool = nullptr;
      _format = nullptr;
      _width = frame.width;
      _height = frame.height;
      NSDictionary *attrs = @{
        (id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA),
        (id)kCVPixelBufferWidthKey: @(_width), (id)kCVPixelBufferHeightKey: @(_height),
        (id)kCVPixelBufferMetalCompatibilityKey: @YES,
        (id)kCVPixelBufferIOSurfacePropertiesKey: @{}
      };
      if (CVPixelBufferPoolCreate(nil, nil, (__bridge CFDictionaryRef)attrs, &_pool) != kCVReturnSuccess) return;
    }
    const CMTime now = CMClockGetTime(CMClockGetHostTimeClock());
    CMTime pts = now;
    if (display && _stablePlayback && !frame.restored) {
      const double period = frame.std ? (frame.std->field_lines + 0.5) * frame.std->T_us * 1e-6
                                      : 1.0 / (frame.fps > 0 ? frame.fps : 60);
      const auto scheduled = _timing.schedule(CMTimeGetSeconds(now), period);
      display = scheduled.has_value();
      if (display) pts = CMTimeMakeWithSeconds(*scheduled, now.timescale);
    }
    if (!display && !output) return;
    CVPixelBufferRef pixels = nullptr;
    static NSDictionary *const immediateLimit = @{(id)kCVPixelBufferPoolAllocationThresholdKey: @4};
    static NSDictionary *const pacedLimit = @{(id)kCVPixelBufferPoolAllocationThresholdKey: @10};
    static NSDictionary *const outputLimit = @{(id)kCVPixelBufferPoolAllocationThresholdKey: @12};
    // A replacement may need one surface beyond the normal display and OBS pool limits.
    static NSDictionary *const replacementLimit = @{(id)kCVPixelBufferPoolAllocationThresholdKey: @13};
    NSDictionary *limit = resolvesPreview ? replacementLimit : output ? outputLimit : _stablePlayback ? pacedLimit : immediateLimit;
    if (CVPixelBufferPoolCreatePixelBufferWithAuxAttributes(nil, _pool, (__bridge CFDictionaryRef)limit, &pixels)) return;
    if (CVPixelBufferLockBaseAddress(pixels, 0) == kCVReturnSuccess) {
      vImage_Buffer source = {const_cast<uint8_t *>(frame.data), (size_t)_height, (size_t)_width, (size_t)_width * 4};
      vImage_Buffer target = {CVPixelBufferGetBaseAddress(pixels), (size_t)_height, (size_t)_width,
                              CVPixelBufferGetBytesPerRow(pixels)};
      const uint8_t rgbaToBgra[] = {2, 1, 0, 3};
      vImagePermuteChannels_ARGB8888(&source, &target, rgbaToBgra, kvImageDoNotTile);
      CVPixelBufferUnlockBaseAddress(pixels, 0);
      if (complete && frame.fps == 90 && !frame.std) [self rememberNanoPixels:pixels];
      if (output) [_obsOutput publishPixels:pixels];
      if (display && [self enqueuePixels:pixels at:pts immediately:!_stablePlayback || frame.restored])
        _previewQueued = !complete && !frame.restored;
    }
    CVPixelBufferRelease(pixels);
  }
}
@end
