#pragma once
// Keep the pull/convert thread on the performance cluster.
//
// The Venus H.264 decoder hands NV12 in an uncached DMA-BUF mapping. Linear
// reads of such memory scale with the core class, not just with clocks:
// A QCS6490 probe measured a 1.38 MB row copy at ~1.2 ms on a
// Cortex-A78 against ~10.5 ms on a Cortex-A55 (9x). The paced pull loops
// wake once per frame; the scheduler parks the woken thread on whatever
// little core is idle, so the same cached-copy that wins 6.9 -> 2.7 ms in
// a saturated pipeline loses 13.7 ms when paced. Pinning the worker costs
// nothing at 30 fps (cpuPct 61 -> 20 on the live probe) and makes the copy
// win hold under pacing as well.
//
// The mask is derived from /sys cpu_capacity, never from hardcoded CPU
// numbers, and the call is a no-op where the files are absent (x86, older
// kernels) or all cores report the same capacity.
//
// Call once at the start of the thread that pulls and converts: the
// converter's worker threads inherit the affinity of their creator.

#if defined(__linux__)

#include <sched.h>

#include <cstdio>
#include <unistd.h>

namespace evision::video {

inline void pinThreadToBigCores()
{
    const long ncpu = sysconf(_SC_NPROCESSORS_CONF);
    if (ncpu <= 0 || ncpu > CPU_SETSIZE)
        return;

    const auto capacityOf = [](long cpu) -> long {
        char path[96];
        std::snprintf(path, sizeof path,
                      "/sys/devices/system/cpu/cpu%ld/cpu_capacity", cpu);
        FILE* f = std::fopen(path, "r");
        if (f == nullptr)
            return -1;
        long value = -1;
        if (std::fscanf(f, "%ld", &value) != 1)
            value = -1;
        std::fclose(f);
        return value;
    };

    long best = -1;
    for (long cpu = 0; cpu < ncpu; ++cpu) {
        const long cap = capacityOf(cpu);
        if (cap > best)
            best = cap;
    }
    if (best <= 0)
        return;   // capacities not exposed: leave the mask alone

    cpu_set_t set;
    CPU_ZERO(&set);
    long chosen = 0;
    for (long cpu = 0; cpu < ncpu; ++cpu) {
        if (capacityOf(cpu) == best) {
            CPU_SET(static_cast<int>(cpu), &set);
            ++chosen;
        }
    }
    // Uniform topology (or a single CPU): there is nothing to choose.
    if (chosen == 0 || chosen == ncpu)
        return;
    sched_setaffinity(0, sizeof set, &set);
}

} // namespace evision::video

#endif // __linux__
