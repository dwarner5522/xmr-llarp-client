#pragma once

namespace brs::msr {

// Applies RandomX-oriented MSR tweaks to every CPU (requires root and the
// `msr` kernel module). preset/tweaks follow --msr-use-preset/--msr-use-tweaks,
// -1 = auto. Original values are saved and restored by restore().
bool apply(int preset, int tweaks, bool force);
void restore();

}  // namespace brs::msr
