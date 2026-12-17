#import <AppKit/AppKit.h>
#import "VideoView.h"
#include "Adapter.h"
#include "Preview.h"
#include "radio.h"
#include <atomic>
#include <cmath>
#include <csignal>
#include <cstdio>

enum class State { Offline, Opening, Live, Preview, Closing };
static NSString *stringOf(const std::string &value) { return [NSString stringWithUTF8String:value.c_str()]; }
static NSString *const kStablePlaybackKey = @"StablePlayback";
static NSString *const kChromaRepairKey = @"Nano90ChromaRepair";
static NSString *const kChromaDenoiseKey = @"Nano90ChromaDenoise";

@interface ReceiverWindow : NSObject <NSApplicationDelegate>
@end

@implementation ReceiverWindow {
  NSWindow *_window;
  VideoView *_video;
  NSTextField *_hint, *_status;
  NSButton *_connect, *_preview, *_scan, *_tune;
  NSButton *_obsOutput, *_chromaRepair, *_chromaDenoise;
  NSPopUpButton *_pilots, *_system;
  NSSegmentedControl *_playback;
  NSComboBox *_channel;
  NSTimer *_timer;
  id<NSObject> _receiverActivity;
  dispatch_queue_t _io;
  std::unique_ptr<kp::Radio> _radio;
  std::atomic<bool> _stopPreview;
  std::atomic<unsigned> _frames;
  State _state;
  BOOL _scanning, _diagnostics;
}

- (void)endReceiverActivity {
  if (!_receiverActivity) return;
  [NSProcessInfo.processInfo endActivity:_receiverActivity];
  _receiverActivity = nil;
}

- (void)setState:(State)state message:(NSString *)message {
  if (state == State::Opening) {
    // The adapter keeps sampling when another app has focus. A throttled
    // USB reader can fall behind before the decoder receives any data.
    _receiverActivity = [NSProcessInfo.processInfo
        beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep | NSActivityLatencyCritical
                          reason:@"Receiving live FPV video"];
  } else if (state == State::Offline) {
    [self endReceiverActivity];
  }
  _state = state;
  BOOL live = state == State::Live, preview = state == State::Preview, offline = state == State::Offline;
  _connect.enabled = live || offline;
  _connect.title = live ? @"Disconnect" : @"Connect";
  _preview.enabled = preview || offline;
  _preview.title = preview ? @"Stop preview" : @"Preview";
  _scan.enabled = _tune.enabled = _channel.enabled = _system.enabled = live;
  _pilots.enabled = live && _pilots.numberOfItems > 1;
  _status.stringValue = message;
  _hint.hidden = live || preview;
  _hint.stringValue = state == State::Opening ? @"Opening receiver…" :
                      state == State::Closing ? @"Closing receiver…" : @"Receiver offline";
}
- (NSButton *)button:(NSString *)title action:(SEL)action {
  return [NSButton buttonWithTitle:title target:self action:action];
}
- (void)applyPlayback {
  const bool stable = _playback.selectedSegment == 1;
  [_video setStablePlayback:stable];
  _chromaRepair.enabled = stable;
  if (_state == State::Live) {
    _radio->set_nano_progressive(!stable);
    _radio->set_nano_chroma_repair(stable && _chromaRepair.state == NSControlStateValueOn);
    _radio->set_nano_chroma_denoise(_chromaDenoise.state == NSControlStateValueOn);
  }
}
- (void)changePlayback:(id)sender {
  [self applyPlayback];
  const bool stable = _playback.selectedSegment == 1;
  [NSUserDefaults.standardUserDefaults setBool:stable forKey:kStablePlaybackKey];
}
- (void)changeChromaRepair:(id)sender {
  [self applyPlayback];
  [NSUserDefaults.standardUserDefaults setBool:_chromaRepair.state == NSControlStateValueOn forKey:kChromaRepairKey];
}
- (void)changeChromaDenoise:(id)sender {
  [self applyPlayback];
  [NSUserDefaults.standardUserDefaults setBool:_chromaDenoise.state == NSControlStateValueOn forKey:kChromaDenoiseKey];
}
- (void)changeOBSOutput:(id)sender {
  NSString *failure = nil;
  if ([_video enableOBSOutput:_obsOutput.state == NSControlStateValueOn failure:&failure]) return;
  _obsOutput.state = NSControlStateValueOff;
  NSAlert *alert = [NSAlert new];
  alert.messageText = @"OBS output unavailable";
  alert.informativeText = failure ?: @"The Syphon feed could not be started.";
  [alert beginSheetModalForWindow:_window completionHandler:nil];
}
- (void)applicationDidFinishLaunching:(NSNotification *)note {
  _io = dispatch_queue_create("kepyur.receiver", DISPATCH_QUEUE_SERIAL);
  NSMenu *bar = [NSMenu new];
  NSMenuItem *app = [NSMenuItem new];
  [bar addItem:app];
  app.submenu = [[NSMenu alloc] initWithTitle:@"Kepyur"];
  [app.submenu addItemWithTitle:@"Quit Kepyur" action:@selector(terminate:) keyEquivalent:@"q"];
  NSApp.mainMenu = bar;

  _window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 960, 620)
       styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
       backing:NSBackingStoreBuffered defer:NO];
  _window.title = @"Kepyur";
  _window.minSize = NSMakeSize(800, 420);
  _window.releasedWhenClosed = NO;
  _window.collectionBehavior |= NSWindowCollectionBehaviorFullScreenPrimary;
  NSView *root = _window.contentView;

  _connect = [self button:@"Connect" action:@selector(connect:)];
  _connect.bezelColor = NSColor.controlAccentColor;
  _preview = [self button:@"Preview" action:@selector(preview:)];
  _preview.toolTip = @"Decode a local NTSC test signal";
  _scan = [self button:@"Scan" action:@selector(scan:)];
  _pilots = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
  [_pilots addItemWithTitle:@"Found channels"];
  _pilots.target = self;
  _pilots.action = @selector(pick:);
  _system = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
  [_system addItemsWithTitles:@[@"Analog", @"HDZero", @"HDZero 540p90"]];
  _channel = [[NSComboBox alloc] initWithFrame:NSZeroRect];
  for (const auto &ch : kp::fpv_channels())
    [_channel addItemWithObjectValue:[NSString stringWithFormat:@"%s · %.0f MHz", ch.name, ch.mhz]];
  _channel.stringValue = @"R4 · 5769 MHz";
  _channel.toolTip = @"Choose a channel or enter its frequency in MHz";
  _channel.target = self;
  _channel.action = @selector(tune:);
  [_channel.widthAnchor constraintEqualToConstant:145].active = YES;
  _tune = [self button:@"Tune" action:@selector(tune:)];
  NSStackView *controls = [NSStackView stackViewWithViews:@[_connect, _preview, _scan, _pilots, _system, _channel, _tune]];
  controls.spacing = 8;
  controls.translatesAutoresizingMaskIntoConstraints = NO;
  [root addSubview:controls];
  _video = [[VideoView alloc] initWithFrame:NSZeroRect];
  _video.translatesAutoresizingMaskIntoConstraints = NO;
  [root addSubview:_video];
  _hint = [NSTextField labelWithString:@""];
  _hint.font = [NSFont systemFontOfSize:20 weight:NSFontWeightMedium];
  _hint.textColor = [NSColor colorWithWhite:0.72 alpha:1];
  _hint.translatesAutoresizingMaskIntoConstraints = NO;
  [_video addSubview:_hint];
  _status = [NSTextField labelWithString:@""];
  _status.font = [NSFont monospacedDigitSystemFontOfSize:12 weight:NSFontWeightRegular];
  _status.lineBreakMode = NSLineBreakByTruncatingTail;
  _status.translatesAutoresizingMaskIntoConstraints = NO;
  [root addSubview:_status];
  _playback = [NSSegmentedControl segmentedControlWithLabels:@[@"Low latency", @"Stable"]
       trackingMode:NSSegmentSwitchTrackingSelectOne target:self action:@selector(changePlayback:)];
  _playback.accessibilityLabel = @"Viewing mode";
  [_playback setToolTip:@"Display video as soon as it is decoded. HDZero 540p90 can update in strips." forSegment:0];
  [_playback setToolTip:@"Buffer about 40 ms for smoother playback" forSegment:1];
  _playback.translatesAutoresizingMaskIntoConstraints = NO;
  _playback.selectedSegment = [NSUserDefaults.standardUserDefaults boolForKey:kStablePlaybackKey] ? 1 : 0;
  [root addSubview:_playback];
  _chromaRepair = [NSButton checkboxWithTitle:@"Chroma repair" target:self action:@selector(changeChromaRepair:)];
  _chromaRepair.toolTip = @"Reduce color speckles in Stable HDZero 540p90 using the previous picture";
  _chromaRepair.state = [NSUserDefaults.standardUserDefaults boolForKey:kChromaRepairKey] ? NSControlStateValueOn : NSControlStateValueOff;
  _chromaRepair.translatesAutoresizingMaskIntoConstraints = NO;
  [root addSubview:_chromaRepair];
  _chromaDenoise = [NSButton checkboxWithTitle:@"Chroma denoise" target:self action:@selector(changeChromaDenoise:)];
  _chromaDenoise.toolTip = @"Soften fine color grain in HDZero 540p90, including Low latency";
  _chromaDenoise.state = [NSUserDefaults.standardUserDefaults boolForKey:kChromaDenoiseKey] ? NSControlStateValueOn : NSControlStateValueOff;
  _chromaDenoise.translatesAutoresizingMaskIntoConstraints = NO;
  [root addSubview:_chromaDenoise];
  [self applyPlayback];
  _obsOutput = [NSButton checkboxWithTitle:@"OBS Output" target:self action:@selector(changeOBSOutput:)];
  _obsOutput.toolTip = @"Publish decoded video on this Mac as a Syphon source";
  _obsOutput.translatesAutoresizingMaskIntoConstraints = NO;
  [root addSubview:_obsOutput];
  [NSLayoutConstraint activateConstraints:@[
    [controls.leadingAnchor constraintEqualToAnchor:root.leadingAnchor constant:12],
    [controls.topAnchor constraintEqualToAnchor:root.topAnchor constant:10],
    [controls.trailingAnchor constraintLessThanOrEqualToAnchor:root.trailingAnchor constant:-12],
    [_video.topAnchor constraintEqualToAnchor:controls.bottomAnchor constant:10],
    [_video.leadingAnchor constraintEqualToAnchor:root.leadingAnchor],
    [_video.trailingAnchor constraintEqualToAnchor:root.trailingAnchor],
    [_video.bottomAnchor constraintEqualToAnchor:_playback.topAnchor constant:-8],
    [_hint.centerXAnchor constraintEqualToAnchor:_video.centerXAnchor],
    [_hint.centerYAnchor constraintEqualToAnchor:_video.centerYAnchor],
    [_status.leadingAnchor constraintEqualToAnchor:root.leadingAnchor constant:12],
    [_status.trailingAnchor constraintLessThanOrEqualToAnchor:_chromaDenoise.leadingAnchor constant:-12],
    [_status.centerYAnchor constraintEqualToAnchor:_playback.centerYAnchor],
    [_playback.trailingAnchor constraintEqualToAnchor:root.trailingAnchor constant:-12],
    [_obsOutput.trailingAnchor constraintEqualToAnchor:_playback.leadingAnchor constant:-14],
    [_obsOutput.centerYAnchor constraintEqualToAnchor:_playback.centerYAnchor],
    [_chromaRepair.trailingAnchor constraintEqualToAnchor:_obsOutput.leadingAnchor constant:-14],
    [_chromaRepair.centerYAnchor constraintEqualToAnchor:_playback.centerYAnchor],
    [_chromaDenoise.trailingAnchor constraintEqualToAnchor:_chromaRepair.leadingAnchor constant:-14],
    [_chromaDenoise.centerYAnchor constraintEqualToAnchor:_playback.centerYAnchor],
    [_playback.bottomAnchor constraintEqualToAnchor:root.bottomAnchor constant:-8]
  ]];
  [self setState:State::Offline message:@"Connect the Archer T3U Plus over USB 3, or choose Preview to test playback."];
  [_window center];
  [_window makeKeyAndOrderFront:nil];
  [NSApp activateIgnoringOtherApps:YES];
  if ([NSProcessInfo.processInfo.arguments containsObject:@"--monitor-r1-540p90"]) {
    _diagnostics = YES;
    std::signal(SIGPIPE, SIG_IGN);
    [_system selectItemAtIndex:2];
    _channel.stringValue = @"R1 · 5658 MHz";
    [self connect:nil];
  }
}

- (void)startTimer {
  _timer = [NSTimer scheduledTimerWithTimeInterval:0.5 target:self selector:@selector(refresh:) userInfo:nil repeats:YES];
}
- (void)closeWithMessage:(NSString *)message {
  [_timer invalidate];
  _timer = nil;
  _stopPreview = true;
  [self setState:State::Closing message:@"Releasing receiver…"];
  dispatch_async(_io, ^{
    self->_radio.reset();
    dispatch_async(dispatch_get_main_queue(), ^{
      [self->_video clearPicture];
      [self->_pilots removeAllItems];
      [self->_pilots addItemWithTitle:@"Found channels"];
      self->_scanning = NO;
      self->_scan.title = @"Scan";
      [self setState:State::Offline message:message];
    });
  });
}
- (void)connect:(id)sender {
  if (_state == State::Live) { [self closeWithMessage:@"Receiver disconnected."]; return; }
  if (_state != State::Offline) return;
  [self setState:State::Opening message:@"Looking for the Archer T3U Plus…"];
  VideoView *video = _video;
  const bool monitor = _diagnostics;
  const bool progressive = _playback.selectedSegment == 0;
  const bool repair = !progressive && _chromaRepair.state == NSControlStateValueOn;
  const bool denoise = _chromaDenoise.state == NSControlStateValueOn;
  dispatch_async(_io, ^{
    @autoreleasepool {
      NSString *error = nil;
      try {
        // This app opens the Archer T3U Plus, which has a narrow notch at its tuning centre.
        self->_radio = std::make_unique<kp::Radio>([video](const kp::Frame &frame) { [video presentFrame:frame]; }, true);
        open_adapter(*self->_radio);
        // Keep both receive paths in either playback mode. Selecting by
        // signal power can favour an antenna with stronger interference.
        self->_radio->set_diversity(kp::Diversity::Combine);
        self->_radio->set_nano_progressive(progressive);
        self->_radio->set_nano_chroma_repair(repair);
        self->_radio->set_nano_chroma_denoise(denoise);
        if (monitor) self->_radio->watch(5658e6, kp::Kind::Hdz, true);
        else self->_radio->scan(kp::kBoth);
      } catch (const std::exception &e) {
        self->_radio.reset();
        error = stringOf(e.what());
      }
      dispatch_async(dispatch_get_main_queue(), ^{
        if (error) {
          if (monitor) std::fprintf(stderr, "Monitor receiver: %s\n", error.UTF8String);
          [self setState:State::Offline message:error];
          return;
        }
        self->_scanning = !monitor;
        self->_scan.title = monitor ? @"Scan" : @"Stop scan";
        [self setState:State::Live message:monitor ? @"Acquiring HDZero 540p90 on R1…" :
                                                    @"USB 3 connected. Scanning analog and HDZero channels…"];
        [self applyPlayback];
        [self startTimer];
      });
    }
  });
}
- (void)preview:(id)sender {
  if (_state == State::Preview) { [self closeWithMessage:@"Preview stopped."]; return; }
  if (_state != State::Offline) return;
  _stopPreview = false;
  _frames = 0;
  [self setState:State::Preview message:@"Preview · Acquiring synthetic NTSC signal…"];
  VideoView *video = _video;
  dispatch_async(_io, ^{
    run_preview([ video, self ](const kp::Frame &f) { [video presentFrame:f]; ++self->_frames; }, self->_stopPreview);
  });
  [self startTimer];
}
- (void)scan:(id)sender {
  if (_state != State::Live) return;
  if (_scanning) _radio->stop_scan();
  else {
    [_video clearPicture];
    _radio->scan(kp::kBoth);
  }
  [self refresh:nil];
}
- (void)pick:(id)sender {
  NSDictionary *p = _pilots.selectedItem.representedObject;
  if (_state != State::Live || !p) return;
  const bool hdz = [p[@"kind"] isEqual:@"hdzero"];
  const bool nano_540p90 = hdz && _system.indexOfSelectedItem == 2;
  [_system selectItemAtIndex:nano_540p90 ? 2 : hdz ? 1 : 0];
  _channel.stringValue = [p[@"mhz"] stringValue];
  [_video clearPicture];
  _radio->watch([p[@"mhz"] doubleValue]*1e6, hdz ? kp::Kind::Hdz : kp::Kind::Analog, nano_540p90);
}
- (void)tune:(id)sender {
  if (_state != State::Live) return;
  NSString *input = [_channel.stringValue stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
  double mhz = 0;
  for (const auto &ch : kp::fpv_channels()) {
    NSString *name = stringOf(ch.name);
    if ([input caseInsensitiveCompare:name] == NSOrderedSame ||
        [input isEqual:[NSString stringWithFormat:@"%@ · %.0f MHz", name, ch.mhz]]) { mhz = ch.mhz; break; }
  }
  if (!mhz) {
    NSScanner *number = [NSScanner scannerWithString:input];
    if (![number scanDouble:&mhz] || !number.isAtEnd || !std::isfinite(mhz) || mhz < 5000 || mhz > 6000) {
      NSBeep();
      _status.stringValue = @"Enter a channel name or a frequency from 5000 to 6000 MHz.";
      return;
    }
  }
  [_video clearPicture];
  _radio->watch(mhz*1e6, _system.indexOfSelectedItem > 0 ? kp::Kind::Hdz : kp::Kind::Analog,
                _system.indexOfSelectedItem == 2);
}
- (void)refresh:(NSTimer *)timer {
  if (_state == State::Preview) {
    _status.stringValue = [NSString stringWithFormat:@"Preview · Synthetic NTSC · 20 MS/s · %u fields decoded", _frames.load()];
    return;
  }
  if (_state != State::Live) return;
  const auto json = _radio->status_json();
  if (_diagnostics) {
    std::fprintf(stdout, "%.*s,\"app_active\":%s,\"window_visible\":%s,\"capture_activity\":%s,\"uptime\":%.3f}\n",
                 int(json.size() - 1), json.c_str(), NSApp.active ? "true" : "false",
                 (_window.occlusionState & NSWindowOcclusionStateVisible) ? "true" : "false",
                 _receiverActivity ? "true" : "false",
                 NSProcessInfo.processInfo.systemUptime);
    if (std::fflush(stdout) == EOF) _diagnostics = NO;
  }
  NSDictionary *s = [NSJSONSerialization JSONObjectWithData:[NSData dataWithBytes:json.data() length:json.size()] options:0 error:nil];
  if (!s) return;
  if ([s[@"rx_state"] isEqual:@"lost"] || [s[@"rx_state"] isEqual:@"error"]) {
    [self closeWithMessage:[NSString stringWithFormat:@"Receiver disconnected. %@  Click Connect to retry.", s[@"rx_error"] ?: @""]];
    return;
  }
  _scanning = [s[@"mode"] isEqual:@"scan"];
  _scan.title = _scanning ? @"Stop scan" : @"Scan";
  NSArray *pilots = s[@"pilots"];
  // Rebuild only when channels or their order change, leaving the open menu in place between updates.
  NSMutableArray *titles = [NSMutableArray arrayWithObject:@"Found channels"];
  for (NSDictionary *p in pilots)
    [titles addObject:[NSString stringWithFormat:@"%@ · %.1f MHz · %@", p[@"name"], [p[@"mhz"] doubleValue],
                                    [p[@"kind"] isEqual:@"hdzero"] ? @"HDZero" : @"Analog"]];
  if (![_pilots.itemTitles isEqual:titles]) {
    NSString *was = _pilots.titleOfSelectedItem;
    [_pilots removeAllItems];
    [_pilots addItemsWithTitles:titles];
    for (NSUInteger i = 0; i < pilots.count; ++i) [_pilots itemAtIndex:i + 1].representedObject = pilots[i];
    if (was) [_pilots selectItemWithTitle:was];
  }
  _pilots.enabled = pilots.count > 0;
  NSDictionary *w = s[@"watch"];
  if (_scanning) {
    _status.stringValue = [NSString stringWithFormat:@"Scanning · Step %@ of %@ · %lu found", s[@"scan_step"], s[@"scan_steps"], (unsigned long)pilots.count];
  } else if (w) {
    _status.stringValue = [NSString stringWithFormat:@"%@ · %.1f MHz · %@ · %.0f fps · %@ drops · USB %@",
      [w[@"kind"] isEqual:@"hdzero"] ? @"HDZero" : @"Analog", [w[@"mhz"] doubleValue],
      [w[@"locked"] boolValue] ? @"Locked" : @"Acquiring", [w[@"fps"] doubleValue], w[@"dropped"], w[@"usb"]];
  } else {
    _status.stringValue = pilots.count ? @"USB 3 connected · Choose a channel to watch." :
                                        @"USB 3 connected · No signals found. Scan again or tune a channel.";
  }
  hdz::Osd osd{};
  uint32_t generation = 0;
  if ([w[@"kind"] isEqual:@"hdzero"] && [w[@"locked"] boolValue]) generation = _radio->osd(osd);
  [_video updateOsd:osd generation:generation];
}
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)app { return YES; }
- (void)applicationWillTerminate:(NSNotification *)note {
  [_timer invalidate];
  _stopPreview = true;
  dispatch_sync(_io, ^{ self->_radio.reset(); });
  [self endReceiverActivity];
}
@end

int main() {
  @autoreleasepool {
    NSApplication *app = NSApplication.sharedApplication;
    [app setActivationPolicy:NSApplicationActivationPolicyRegular];
    __attribute__((objc_precise_lifetime)) ReceiverWindow *delegate = [ReceiverWindow new];
    app.delegate = delegate;
    [app run];
  }
  return 0;
}
