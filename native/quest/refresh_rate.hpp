// From kestrel-gnd (platform/quest), by its author; licensed GPL-2.0 here as part of Kepyur.
#pragma once
// The display refresh for the video's rate (the goggles' Screen Mode Auto): the Quest's (xr_screen), and the phone's
// window mode (kepyur_jni Native.refreshFor).
#include <algorithm>
#include <cmath>
#include <vector>

namespace quest {

// The rate to ask of the headset for a camera of `fps` pictures a second,
// out of those it offers: the highest that is a whole multiple of it (each
// picture up for the same number of refreshes; the highest, as the
// compositor's lead is counted in frames). No multiple offered: the highest.
// 0: nothing to ask (no rate known, none offered).
inline float refresh_for(const std::vector<float>& offered, int fps) {
    if (fps <= 0) return 0;
    float multiple = 0, top = 0;
    for (const float r : offered) {
        top = std::max(top, r);
        const float k = r / float(fps);   // offered rates are 72.00001, 120.00001...
        if (std::round(k) >= 1 && std::fabs(k - std::round(k)) < 0.01f) multiple = std::max(multiple, r);
    }
    return multiple > 0 ? multiple : top;
}

// A change of rate waits until the same new rate has been wanted for hold_s. The video's measured rate dips
// for a second or two when the signal does (48, 18, 25 a second: 96, 90, 100 Hz wanted, then 120 again), and
// each change of refresh is a hitch of its own: 14 in ten minutes of one flight (2026-12-01).
struct RefreshHold {
    float asked = 0, pending = 0;
    double since = 0;
    // The rate to ask for now, once, or 0: nothing to ask. `now` in seconds.
    float next(float want, double now, double hold_s = 3) {
        if (want <= 0 || want == asked) {
            pending = 0;
            return 0;
        }
        if (asked == 0) return asked = want;   // the first: there is nothing to hold
        if (want != pending) {
            pending = want;
            since = now;
            return 0;
        }
        if (now - since < hold_s) return 0;
        pending = 0;
        return asked = want;
    }
};

}  // namespace quest
