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
        const uint64_t fill = (3ull * enginePeriod + 1) / 2;
        return uint32_t((std::min<uint64_t>)(capacity, fill));
    }

    // The producer writes complete blocks. While below this threshold the
    // ring must have room for the next block, even with variable block sizes.
    static uint32_t PrimeTarget(uint32_t capacity, uint32_t block, uint32_t normal, uint32_t extra)
    {
        if (!block || block > capacity) return 0;
        const uint32_t reachable = capacity - (block - 1);
        return normal > reachable ? 0 : normal + (std::min)(extra, reachable - normal);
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

    void Adjust(uint32_t now, bool gap, bool newGap = false, bool nearEmpty = false,
        bool deferred = false)
    {
        if (!adaptive) return;
        if (startup && now - started >= 45000) startup = false;
        // A short write uses endpoint headroom without losing samples. Hold the
        // reserve on the first one and grow it only under repeated pressure.
        if (!gap && !startup && (nearEmpty || deferred))
        {
            if (deferred) { lastGap = now; recovering = false; }
            if (!lowCount || now - lastLow > 1000) { lowCount = 0; lastLow = now; }
            if (++lowCount >= (deferred ? 2u : 3u) && now - lastChange >= 3000)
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

// Endpoint fill is measured in output frames, independently of the source
// reserve. A reduction leaves more audio in the ring for the clock to drain.
struct StreamFill
{
    uint32_t target = 0;

    void Configure(uint32_t capacity, uint32_t enginePeriod, uint32_t outputRate,
        bool adaptive, uint32_t now)
    {
        *this = {};
        target = goal = StreamQueue::FillTarget(capacity, enginePeriod, adaptive);
        if (!adaptive || !enginePeriod || !outputRate || target <= enginePeriod) return;
        period = enginePeriod;
        rate = outputRate;
        minimum = uint32_t((std::min<uint64_t>)(target, (5ull * period + 3) / 4));
        maximum = uint32_t((std::min<uint64_t>)(capacity, 2ull * period));
        step = uint32_t((uint64_t(period) + 7) / 8);
        growth = (std::max)(1u, (std::min)(period / 64, rate / 8000));
        started = quietSince = lastGrowth = now;
    }

    uint32_t Observe(uint32_t now, uint32_t padding, uint32_t requested, uint32_t written,
        double wakeSeconds, bool gap, bool spareSource)
    {
        if (!period) return target;
        const bool shortWrite = gap || written < requested;
        const uint32_t next = (std::max)(minimum, target - step);
        const uint32_t guard = (std::max)(1u, period / 16);
        const double interval = wakeSeconds * rate;
        const bool timed = interval > 0 && std::isfinite(interval);
        // A deferred tail explains reduced padding on the next wake. Do not
        // count the same source shortage as a second scheduling problem.
        const bool pressure = timed && (!padding || interval >= target ||
            (!previousShort && padding < guard));
        if (pressure)
        {
            if (!strikes || now - firstStrike > 1000) { strikes = 0; firstStrike = now; }
            if (!padding || ++strikes >= 2)
            {
                goal = target + (std::min)(maximum - target, step);
                strikes = 0;
            }
        }
        if (!timed || shortWrite || pressure || interval + guard > next)
            quietSince = now;

        // Add at most 0.125 ms per 250 ms at normal rates. A full one-eighth
        // period increase in a single render could consume the FIR lookahead.
        if (target < goal && spareSource && !shortWrite && !previousShort &&
            now - lastGrowth >= 250)
        {
            target += (std::min)(goal - target, growth);
            lastGrowth = quietSince = now;
        }
        else if (now - started >= 45000 && now - quietSince >= 15000)
        {
            target = goal = next;
            quietSince = now;
        }
        previousShort = shortWrite;
        return target;
    }

private:
    uint32_t period = 0, rate = 0, minimum = 0, maximum = 0, step = 0, growth = 0, goal = 0;
    uint32_t started = 0, quietSince = 0, lastGrowth = 0, firstStrike = 0;
    unsigned strikes = 0;
    bool previousShort = false;
};

// Clock error and sample interval are both in seconds. Limit short transients
// and freeze the slow drift estimate while following a new queue target.
struct StreamClock
{
    double filtered = 0, integral = 0, correction = 0;
    double drift = 0;
    bool estimated = false;

    void ResetEstimate()
    {
        fit = {};
        age = drift = 0;
        estimated = false;
    }

    // Compare elapsed producer time against the device position, whose units
    // are given by IAudioClock::GetFrequency. Subtract before converting to
    // double so the absolute position and its epoch never affect precision.
    void ObserveClocks(uint64_t producedFrames, uint64_t devicePosition,
        uint64_t deviceFrequency, uint32_t sourceRate, bool valid = true)
    {
        if (!valid || !deviceFrequency || !sourceRate) { ResetEstimate(); return; }
        const auto anchor = [&] {
            fit = { producedFrames, devicePosition, deviceFrequency, sourceRate, 1 };
        };
        if (fit.frequency != deviceFrequency || fit.rate != sourceRate ||
            producedFrames < fit.source || devicePosition <= fit.position)
        {
            ResetEstimate();
            anchor();
            return;
        }
        const double elapsed = double(devicePosition - fit.position) / double(deviceFrequency);
        if (elapsed < 0.05) return;
        age = 0;
        const double offset = double(producedFrames - fit.source) / sourceRate - elapsed;
        if (elapsed > 1.5 || std::abs(offset) > 0.015)
        {
            ResetEstimate();
            anchor();
            return;
        }
        fit.source = producedFrames;
        fit.position = devicePosition;
        // Online least squares averages out block quantization. Estimate the
        // slope of clock offset rather than differentiating individual wakes.
        fit.time += elapsed;
        fit.offset += offset;
        const double x = fit.time - fit.meanTime, y = fit.offset - fit.meanOffset;
        ++fit.samples;
        fit.meanTime += x / fit.samples;
        fit.meanOffset += y / fit.samples;
        fit.xx += x * (fit.time - fit.meanTime);
        fit.xy += x * (fit.offset - fit.meanOffset);
        fit.yy += y * (fit.offset - fit.meanOffset);
        if (fit.time < 12) return;
        const double slope = fit.xy / fit.xx;
        const double residual = fit.yy - slope * fit.xy;
        if (fit.samples < 16 || std::abs(slope) > 0.001 ||
            residual > fit.samples * 0.0015 * 0.0015)
            ResetEstimate();
        else
        {
            drift = estimated ? drift + 0.25 * (slope - drift) : slope;
            estimated = true;
        }
        anchor();
    }

    void Update(double error, double dt, bool learn)
    {
        if (fit.samples && (age += dt) > 1.5) ResetEstimate();
        filtered += dt / (0.2 + dt) * (std::clamp(error, -0.004, 0.004) - filtered);
        const double desired = 0.32 * filtered + integral;
        if (learn && (std::abs(desired) < 0.001 || desired * filtered < 0))
        {
            // Hardware estimates can nudge the integrator by at most 0.5 ppm
            // per second. Queue feedback stays authoritative and works alone.
            const double bias = estimated ? std::clamp(drift - integral, -25e-6, 25e-6) : 0;
            integral = std::clamp(integral + 0.02 * dt * (filtered + bias), -0.00075, 0.00075);
        }
        const double delta = dt / (0.15 + dt) * (std::clamp(desired, -0.001, 0.001) - correction);
        correction += std::clamp(delta, -0.002*dt, 0.002*dt);
    }

private:
    struct ClockFit {
        uint64_t source = 0, position = 0, frequency = 0;
        uint32_t rate = 0, samples = 0;
        double time = 0, offset = 0, meanTime = 0, meanOffset = 0, xx = 0, xy = 0, yy = 0;
    } fit;
    double age = 0;
};
