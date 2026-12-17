// From kestrel-gnd (platform/quest), by its author; licensed GPL-2.0 here as part of Kepyur.
#pragma once
// The Quest's screen: OpenXR, two quads fixed to the head (VIEW space), as goggles show a picture.
// Under, the picture: an Android-surface swapchain the radio's Renderer draws into
// (Native.setSurface). Over it, the overlay: another, which a VirtualDisplay showing the phone's
// own views draws into (QuestActivity). The compositor reads both itself: no frame of ours copies.
//
// One thread makes it and calls frame(); set_view, follow_video and take_menu from any thread.
#include <jni.h>

#include <memory>

namespace quest {

class XrScreen {
  public:
    XrScreen();
    ~XrScreen();   // on the thread that made it, attached to the JVM
    // OpenXR for the activity: false (logged) if it, or a surface swapchain, cannot be had.
    bool init(JavaVM* vm, jobject activity);
    // The two layers' Surfaces (global refs, 1920 x 1080), made by init.
    jobject picture_surface() const;
    jobject overlay_surface() const;
    // One frame: the runtime's events, then the layers. False once the session is over (the user
    // quit the app) or failed. Sleeps 10 ms while the session is not running (Home, headset off).
    bool frame();
    // Passthrough around the picture or black, how wide the picture is in the view (degrees) and
    // how far (m); from the next frame.
    void set_view(bool passthrough, float size_deg, float distance_m);
    // The camera's rate (pictures a second, 0: not known): the headset's refresh follows it. wide: its
    // picture is 16:9, not 4:3 (view_size.hpp).
    void follow_video(int fps, bool wide);
    // From a picture posted to its layer until the panel lights it (ms, from one headset's measurement; 0 before
    // the first frame): the latency's "screen" stage.
    float screen_ms() const;
    // The left hand pinched with its palm toward the eyes, or the left controller's menu button:
    // true once per gesture or press.
    bool take_menu();
    // Whether the headset has passthrough; fixed once init has returned.
    bool passthrough_available() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

}  // namespace quest
