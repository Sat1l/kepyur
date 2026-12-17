// Which core a thread runs on. Android resets a thread's affinity whenever it moves the app between cpusets
// (seen on the vivo X200 Pro around the USB permission dialog), so a pin has to be re-applied, not set once.
#pragma once

namespace kp {

// The core with the highest cpufreq max frequency (the phone's X925), -1 if cpufreq is not readable.
// alone: whether no other core is as fast (a Quest 3S has four alike).
int fastest_core(bool *alone = nullptr);
// Pin the calling thread to `cpu` unless it already is pinned there alone. True when it changed the affinity.
bool keep_on_core(int cpu);
// The calling thread back on every core.
void any_core();

}  // namespace kp
