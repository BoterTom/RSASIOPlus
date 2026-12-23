#pragma once
#include <array>
#include <cstdint>
#include <algorithm>
#include <windows.h>

// Diagnostics only. Quarter-us bins below 100 us and 5 us bins above.
struct AudioTiming
{
    std::array<uint32_t, 800> bins{};
    uint64_t count=0, ticks=0, longest=0;
    double us=0;
    static uint64_t Now() {
        LARGE_INTEGER value{};
        QueryPerformanceCounter(&value);
        return value.QuadPart;
    }
    void Init() {
        LARGE_INTEGER freq{};
        QueryPerformanceFrequency(&freq);
        us = 1e6/freq.QuadPart;
    }
    void Observe(uint64_t t) {
        ++count;
        ticks += t;
        longest = (std::max)(longest,t);
        const double d=t*us;
        const unsigned i=d<100 ? unsigned(d*4) : 400+unsigned((d-100)/5);
        ++bins[(std::min)(799u,i)];
    }
    double Quantile(unsigned permille) const {
        uint64_t total=0;
        for (unsigned i=0;i<bins.size();++i)
            if ((total+=bins[i])*1000>=count*permille)
                return i<400 ? (i+1)*.25 : 100.+(i-399)*5.;
        return 0;
    }
};
