#pragma once
#include <cstdint>
#include <ctime>

namespace ar {
    namespace qnn {
        // Monotonic clock in nanoseconds (CLOCK_MONOTONIC: not affected by
        // system time changes; clock_gettime is a vDSO call).
        // Used by `QnnModel` and `QnnProfiler`
        inline uint64_t nowNs()
        {
            struct timespec ts;
            clock_gettime(CLOCK_MONOTONIC, &ts);
            return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
        }
    }
}