#import "OBSOutput.h"
#import <AppKit/AppKit.h>
#import <Metal/Metal.h>

// OBS already ships Syphon on macOS. Resolve its public Metal server API
// when the user enables output so Kepyur can also run without OBS installed.
@protocol OBSSyphonServer <NSObject>
- (instancetype)initWithName:(NSString *)name device:(id<MTLDevice>)device options:(NSDictionary *)options;
- (BOOL)hasClients;
- (void)publishFrameTexture:(id<MTLTexture>)texture onCommandBuffer:(id<MTLCommandBuffer>)commands
                imageRegion:(NSRect)region flipped:(BOOL)flipped;
@end

@implementation OBSOutput {
  id<OBSSyphonServer> _server;
  id<MTLDevice> _device;
  id<MTLCommandQueue> _queue;
  dispatch_semaphore_t _pending;
  size_t _width, _height;
}

- (instancetype)initWithFailure:(NSString **)failure {
  if (!(self = [super init])) return nil;
  NSURL *app = [NSWorkspace.sharedWorkspace URLForApplicationWithBundleIdentifier:@"com.obsproject.obs-studio"];
  if (!app) {
    *failure = @"Install OBS Studio for macOS to enable Syphon output.";
    return nil;
  }
  NSURL *url = [app URLByAppendingPathComponent:@"Contents/Frameworks/Syphon.framework"];
  NSBundle *framework = [NSBundle bundleWithURL:url];
  Class serverClass = [framework classNamed:@"SyphonMetalServer"];
  if (![serverClass instancesRespondToSelector:@selector(initWithName:device:options:)] ||
      ![serverClass instancesRespondToSelector:@selector(publishFrameTexture:onCommandBuffer:imageRegion:flipped:)]) {
    *failure = @"This OBS Studio installation does not provide the Syphon Metal framework.";
    return nil;
  }
  _device = MTLCreateSystemDefaultDevice();
  _queue = [_device newCommandQueue];
  if (_queue) _server = [(id<OBSSyphonServer>)[serverClass alloc] initWithName:@"FPV Video" device:_device options:nil];
  if (!_server) {
    *failure = @"Kepyur could not start the Syphon video output.";
    return nil;
  }
  _pending = dispatch_semaphore_create(1);
  return self;
}

- (BOOL)hasClients { return [_server hasClients]; }

- (void)publishPixels:(CVPixelBufferRef)pixels {
  // A slow GPU or client must not hold up the decoder or queue old frames.
  if (dispatch_semaphore_wait(_pending, DISPATCH_TIME_NOW)) return;
  const size_t width = CVPixelBufferGetWidth(pixels), height = CVPixelBufferGetHeight(pixels);
  MTLTextureDescriptor *descriptor = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
         width:width height:height mipmapped:NO];
  descriptor.storageMode = MTLStorageModeShared;
  descriptor.usage = MTLTextureUsageShaderRead;
  IOSurfaceRef surface = CVPixelBufferGetIOSurface(pixels);
  id<MTLTexture> texture = surface ? [_device newTextureWithDescriptor:descriptor iosurface:surface plane:0] : nil;
  id<MTLCommandBuffer> commands = [_queue commandBuffer];
  if (!texture || !commands) {
    dispatch_semaphore_signal(_pending);
    return;
  }
  _width = width;
  _height = height;
  // Syphon's OpenGL client reads from the opposite vertical origin.
  [_server publishFrameTexture:texture onCommandBuffer:commands imageRegion:NSMakeRect(0, 0, width, height) flipped:YES];
  // The pixel pool may recycle the surface after local playback releases it.
  // Keep the buffer alive until the GPU has copied it to the Syphon surface.
  CVPixelBufferRetain(pixels);
  dispatch_semaphore_t pending = _pending;
  [commands addCompletedHandler:^(__unused id<MTLCommandBuffer> done) {
    CVPixelBufferRelease(pixels);
    dispatch_semaphore_signal(pending);
  }];
  [commands commit];
}

- (void)clearPicture {
  if (!_width || !_height) return;
  if (dispatch_semaphore_wait(_pending, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_MSEC))) return;
  MTLTextureDescriptor *descriptor = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
         width:_width height:_height mipmapped:NO];
  descriptor.storageMode = MTLStorageModePrivate;
  descriptor.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
  id<MTLTexture> black = [_device newTextureWithDescriptor:descriptor];
  id<MTLCommandBuffer> commands = [_queue commandBuffer];
  if (!black || !commands) {
    dispatch_semaphore_signal(_pending);
    return;
  }
  MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
  pass.colorAttachments[0].texture = black;
  pass.colorAttachments[0].loadAction = MTLLoadActionClear;
  pass.colorAttachments[0].storeAction = MTLStoreActionStore;
  pass.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
  id<MTLRenderCommandEncoder> encoder = [commands renderCommandEncoderWithDescriptor:pass];
  if (!encoder) {
    dispatch_semaphore_signal(_pending);
    return;
  }
  [encoder endEncoding];
  [_server publishFrameTexture:black onCommandBuffer:commands imageRegion:NSMakeRect(0, 0, _width, _height) flipped:NO];
  dispatch_semaphore_t pending = _pending;
  [commands addCompletedHandler:^(__unused id<MTLCommandBuffer> done) { dispatch_semaphore_signal(pending); }];
  [commands commit];
}
@end
