#pragma once
#include <algorithm>
#include <cstdint>
#include <cmath>

// All depths are in source frames. The target includes one endpoint period.
// The drift controller tracks the mean reserve AFTER a render request.
struct StreamQueue
{
    uint32_t period, reserve, floor, ceiling, step, margin;
    uint32_t started, lastChange, lastGap;
    bool adaptive, startup, recovering, inGap;
    uint32_t lastLow = 0;
    unsigned lowCount = 0;
    static uint32_t FillTarget(uint32_t capacity, uint32_t enginePeriod, bool adaptive)
    {
        if (!adaptive || !enginePeriod) return capacity;
        return (std::min)(capacity, enginePeriod + (enginePeriod+1)/2);
    }

    void Configure(uint32_t rate, uint32_t callback, uint32_t periodFrames,
        uint32_t configured, uint32_t lookahead, uint32_t capacity, bool adapt, uint32_t now)
    {
        period = periodFrames;
        adaptive = adapt;
        step = (std::max)(1u, (rate + 500) / 1000);
        const auto room = capacity > period ? capacity - period : 0u;
        // The mean includes half a callback of producer quantization. Keep
        // the full FIR lookahead plus a small scheduling guard at the trough.
        const auto guard = (std::min)((callback + 1) / 2, (step + 7) / 8);
        floor = (std::min)(room, lookahead + (callback + 1) / 2 + guard);
        const auto extra = std::clamp((std::max)(period / 2, callback), 3 * step, 12 * step);
        const auto requested = configured > period ? configured - period : 0u;
        ceiling = (std::min)(room, configured ? (std::max)(floor, requested) : floor + extra);
        // Fixed auto mode keeps one full block plus headroom without tracking gaps.
        reserve = adaptive ? (std::min)(ceiling, floor + (step + 1) / 2)
            : configured ? ceiling : (std::min)(room, lookahead + callback + step);
        if (!adaptive) ceiling = reserve;
        margin = (std::max)(period, 4 * callback);
        started = lastChange = lastGap = lastLow = now;
        lowCount = 0;
        startup = recovering = true;
        inGap = false;
    }

    uint32_t Excess(uint32_t queued, uint32_t demand) const
    {
        const uint64_t normal = uint64_t(demand) + reserve;
        return queued > normal + margin ? uint32_t(queued - normal) : 0;
    }

    void Adjust(uint32_t now, bool gap, bool newGap = false, bool nearEmpty = false)
    {
        if (!adaptive) return;
        if (startup && now - started >= 45000) startup = false;
        // A single late wakeup is normal. Three low-water events close together
        // buy a quarter of a millisecond before the next one turns into a dropout.
        if (nearEmpty && !gap && !startup)
        {
            if (!lowCount || now - lastLow > 1000) { lowCount = 0; lastLow = now; }
            if (++lowCount >= 3 && now - lastChange >= 3000)
            {
                if (reserve < ceiling) {
                    reserve = (std::min)(ceiling, reserve + (step + 3)/4);
                    lastChange = now;
                }
                lastGap = now;
                recovering = false;
                lowCount = 0;
            }
        }
        if (gap)
        {
            lowCount = 0;
            // Count a continuous dropout once, even across many render calls.
            if ((!inGap || newGap) && reserve < ceiling)
            {
                reserve = (std::min)(ceiling, reserve + (startup ? step : (step+1)/2));
                lastChange = now;
            }
            lastGap = now;
            recovering = startup;
        }
        else if (reserve > floor && now - lastGap >= (recovering ? 3000u : 12000u)
            && now - lastChange >= (recovering ? 3000u : 5000u))
        {
            reserve -= (std::min)(recovering ? step : (step+1)/2, reserve - floor);
            lastChange = now;
        }
        inGap = gap;
    }
};

// Clock error and sample interval are both in seconds. Limit short transients
// and freeze the slow drift estimate while following a new queue target.
struct StreamClock
{
    double filtered = 0, integral = 0, correction = 0;

    void Update(double error, double dt, bool learn)
    {
        filtered += dt / (0.2 + dt) * (std::clamp(error, -0.004, 0.004) - filtered);
        const double desired = 0.32 * filtered + integral;
        if (learn && (std::abs(desired) < 0.001 || desired * filtered < 0))
            integral = std::clamp(integral + 0.02 * dt * filtered, -0.00075, 0.00075);
        const double delta = dt / (0.15 + dt) * (std::clamp(desired, -0.001, 0.001) - correction);
        correction += std::clamp(delta, -0.002*dt, 0.002*dt);
    }
};
