#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>

@interface OBSOutput : NSObject
- (instancetype)initWithFailure:(NSString **)failure;
- (BOOL)hasClients;
- (void)publishPixels:(CVPixelBufferRef)pixels;
- (void)clearPicture;
@end
