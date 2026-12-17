#include "cores.h"

#ifndef __EMSCRIPTEN__
#include <sched.h>
#endif

#include <algorithm>
#include <cstdio>

namespace kp {

PinRule PinRule::after(int mode, bool alone, double allowed) const {
  PinRule r;  // (forced, or no such core: nothing is remembered, and the first look after it decides again)
  if (mode >= 0 || !alone) {
    r.pinned = mode > 0;
  } else if (allowed < kFull) {
    r.whole = 0;
  } else {
    r.whole = std::min(whole + 1, kBackLooks);
    r.pinned = pinned || r.whole >= kBackLooks;
  }
  return r;
}

#if defined(__EMSCRIPTEN__) || defined(__APPLE__)
// a browser has no affinity calls and no cpufreq: every core alike, nothing pinned
int fastest_core(bool *alone, long *top_khz) {
  if (alone) *alone = false;
  if (top_khz) *top_khz = -1;
  return -1;
}
long allowed_khz(int) { return -1; }
bool keep_on_core(int) { return false; }
void any_core() {}
#else
static long core_khz(int cpu, const char *file) {
  char path[96];
  std::snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/%s", cpu, file);
  FILE *f = std::fopen(path, "r");
  if (!f) return -1;
  long khz = -1;
  if (std::fscanf(f, "%ld", &khz) != 1) khz = -1;
  std::fclose(f);
  return khz;
}

int fastest_core(bool *alone, long *top_khz) {
  int best = -1, as_fast = 0;
  long best_khz = -1;
  for (int c = 0; c < CPU_SETSIZE; c++) {
    const long khz = core_khz(c, "cpuinfo_max_freq");
    if (khz < 0) continue;
    if (khz > best_khz) best_khz = khz, best = c, as_fast = 0;
    as_fast += khz == best_khz;
  }
  if (alone) *alone = as_fast == 1;
  if (top_khz) *top_khz = best_khz;
  return best;
}

long allowed_khz(int cpu) { return cpu < 0 ? -1 : core_khz(cpu, "scaling_max_freq"); }

bool keep_on_core(int cpu) {
  if (cpu < 0) return false;
  cpu_set_t now;
  if (sched_getaffinity(0, sizeof now, &now) == 0 && CPU_COUNT(&now) == 1 && CPU_ISSET(cpu, &now)) return false;
  cpu_set_t want;
  CPU_ZERO(&want);
  CPU_SET(cpu, &want);
  return sched_setaffinity(0, sizeof want, &want) == 0;
}

void any_core() {
  cpu_set_t all;
  CPU_ZERO(&all);
  for (int c = 0; c < CPU_SETSIZE; c++) CPU_SET(c, &all);
  sched_setaffinity(0, sizeof all, &all);
}
#endif

}  // namespace kp
