// From kestrel-gnd (platform/quest), by its author; licensed GPL-2.0 here as part of Kepyur.
#include "quest/xr_screen.hpp"

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/log.h>
#include <unistd.h>
#define XR_USE_PLATFORM_ANDROID
#define XR_USE_GRAPHICS_API_OPENGL_ES
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <vector>

#include "log.h"
#include "quest/menu_gesture.hpp"
#include "quest/refresh_rate.hpp"
#include "quest/view_size.hpp"

// (kepyur.log too: the Quest's logcat keeps about a minute, and the session's states are wanted beside a stream fault)
#define LOG(...) KP_LOGI(__VA_ARGS__)

namespace quest {

namespace {
bool ok(XrResult r, const char* what) {
    if (XR_SUCCEEDED(r)) return true;
    LOG("xr: %s failed: %d", what, int(r));
    return false;
}
namespace pt = quest::pointer;
pt::V3 v3(const XrVector3f& v) { return {v.x, v.y, v.z}; }
pt::Q q4(const XrQuaternionf& q) { return {q.x, q.y, q.z, q.w}; }
constexpr int32_t kW = 1920, kH = 1080;   // both swapchains; a producer's own size is spread over them
}  // namespace

struct XrScreen::Impl {
    JavaVM* vm = nullptr;
    XrInstance instance = XR_NULL_HANDLE;
    XrSystemId system = XR_NULL_SYSTEM_ID;
    XrSession session = XR_NULL_HANDLE;
    XrSpace view = XR_NULL_HANDLE;
    XrSessionState state = XR_SESSION_STATE_UNKNOWN;
    bool running = false, exiting = false;
    EGLDisplay egl_display = EGL_NO_DISPLAY;
    EGLConfig egl_config = nullptr;
    EGLContext egl_context = EGL_NO_CONTEXT;
    EGLSurface egl_surface = EGL_NO_SURFACE;
    XrSwapchain picture = XR_NULL_HANDLE, overlay = XR_NULL_HANDLE;
    jobject picture_surface = nullptr, overlay_surface = nullptr;   // global refs
    // The refresh rates the runtime offers (XR_FB_display_refresh_rate; none: it cannot be asked)
    // and the one last asked for.
    std::vector<float> rates;
    RefreshHold hold;
    PFN_xrRequestDisplayRefreshRateFB request_rate = nullptr;
    PFN_xrPerfSettingsSetPerformanceLevelEXT set_perf = nullptr;   // null: XR_EXT_performance_settings not offered
    uint64_t frames = 0, rendered = 0;
    // From other threads.
    std::atomic<bool> view_passthrough{false}, menu_request{false};
    std::atomic<float> view_size{40}, view_distance{1};
    std::atomic<int> video_fps{0};
    std::atomic<bool> video_wide{false};
    std::atomic<float> screen_ms{0};
    // The left hand (XR_EXT_hand_tracking), for the gesture that opens the menu window.
    PFN_xrCreateHandTrackerEXT create_hand = nullptr;
    PFN_xrLocateHandJointsEXT locate_hand = nullptr;
    PFN_xrDestroyHandTrackerEXT destroy_hand = nullptr;
    XrHandTrackerEXT left_hand = XR_NULL_HANDLE;
    pt::MenuGesture gesture;
    // The left controller's menu button.
    XrActionSet actions = XR_NULL_HANDLE;
    XrAction menu = XR_NULL_HANDLE;
    bool menu_ok = false;
    // Passthrough (XR_FB_passthrough), paused while the view does not want it.
    bool passthrough_available = false, passthrough_running = false;
    XrPassthroughFB passthrough = XR_NULL_HANDLE;
    XrPassthroughLayerFB passthrough_layer = XR_NULL_HANDLE;
    PFN_xrPassthroughStartFB pt_start = nullptr;
    PFN_xrPassthroughPauseFB pt_pause = nullptr;
    PFN_xrPassthroughLayerResumeFB pt_layer_resume = nullptr;
    PFN_xrPassthroughLayerPauseFB pt_layer_pause = nullptr;
    PFN_xrDestroyPassthroughFB pt_destroy = nullptr;
    PFN_xrDestroyPassthroughLayerFB pt_layer_destroy = nullptr;

    bool make_egl();
    bool make_session();
    bool make_surfaces(JNIEnv* env);
    void make_hands();
    void make_actions();
    void make_passthrough();
    void handle_events();
    void hand_frame(XrTime t);
    void menu_frame();
};

XrScreen::XrScreen() : d_(new Impl) {}

XrScreen::~XrScreen() {
    Impl& d = *d_;
    JNIEnv* env = nullptr;
    if (d.vm && d.vm->GetEnv((void**)&env, JNI_VERSION_1_6) == JNI_OK) {
        if (d.picture_surface) env->DeleteGlobalRef(d.picture_surface);
        if (d.overlay_surface) env->DeleteGlobalRef(d.overlay_surface);
    }
    if (d.left_hand && d.destroy_hand) d.destroy_hand(d.left_hand);
    if (d.passthrough_layer && d.pt_layer_destroy) d.pt_layer_destroy(d.passthrough_layer);
    if (d.passthrough && d.pt_destroy) d.pt_destroy(d.passthrough);
    if (d.picture) xrDestroySwapchain(d.picture);
    if (d.overlay) xrDestroySwapchain(d.overlay);
    if (d.actions) xrDestroyActionSet(d.actions);
    if (d.view) xrDestroySpace(d.view);
    if (d.session) xrDestroySession(d.session);
    if (d.instance) xrDestroyInstance(d.instance);
    if (d.egl_display != EGL_NO_DISPLAY) {
        eglMakeCurrent(d.egl_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (d.egl_surface != EGL_NO_SURFACE) eglDestroySurface(d.egl_display, d.egl_surface);
        if (d.egl_context != EGL_NO_CONTEXT) eglDestroyContext(d.egl_display, d.egl_context);
        eglTerminate(d.egl_display);
    }
}

// The session needs a GLES binding, though nothing of ours draws: both layers are surfaces.
bool XrScreen::Impl::make_egl() {
    egl_display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!eglInitialize(egl_display, nullptr, nullptr)) return false;
    const EGLint attrs[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
                            EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLint n = 0;
    if (!eglChooseConfig(egl_display, attrs, &egl_config, 1, &n) || n < 1) return false;
    const EGLint ctx[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    egl_context = eglCreateContext(egl_display, egl_config, EGL_NO_CONTEXT, ctx);
    const EGLint pb[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
    egl_surface = eglCreatePbufferSurface(egl_display, egl_config, pb);
    return egl_context != EGL_NO_CONTEXT && egl_surface != EGL_NO_SURFACE &&
           eglMakeCurrent(egl_display, egl_surface, egl_surface, egl_context);
}

bool XrScreen::init(JavaVM* vm, jobject activity) {
    Impl& d = *d_;
    d.vm = vm;
    JNIEnv* env = nullptr;
    if (vm->GetEnv((void**)&env, JNI_VERSION_1_6) != JNI_OK) { LOG("xr: init off the JVM"); return false; }
    PFN_xrInitializeLoaderKHR init_loader = nullptr;
    xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR", (PFN_xrVoidFunction*)&init_loader);
    if (!init_loader) { LOG("xr: no xrInitializeLoaderKHR"); return false; }
    XrLoaderInitInfoAndroidKHR li{XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR};
    li.applicationVM = vm;
    li.applicationContext = activity;
    if (!ok(init_loader((const XrLoaderInitInfoBaseHeaderKHR*)&li), "loader init")) return false;

    uint32_t n_ext = 0;
    xrEnumerateInstanceExtensionProperties(nullptr, 0, &n_ext, nullptr);
    std::vector<XrExtensionProperties> have(n_ext, XrExtensionProperties{XR_TYPE_EXTENSION_PROPERTIES});
    xrEnumerateInstanceExtensionProperties(nullptr, n_ext, &n_ext, have.data());
    auto has = [&](const char* name) {
        return std::any_of(have.begin(), have.end(), [&](const auto& e) { return !strcmp(e.extensionName, name); });
    };
    // Both layers are surfaces the compositor turns over: without these two there is no picture.
    if (!has(XR_KHR_ANDROID_SURFACE_SWAPCHAIN_EXTENSION_NAME) || !has(XR_FB_COMPOSITION_LAYER_IMAGE_LAYOUT_EXTENSION_NAME)) {
        LOG("xr: no surface swapchains or image layout: no picture on this runtime");
        return false;
    }
    std::vector<const char*> exts = {XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME, XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME,
                                     XR_KHR_ANDROID_SURFACE_SWAPCHAIN_EXTENSION_NAME,
                                     XR_FB_COMPOSITION_LAYER_IMAGE_LAYOUT_EXTENSION_NAME};
    const bool hand_ext = has(XR_EXT_HAND_TRACKING_EXTENSION_NAME);
    if (hand_ext) exts.push_back(XR_EXT_HAND_TRACKING_EXTENSION_NAME);
    d.passthrough_available = has(XR_FB_PASSTHROUGH_EXTENSION_NAME);
    if (d.passthrough_available) exts.push_back(XR_FB_PASSTHROUGH_EXTENSION_NAME);
    const bool rate_ext = has(XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME);
    if (rate_ext) exts.push_back(XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME);
    const bool perf_ext = has(XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME);
    if (perf_ext) exts.push_back(XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME);
    LOG("xr: hand tracking %s, passthrough %s", hand_ext ? "available" : "NOT available",
        d.passthrough_available ? "available" : "NOT available");
    XrInstanceCreateInfoAndroidKHR ai{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR};
    ai.applicationVM = vm;
    ai.applicationActivity = activity;
    XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO};
    ci.next = &ai;
    strcpy(ci.applicationInfo.applicationName, "Kepyur");
    strcpy(ci.applicationInfo.engineName, "kepyur");
    ci.applicationInfo.apiVersion = XR_API_VERSION_1_0;
    ci.enabledExtensionCount = uint32_t(exts.size());
    ci.enabledExtensionNames = exts.data();
    if (!ok(xrCreateInstance(&ci, &d.instance), "create instance")) return false;
    if (perf_ext)
        xrGetInstanceProcAddr(d.instance, "xrPerfSettingsSetPerformanceLevelEXT", (PFN_xrVoidFunction*)&d.set_perf);
    LOG("xr: cpu level request %s", d.set_perf ? "available" : "NOT available");
    XrSystemGetInfo si{XR_TYPE_SYSTEM_GET_INFO};
    si.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    if (!ok(xrGetSystem(d.instance, &si, &d.system), "get system")) return false;
    if (!d.make_egl()) { LOG("xr: no EGL context"); return false; }
    if (!d.make_session()) return false;
    if (!d.make_surfaces(env)) return false;
    if (hand_ext) d.make_hands();
    d.make_actions();
    if (d.passthrough_available) d.make_passthrough();
    if (rate_ext) {
        PFN_xrEnumerateDisplayRefreshRatesFB list = nullptr;
        xrGetInstanceProcAddr(d.instance, "xrEnumerateDisplayRefreshRatesFB", (PFN_xrVoidFunction*)&list);
        xrGetInstanceProcAddr(d.instance, "xrRequestDisplayRefreshRateFB", (PFN_xrVoidFunction*)&d.request_rate);
        uint32_t n = 0;
        if (list && d.request_rate && XR_SUCCEEDED(list(d.session, 0, &n, nullptr))) {
            d.rates.resize(n);
            if (!ok(list(d.session, n, &n, d.rates.data()), "refresh rates")) d.rates.clear();
        }
    }
    char offered[128] = "";
    for (size_t i = 0, at = 0; i < d.rates.size() && at < sizeof offered; ++i)
        at += size_t(snprintf(offered + at, sizeof offered - at, " %.2f", d.rates[i]));
    LOG("xr: refresh rates offered:%s", d.rates.empty() ? " none (the headset's own is kept)" : offered);
    return true;
}

bool XrScreen::Impl::make_session() {
    PFN_xrGetOpenGLESGraphicsRequirementsKHR reqs_fn = nullptr;
    xrGetInstanceProcAddr(instance, "xrGetOpenGLESGraphicsRequirementsKHR", (PFN_xrVoidFunction*)&reqs_fn);
    XrGraphicsRequirementsOpenGLESKHR reqs{XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR};
    if (!reqs_fn || !ok(reqs_fn(instance, system, &reqs), "GLES requirements")) return false;
    XrGraphicsBindingOpenGLESAndroidKHR gb{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR};
    gb.display = egl_display;
    gb.config = egl_config;
    gb.context = egl_context;
    XrSessionCreateInfo sc{XR_TYPE_SESSION_CREATE_INFO};
    sc.next = &gb;
    sc.systemId = system;
    if (!ok(xrCreateSession(instance, &sc, &session), "create session")) return false;
    XrReferenceSpaceCreateInfo rs{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    rs.poseInReferenceSpace.orientation.w = 1;
    return ok(xrCreateReferenceSpace(session, &rs, &view), "VIEW space");
}

bool XrScreen::Impl::make_surfaces(JNIEnv* env) {
    PFN_xrCreateSwapchainAndroidSurfaceKHR create = nullptr;
    xrGetInstanceProcAddr(instance, "xrCreateSwapchainAndroidSurfaceKHR", (PFN_xrVoidFunction*)&create);
    // Meta's runtime takes only usage 0, format 0 and zero counts here; any other fails validation
    // with no word why (palianytsia's spike, 2026-10-31).
    XrSwapchainCreateInfo ci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    ci.width = kW;
    ci.height = kH;
    const auto make = [&](XrSwapchain& chain, jobject& global) {
        jobject surface = nullptr;
        if (!create || !ok(create(session, &ci, &chain, &surface), "surface swapchain") || !surface) return false;
        // Meta's runtime returns a global reference it owns (deleting it as local aborts ART, 2026-11-30):
        // ours is a reference of our own.
        global = env->NewGlobalRef(surface);
        return true;
    };
    return make(picture, picture_surface) && make(overlay, overlay_surface);
}

void XrScreen::Impl::make_hands() {
    xrGetInstanceProcAddr(instance, "xrCreateHandTrackerEXT", (PFN_xrVoidFunction*)&create_hand);
    xrGetInstanceProcAddr(instance, "xrLocateHandJointsEXT", (PFN_xrVoidFunction*)&locate_hand);
    xrGetInstanceProcAddr(instance, "xrDestroyHandTrackerEXT", (PFN_xrVoidFunction*)&destroy_hand);
    XrHandTrackerCreateInfoEXT hc{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT};
    hc.hand = XR_HAND_LEFT_EXT;
    hc.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;
    if (!create_hand || !ok(create_hand(session, &hc, &left_hand), "hand tracker")) left_hand = XR_NULL_HANDLE;
}

// The left controller's menu button (≡), for when controllers are in hand.
void XrScreen::Impl::make_actions() {
    XrActionSetCreateInfo asi{XR_TYPE_ACTION_SET_CREATE_INFO};
    strcpy(asi.actionSetName, "kepyur");
    strcpy(asi.localizedActionSetName, "Kepyur");
    if (!ok(xrCreateActionSet(instance, &asi, &actions), "action set")) return;
    XrActionCreateInfo aci{XR_TYPE_ACTION_CREATE_INFO};
    aci.actionType = XR_ACTION_TYPE_BOOLEAN_INPUT;
    strcpy(aci.actionName, "menu");
    strcpy(aci.localizedActionName, "Menu");
    if (!ok(xrCreateAction(actions, &aci, &menu), "menu action")) return;
    XrPath profile = XR_NULL_PATH, button = XR_NULL_PATH;
    xrStringToPath(instance, "/interaction_profiles/oculus/touch_controller", &profile);
    xrStringToPath(instance, "/user/hand/left/input/menu/click", &button);
    const XrActionSuggestedBinding binding{menu, button};
    XrInteractionProfileSuggestedBinding sb{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    sb.interactionProfile = profile;
    sb.countSuggestedBindings = 1;
    sb.suggestedBindings = &binding;
    if (!ok(xrSuggestInteractionProfileBindings(instance, &sb), "menu binding")) return;
    XrSessionActionSetsAttachInfo at{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
    at.countActionSets = 1;
    at.actionSets = &actions;
    menu_ok = ok(xrAttachSessionActionSets(session, &at), "attach actions");
}

void XrScreen::Impl::make_passthrough() {
    PFN_xrCreatePassthroughFB create = nullptr;
    PFN_xrCreatePassthroughLayerFB create_layer = nullptr;
    xrGetInstanceProcAddr(instance, "xrCreatePassthroughFB", (PFN_xrVoidFunction*)&create);
    xrGetInstanceProcAddr(instance, "xrCreatePassthroughLayerFB", (PFN_xrVoidFunction*)&create_layer);
    xrGetInstanceProcAddr(instance, "xrPassthroughStartFB", (PFN_xrVoidFunction*)&pt_start);
    xrGetInstanceProcAddr(instance, "xrPassthroughPauseFB", (PFN_xrVoidFunction*)&pt_pause);
    xrGetInstanceProcAddr(instance, "xrPassthroughLayerResumeFB", (PFN_xrVoidFunction*)&pt_layer_resume);
    xrGetInstanceProcAddr(instance, "xrPassthroughLayerPauseFB", (PFN_xrVoidFunction*)&pt_layer_pause);
    xrGetInstanceProcAddr(instance, "xrDestroyPassthroughFB", (PFN_xrVoidFunction*)&pt_destroy);
    xrGetInstanceProcAddr(instance, "xrDestroyPassthroughLayerFB", (PFN_xrVoidFunction*)&pt_layer_destroy);
    XrPassthroughCreateInfoFB pc{XR_TYPE_PASSTHROUGH_CREATE_INFO_FB};   // made paused
    XrPassthroughLayerCreateInfoFB lc{XR_TYPE_PASSTHROUGH_LAYER_CREATE_INFO_FB};
    lc.purpose = XR_PASSTHROUGH_LAYER_PURPOSE_RECONSTRUCTION_FB;
    passthrough_available = create && create_layer && pt_start && pt_pause && pt_layer_resume && pt_layer_pause &&
                            ok(create(session, &pc, &passthrough), "passthrough");
    if (passthrough_available) {
        lc.passthrough = passthrough;
        passthrough_available = ok(create_layer(session, &lc, &passthrough_layer), "passthrough layer");
    }
    if (!passthrough_available) LOG("xr: passthrough NOT available");
}

jobject XrScreen::picture_surface() const { return d_->picture_surface; }
jobject XrScreen::overlay_surface() const { return d_->overlay_surface; }

void XrScreen::follow_video(int fps, bool wide) { d_->video_fps = fps, d_->video_wide = wide; }
float XrScreen::screen_ms() const { return d_->screen_ms; }

void XrScreen::set_view(bool passthrough, float size_deg, float distance_m) {
    d_->view_passthrough = passthrough;
    d_->view_size = size_deg;
    d_->view_distance = distance_m;
}

bool XrScreen::take_menu() { return d_->menu_request.exchange(false); }

bool XrScreen::passthrough_available() const { return d_->passthrough_available; }

void XrScreen::Impl::handle_events() {
    XrEventDataBuffer e{XR_TYPE_EVENT_DATA_BUFFER};
    while (xrPollEvent(instance, &e) == XR_SUCCESS) {
        if (e.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
            state = reinterpret_cast<XrEventDataSessionStateChanged&>(e).state;
            LOG("xr: session state %d", int(state));
            if (state == XR_SESSION_STATE_READY) {
                XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO};
                bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                running = ok(xrBeginSession(session, &bi), "begin session");
                hold = {};   // a session begun again is asked again
                // Unasked, Horizon picks the CPU level by utilization and runs cpu3-5 at 1.38-1.92 GHz, 90-100 %
                // busy under the radio's threads (2.4 cores of the app's three): blocks dropped at each step down.
                if (running && set_perf)
                    ok(set_perf(session, XR_PERF_SETTINGS_DOMAIN_CPU_EXT, XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT),
                       "cpu level sustained high");
            } else if (state == XR_SESSION_STATE_STOPPING) {
                xrEndSession(session);
                running = false;
            } else if (state == XR_SESSION_STATE_EXITING || state == XR_SESSION_STATE_LOSS_PENDING) {
                exiting = true;
            }
        } else if (e.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
            exiting = true;
        } else if (e.type == XR_TYPE_EVENT_DATA_DISPLAY_REFRESH_RATE_CHANGED_FB) {
            const auto& c = reinterpret_cast<XrEventDataDisplayRefreshRateChangedFB&>(e);
            LOG("xr: refresh %.2f -> %.2f Hz", c.fromDisplayRefreshRate, c.toDisplayRefreshRate);
        }
        e = XrEventDataBuffer{XR_TYPE_EVENT_DATA_BUFFER};
    }
}

// The left hand's open gesture, seen from the eyes (VIEW space). The runtime gives hands only while
// the session has input focus: none while Horizon's pointer is on the menu window, so the gesture
// opens it and cannot close it.
void XrScreen::Impl::hand_frame(XrTime t) {
    pt::GestureHand in;
    XrHandJointLocationEXT joints[XR_HAND_JOINT_COUNT_EXT];
    XrHandJointLocationsEXT jl{XR_TYPE_HAND_JOINT_LOCATIONS_EXT};
    jl.jointCount = XR_HAND_JOINT_COUNT_EXT;
    jl.jointLocations = joints;
    XrHandJointsLocateInfoEXT li{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT};
    li.baseSpace = view;
    li.time = t;
    if (left_hand && locate_hand && state == XR_SESSION_STATE_FOCUSED && XR_SUCCEEDED(locate_hand(left_hand, &li, &jl)) &&
        jl.isActive) {
        auto valid = [&](int j) {
            return (joints[j].locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) &&
                   (joints[j].locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT);
        };
        if (valid(XR_HAND_JOINT_THUMB_TIP_EXT) && valid(XR_HAND_JOINT_INDEX_TIP_EXT) && valid(XR_HAND_JOINT_PALM_EXT)) {
            in.valid = true;
            in.thumb_tip = v3(joints[XR_HAND_JOINT_THUMB_TIP_EXT].pose.position);
            in.index_tip = v3(joints[XR_HAND_JOINT_INDEX_TIP_EXT].pose.position);
            in.palm = {q4(joints[XR_HAND_JOINT_PALM_EXT].pose.orientation), v3(joints[XR_HAND_JOINT_PALM_EXT].pose.position)};
        }
    }
    if (gesture.update(in, {})) {
        menu_request = true;
        LOG("xr: open gesture");
    }
}

void XrScreen::Impl::menu_frame() {
    if (!menu_ok || state != XR_SESSION_STATE_FOCUSED) return;
    const XrActiveActionSet active{actions, XR_NULL_PATH};
    XrActionsSyncInfo si{XR_TYPE_ACTIONS_SYNC_INFO};
    si.countActiveActionSets = 1;
    si.activeActionSets = &active;
    if (XR_FAILED(xrSyncActions(session, &si))) return;
    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
    gi.action = menu;
    XrActionStateBoolean st{XR_TYPE_ACTION_STATE_BOOLEAN};
    if (XR_SUCCEEDED(xrGetActionStateBoolean(session, &gi, &st)) && st.isActive && st.changedSinceLastSync && st.currentState) {
        menu_request = true;
        LOG("xr: menu button");
    }
}

bool XrScreen::frame() {
    Impl& d = *d_;
    if (!d.session) return false;
    d.handle_events();
    if (d.exiting) return false;
    if (!d.running) { usleep(10000); return true; }
    XrFrameWaitInfo wi{XR_TYPE_FRAME_WAIT_INFO};
    XrFrameState fs{XR_TYPE_FRAME_STATE};
    if (!ok(xrWaitFrame(d.session, &wi, &fs), "wait frame")) return false;
    // The "screen" stage: half a refresh, the mean wait for the compositor to take the layer's newest picture, then
    // from its take to the panel lit. The compositor takes once a refresh on its own clock, whatever our frame
    // does (its wait-to-lit lead, 14-17 ms, was used here before and read 2.6 ms too long at 120 Hz). Take to
    // predicted display time, measured on a Quest 3S 2026-12-15 by posting stamped pictures 8500 times a second
    // and seeing which the compositor kept: 12.05 ms at 72 Hz, 12.06 at 90, 11.5 at 120 (logcat's VrApi CFL agrees).
    // shortcut: one headset's figures, and the runtime's predicted time for "lit": measure again
    // (logs/20261215-quest-latency-probe/probe.patch) on another headset, or with a camera if it has to be exact
    const float period_ms = float(fs.predictedDisplayPeriod) * 1e-6f;
    const float screen_ms = period_ms / 2 + (period_ms < 10 ? 11.5f : 12.05f);
    if (period_ms > 0) d.screen_ms = screen_ms;
    XrFrameBeginInfo bi{XR_TYPE_FRAME_BEGIN_INFO};
    if (!ok(xrBeginFrame(d.session, &bi), "begin frame")) return false;

    const int fps = d.video_fps;
    // asked once: a refusal is logged, not repeated every frame
    const float want = d.hold.next(refresh_for(d.rates, fps), double(fs.predictedDisplayTime) * 1e-9);
    if (want > 0 && d.request_rate) {
        LOG("xr: refresh %.2f Hz asked for the video's %d fps", want, fps);
        ok(d.request_rate(d.session, want), "refresh rate request");
    }

    const float distance = d.view_distance;
    const Quads q = quads(d.view_size, distance, d.video_wide);
    XrPosef pose{};
    pose.orientation.w = 1;
    pose.position.z = -distance;
    // A producer's surface holds its rows top down; the compositor reads them bottom up.
    XrCompositionLayerImageLayoutFB flip{XR_TYPE_COMPOSITION_LAYER_IMAGE_LAYOUT_FB};
    flip.flags = XR_COMPOSITION_LAYER_IMAGE_LAYOUT_VERTICAL_FLIP_BIT_FB;
    XrCompositionLayerQuad picture{XR_TYPE_COMPOSITION_LAYER_QUAD};
    picture.next = &flip;
    picture.space = d.view;
    picture.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    picture.subImage.swapchain = d.picture;
    picture.subImage.imageRect = {{0, 0}, {kW, kH}};
    picture.pose = pose;
    picture.size = {q.pic_w, q.pic_h};
    XrCompositionLayerQuad overlay = picture;
    // Android's composition is premultiplied: no UNPREMULTIPLIED bit.
    overlay.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
    overlay.subImage.swapchain = d.overlay;
    overlay.size = {q.ov_w, q.ov_h};

    // Passthrough behind it all, running only while wanted.
    const bool want_passthrough = d.passthrough_available && d.view_passthrough;
    if (want_passthrough != d.passthrough_running) {
        if (want_passthrough) {
            d.passthrough_running = ok(d.pt_start(d.passthrough), "passthrough start") &&
                                    ok(d.pt_layer_resume(d.passthrough_layer), "passthrough resume");
        } else {
            d.pt_layer_pause(d.passthrough_layer);
            d.pt_pause(d.passthrough);
            d.passthrough_running = false;
        }
        LOG("xr: passthrough %s", d.passthrough_running ? "on" : "off");
    }
    XrCompositionLayerPassthroughFB room{XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB};
    room.flags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
    room.layerHandle = d.passthrough_layer;

    d.hand_frame(fs.predictedDisplayTime);
    d.menu_frame();

    const XrCompositionLayerBaseHeader* layers[3];
    uint32_t count = 0;
    if (fs.shouldRender) {
        if (d.passthrough_running) layers[count++] = (XrCompositionLayerBaseHeader*)&room;
        layers[count++] = (XrCompositionLayerBaseHeader*)&picture;
        layers[count++] = (XrCompositionLayerBaseHeader*)&overlay;
        ++d.rendered;
    }
    XrFrameEndInfo ei{XR_TYPE_FRAME_END_INFO};
    ei.displayTime = fs.predictedDisplayTime;
    ei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    ei.layerCount = count;
    ei.layers = layers;
    if (++d.frames % 360 == 1)
        LOG("xr: frame %llu, rendered %llu, layers %u, picture %.0f° at %.1f m, %.2f Hz, screen stage %.1f ms",
            (unsigned long long)d.frames, (unsigned long long)d.rendered, count, double(d.view_size), double(distance),
            period_ms > 0 ? double(1000 / period_ms) : 0.0, double(screen_ms));
    return ok(xrEndFrame(d.session, &ei), "end frame");
}

}  // namespace quest
