// The Quest's scene for com.kepyur.app.QuestXr: one thread makes the XrScreen and runs its frames;
// it tells QuestActivity when the layers' surfaces are there (onXrSurfaces), when the menu is asked
// for (onXrMenu) and when the session is over (onXrEnded).
#include <android/log.h>
#include <jni.h>

#include <atomic>
#include <mutex>
#include <thread>

#include "quest/xr_screen.hpp"

#define LOG(...) __android_log_print(ANDROID_LOG_INFO, "kepyur", __VA_ARGS__)

void kepyur_layer_screen(float ms);   // kepyur_jni.cpp: the picture layer's "screen" latency stage

namespace {
JavaVM* g_vm = nullptr;
jobject g_activity = nullptr;   // global ref, the XR thread's
std::thread g_thread;
std::atomic<bool> g_stop{false}, g_passthrough{false};
std::mutex g_m;                            // g_screen and the view it is given
quest::XrScreen* g_screen = nullptr;       // while the XR thread runs it
bool g_view_pt = false;
float g_view_deg = 40, g_view_m = 1;
int g_fps = 0;
bool g_wide = false;

void call(JNIEnv* env, const char* name, const char* sig, jobject a = nullptr, jobject b = nullptr) {
    jclass c = env->GetObjectClass(g_activity);
    jmethodID m = env->GetMethodID(c, name, sig);
    if (m) env->CallVoidMethod(g_activity, m, a, b);
    if (env->ExceptionCheck()) { env->ExceptionDescribe(); env->ExceptionClear(); }
    env->DeleteLocalRef(c);
}

void run() {
    JNIEnv* env = nullptr;
    if (g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return;
    {
        quest::XrScreen screen;   // destroyed while still attached
        if (screen.init(g_vm, g_activity)) {
            {
                std::lock_guard<std::mutex> l(g_m);
                screen.set_view(g_view_pt, g_view_deg, g_view_m);
                screen.follow_video(g_fps, g_wide);
                g_passthrough = screen.passthrough_available();
                g_screen = &screen;
            }
            call(env, "onXrSurfaces", "(Landroid/view/Surface;Landroid/view/Surface;)V", screen.picture_surface(),
                 screen.overlay_surface());
            while (!g_stop && screen.frame()) {
                kepyur_layer_screen(screen.screen_ms());
                if (screen.take_menu()) call(env, "onXrMenu", "()V");
            }
            std::lock_guard<std::mutex> l(g_m);
            g_screen = nullptr;
        } else {
            LOG("xr: no scene on this headset");
        }
    }
    if (!g_stop) call(env, "onXrEnded", "()V");   // over by itself: the activity goes
    env->DeleteGlobalRef(g_activity);
    g_activity = nullptr;
    g_vm->DetachCurrentThread();
}
}  // namespace

extern "C" {

JNIEXPORT jboolean JNICALL Java_com_kepyur_app_QuestXr_start(JNIEnv* env, jclass, jobject activity) {
    if (g_thread.joinable()) return JNI_FALSE;
    env->GetJavaVM(&g_vm);
    g_activity = env->NewGlobalRef(activity);
    g_stop = false;
    g_thread = std::thread(run);
    return JNI_TRUE;
}

JNIEXPORT void JNICALL Java_com_kepyur_app_QuestXr_stop(JNIEnv*, jclass) {
    g_stop = true;
    if (g_thread.joinable()) g_thread.join();
}

JNIEXPORT void JNICALL Java_com_kepyur_app_QuestXr_setView(JNIEnv*, jclass, jboolean passthrough, jfloat deg, jfloat m) {
    std::lock_guard<std::mutex> l(g_m);
    g_view_pt = passthrough;
    g_view_deg = deg;
    g_view_m = m;
    if (g_screen) g_screen->set_view(passthrough, deg, m);
}

JNIEXPORT void JNICALL Java_com_kepyur_app_QuestXr_followVideo(JNIEnv*, jclass, jint fps, jboolean wide) {
    std::lock_guard<std::mutex> l(g_m);
    g_fps = fps;
    g_wide = wide;
    if (g_screen) g_screen->follow_video(fps, wide);
}

JNIEXPORT jboolean JNICALL Java_com_kepyur_app_QuestXr_passthroughAvailable(JNIEnv*, jclass) { return g_passthrough; }

}  // extern "C"
