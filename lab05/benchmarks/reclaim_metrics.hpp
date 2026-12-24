#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>

namespace bench {
using Clock=std::chrono::steady_clock;

struct ReclaimMetrics {
    std::size_t retired=0, reclaimed=0, cleaned=0, peak=0;
    std::size_t scans=0, before=0, after=0, record=0;
    long long scan_ns=0;
    void retired_one(std::size_t size) {
        ++retired;
        peak=std::max(peak,size);
        record=get_hazard_owner().get_index();
    }
    void scanned(Clock::time_point start,std::size_t count,std::size_t kept) {
        scan_ns=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start).count();
        ++scans;
        reclaimed+=count-kept;
        before=count;
        after=kept;
    }
};

inline thread_local ReclaimMetrics reclaim;
}
