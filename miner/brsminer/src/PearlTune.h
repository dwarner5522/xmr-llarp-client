#pragma once

#include "Config.h"

namespace brs {

// --pearl-tune: finds the best core clock offset for Pearl on each selected GPU.
// This process only changes clocks (NVML); every step mines a synthetic Pearl job
// in a child process, so a GPU fault at a bad offset ends the step, not the sweep.
// Every hit the GPU reports is re-checked on the CPU. Returns the exit code.
int runPearlTune(const Config& cfg);

// --pearl-tune-worker <sec>: one benchmark step on --gpu-id (run by runPearlTune).
int runPearlTuneWorker(const Config& cfg);

}  // namespace brs
