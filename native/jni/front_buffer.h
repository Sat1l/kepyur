// kepyur screen: front-buffer drawing. The window surface is made
// single-buffered (EGL_KHR_mutable_render_buffer: the buffer queue in shared-buffer mode), so a frame is drawn
// straight into the buffer the display scans out, with no queue and no compositor frame in between. Each swap after
// that hands the compositor that one buffer again, with nothing to wait for, so that it and the display know it has
// changed. The price is tearing where the scan passes the drawing.
//
// Not EGL_ANDROID_front_buffer_auto_refresh, where that can be helped (fpvDROID's finding, 7b215f0). With it, Android
// drops every swap after the first (libgui's Surface::queueBuffer), and the compositor takes the buffer at every
// refresh instead, but as a frame with nothing changed (no damage): a display that skips such frames holds the
// picture until something else on the screen changes (a Pixel 10 Pro XL: the picture stood still until a tap). EGL
// lets a driver do nothing at all on a single-buffered swap, though, so the first swaps are checked by the window's
// frame number; where they do not reach the compositor, front-buffer drawing is started again with auto refresh.
#pragma once
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <android/native_window.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <utility>

#include "log.h"

namespace kp {

// All on the render thread. up() on a window; where it returns false, nothing of EGL is left on the window and the
// caller draws as before (ANativeWindow_lock). After a draw, swaps_lost(): up() again.
class FrontBuffer {
public:
  ~FrontBuffer() { down(); }
  bool on() const { return _surf != EGL_NO_SURFACE; }

  bool up(ANativeWindow *win) {
    down();
    if (_dpy == EGL_NO_DISPLAY) {
      _dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
      if (_dpy == EGL_NO_DISPLAY || !eglInitialize(_dpy, nullptr, nullptr)) {
        _dpy = EGL_NO_DISPLAY;
        return false;
      }
    }
    if (!has(_dpy, "EGL_KHR_mutable_render_buffer")) {
      KP_LOGI("screen: no front-buffer drawing (EGL has no EGL_KHR_mutable_render_buffer)");
      return false;
    }
    const EGLint attr[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT | EGL_MUTABLE_RENDER_BUFFER_BIT_KHR,
                           EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                           EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
    EGLConfig cfg;
    EGLint n = 0;
    if (!eglChooseConfig(_dpy, attr, &cfg, 1, &n) || n < 1) {
      KP_LOGI("screen: no front-buffer drawing (no EGL config can be single-buffered)");
      return false;
    }
    const EGLint ctx_attr[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    _ctx = eglCreateContext(_dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
    EGLint format = 0;
    eglGetConfigAttrib(_dpy, cfg, EGL_NATIVE_VISUAL_ID, &format);
    ANativeWindow_setBuffersGeometry(win, 0, 0, format);  // the window's own size: the quad scales the picture
    _surf = _ctx == EGL_NO_CONTEXT ? EGL_NO_SURFACE : eglCreateWindowSurface(_dpy, cfg, win, nullptr);
    if (_surf == EGL_NO_SURFACE || !eglMakeCurrent(_dpy, _surf, _surf, _ctx) ||
        !eglSurfaceAttrib(_dpy, _surf, EGL_RENDER_BUFFER, EGL_SINGLE_BUFFER)) {
      KP_LOGW("screen: front-buffer drawing failed to start (0x%x)", eglGetError());
      down();
      return false;
    }
    // the window's frame number, to see the swaps reach the compositor (timestamps on, as fpvDROID's screen has them)
    _next_id = has(_dpy, "EGL_ANDROID_get_frame_timestamps")
                   ? reinterpret_cast<PFNEGLGETNEXTFRAMEIDANDROIDPROC>(eglGetProcAddress("eglGetNextFrameIdANDROID"))
                   : nullptr;
    if (_next_id) eglSurfaceAttrib(_dpy, _surf, EGL_TIMESTAMPS_ANDROID, EGL_TRUE);
    // auto refresh once the swaps were lost, and where whether they reach the compositor cannot be seen (as before).
    // Set either way: the window keeps it from a surface before this one.
    const bool ask_refresh = _auto_refresh || frame_number() == 0;
    const bool refresh = has(_dpy, "EGL_ANDROID_front_buffer_auto_refresh") &&
                         eglSurfaceAttrib(_dpy, _surf, EGL_FRONT_BUFFER_AUTO_REFRESH_ANDROID,
                                          ask_refresh ? EGL_TRUE : EGL_FALSE) &&
                         ask_refresh;
    // single-buffered from the next swap on: of a black screen
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    eglSwapBuffers(_dpy, _surf);
    EGLint buffer = 0;
    eglQueryContext(_dpy, _ctx, EGL_RENDER_BUFFER, &buffer);
    if (buffer != EGL_SINGLE_BUFFER || !gl_up()) {
      KP_LOGI("screen: no front-buffer drawing (%s)", buffer != EGL_SINGLE_BUFFER ? "the surface stayed double-buffered" : "GL setup failed");
      down();
      return false;
    }
    KP_LOGI("screen: front-buffer drawing on (compositor auto refresh %s)", refresh ? "on" : "off");
    if (!ask_refresh) {  // from here on each swap should move the window's frame number on: see that it does
      _frame0 = frame_number();
      _unchecked = kChecks;
    }
    return true;
  }

  // Lines y0 <= y < y1 of the w x h RGBX frame (px: all of it) to their part of the surface, the frame being over
  // the whole of it; done drawing on return. False: the surface is gone (down()).
  bool draw(const uint8_t *px, int w, int h, int y0, int y1) {
    if (w != _tw || h != _th) {
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
      _tw = w;
      _th = h;
      y0 = 0, y1 = h;
    } else {
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, y0, w, y1 - y0, GL_RGBA, GL_UNSIGNED_BYTE, px + static_cast<size_t>(y0) * w * 4);
    }
    EGLint sw = 1, sh = 1;
    eglQuerySurface(_dpy, _surf, EGL_WIDTH, &sw);
    eglQuerySurface(_dpy, _surf, EGL_HEIGHT, &sh);
    glViewport(0, 0, sw, sh);
    // from a line above the first: the filter mixed the old first line into the screen rows of that one
    const int top = std::max(y0 - 1, 0) * sh / h, bottom = (y1 * sh + h - 1) / h;
    glScissor(0, sh - bottom, sw, bottom - top);  // (GL counts rows from the bottom)
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();  // then it is in the buffer the display shows
    if (eglSwapBuffers(_dpy, _surf)) {  // single buffer: tells the compositor it changed
      swapped();
      return true;
    }
    KP_LOGW("screen: front-buffer draw failed (0x%x)", eglGetError());
    down();
    return false;
  }

  void down() {
    if (_dpy == EGL_NO_DISPLAY) return;
    eglMakeCurrent(_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);  // the texture and program go with the context
    if (_surf != EGL_NO_SURFACE) eglDestroySurface(_dpy, _surf);  // the window is free for ANativeWindow_lock again
    if (_ctx != EGL_NO_CONTEXT) eglDestroyContext(_dpy, _ctx);
    _surf = EGL_NO_SURFACE;
    _ctx = EGL_NO_CONTEXT;
    _tw = _th = 0;
    _next_id = nullptr;
    _lost = false;
    _unchecked = 0;
  }

  // The first swaps after up() did not reach the compositor (the frame number stayed where it was): the display may
  // then show nothing new. up() again: from then on it asks for auto refresh.
  bool swaps_lost() const { return _lost; }

private:
  static constexpr int kChecks = 8;  // swaps without the frame number moving that make them lost

  // The number the window's next queued frame gets; 0: not known. A swap that reaches the compositor moves it on.
  uint64_t frame_number() const {
    EGLuint64KHR id = 0;
    return _next_id && _next_id(_dpy, _surf, &id) ? id : 0;
  }

  void swapped() {
    if (_unchecked == 0) return;
    const uint64_t f = frame_number();
    if (f != 0 && f != _frame0) {
      _unchecked = 0;
      KP_LOGI("screen: front-buffer drawing: each swap goes to the compositor");
    } else if (--_unchecked == 0) {
      _lost = _auto_refresh = true;
      KP_LOGW("screen: front-buffer drawing: %d swaps did not reach the compositor (next frame %llu): again, with "
              "auto refresh", kChecks, static_cast<unsigned long long>(f));
    }
  }

  static bool has(EGLDisplay dpy, const char *name) {
    const char *all = eglQueryString(dpy, EGL_EXTENSIONS);
    const size_t n = std::strlen(name);
    for (const char *p = all; p && (p = std::strstr(p, name)); p += n)
      if ((p == all || p[-1] == ' ') && (p[n] == ' ' || p[n] == 0)) return true;
    return false;
  }

  // One texture, one full-screen triangle (frame row 0 at the top).
  bool gl_up() {
    static const char *vs =
        "attribute vec2 p; varying vec2 uv;\n"
        "void main() { uv = vec2(p.x + 1.0, 1.0 - p.y) * 0.5; gl_Position = vec4(p, 0.0, 1.0); }\n";
    static const char *fs =
        "precision mediump float; varying vec2 uv; uniform sampler2D t;\n"
        "void main() { gl_FragColor = vec4(texture2D(t, uv).rgb, 1.0); }\n";
    const GLuint prog = glCreateProgram();
    for (auto [type, src] : {std::pair{GL_VERTEX_SHADER, vs}, std::pair{GL_FRAGMENT_SHADER, fs}}) {
      const GLuint s = glCreateShader(type);
      glShaderSource(s, 1, &src, nullptr);
      glCompileShader(s);
      glAttachShader(prog, s);
      glDeleteShader(s);
    }
    glBindAttribLocation(prog, 0, "p");
    glLinkProgram(prog);
    GLint ok = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) return false;
    glUseProgram(prog);
    glEnable(GL_SCISSOR_TEST);  // draw() says where
    static const GLfloat tri[] = {-1, -1, 3, -1, -1, 3};
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, tri);  // client-side array: the context keeps the pointer
    GLuint tex;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return glGetError() == GL_NO_ERROR;
  }

  EGLDisplay _dpy = EGL_NO_DISPLAY;
  EGLContext _ctx = EGL_NO_CONTEXT;
  EGLSurface _surf = EGL_NO_SURFACE;
  int _tw = 0, _th = 0;
  PFNEGLGETNEXTFRAMEIDANDROIDPROC _next_id = nullptr;
  bool _auto_refresh = false;  // the compositor takes the buffer at every refresh: once swaps were lost, for good
  bool _lost = false;          // swaps_lost
  int _unchecked = 0;          // swaps left to see the frame number move in (0: none are checked)
  uint64_t _frame0 = 0;        // the window's next frame number once front-buffer drawing was on
};

}  // namespace kp
