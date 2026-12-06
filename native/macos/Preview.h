#pragma once
#include "video.h"
#include <atomic>

// A loop of NTSC greyscale bars as 20 MS/s complex samples.
// Pace the normal decoder for display, or run flat out for a local benchmark.
void run_preview(const kp::FrameSink &sink, const std::atomic<bool> &stop, bool paced = true);
