#pragma once
#include <algorithm>
#include <cstdint>
#include <cmath>

enum class StreamDecision : uint8_t
{
    Wait, Jitter, Pressure, Refill, Low, Partial, Gap, Reset, Settling,
    ReserveDown, FillDown, Floor, Count
};

// Endpoint fill is measured in output frames, independently of the source
// reserve. A reduction leaves more audio in the ring for the clock to drain.
struct StreamFill
{
    uint32_t target = 0;

    static uint32_t FillTarget(uint32_t capacity, uint32_t enginePeriod, bool adaptive)
    {
        if (!adaptive || !enginePeriod) return capacity;
        const uint64_t fill = (3ull * enginePeriod + 1) / 2;
        return uint32_t((std::min<uint64_t>)(capacity, fill));
    }

    void Configure(uint32_t capacity, uint32_t enginePeriod, uint32_t outputRate,
        bool adaptive, uint32_t now)
    {
        *this = {};
        target = goal = minimum = FillTarget(capacity, enginePeriod, adaptive);
        if (!adaptive || !enginePeriod || !outputRate || target <= enginePeriod) return;
        period = enginePeriod;
        rate = outputRate;
        minimum = uint32_t((std::min<uint64_t>)(target, (11ull * period + 9) / 10));
        maximum = uint32_t((std::min<uint64_t>)(capacity, 2ull * period));
        step = uint32_t((uint64_t(period) + 7) / 8);
        growth = (std::max)(1u, (std::min)(period / 64, rate / 8000));
        lastGrowth = now;
    }

    static uint32_t Guard(uint32_t period)
    {
        return (std::max)(1u, period / 16);
    }

    bool AtMinimum() const { return target <= minimum; }
    bool Growing() const { return target < goal; }

    StreamDecision Observe(uint32_t now, uint32_t padding, uint32_t requested, uint32_t written,
        double wakeSeconds, bool gap, bool spareSource)
    {
        if (!period) return StreamDecision::Wait;
        const bool shortWrite = gap || written < requested;
        const uint32_t next = (std::max)(minimum, target - step);
        const uint32_t guard = Guard(period);
        const double interval = wakeSeconds * rate;
        const bool timed = interval > 0 && std::isfinite(interval);
        // A deferred tail explains reduced padding on the next wake. Do not
        // count the same source shortage as a second scheduling problem.
        const bool pressure = !padding || (timed && interval >= target) ||
            (!previousShort && padding < guard);
        if (pressure)
        {
            if (!strikes || now - firstStrike > 1000) { strikes = 0; firstStrike = now; }
            if (++strikes >= 2)
            {
                goal = target + (std::min)(maximum - target, step);
                strikes = 0;
            }
        }
        const bool catchingUp = shortWrite || previousShort;
        previousShort = shortWrite;

        // Add at most 0.125 ms per 250 ms at normal rates. A full one-eighth
        // period increase in a single render could consume the FIR lookahead.
        if (Growing() && spareSource && !catchingUp && now - lastGrowth >= 250)
        {
            target += (std::min)(goal - target, growth);
            lastGrowth = now;
            return StreamDecision::Refill;
        }
        // A wake that would exhaust the next target vetoes the reduction.
        // One wake inside its guard band is only a warning.
        if (pressure || (timed && interval >= next)) return StreamDecision::Pressure;
        if (catchingUp) return StreamDecision::Partial;
        if (!AtMinimum() && timed && interval + guard > next) return StreamDecision::Jitter;
        return StreamDecision::Wait;
    }

    bool Reduce()
    {
        if (AtMinimum() || Growing()) return false;
        target = goal = (std::max)(minimum, target - step);
        return true;
    }

private:
    uint32_t period = 0, rate = 0, minimum = 0, maximum = 0, step = 0, growth = 0, goal = 0;
    uint32_t lastGrowth = 0, firstStrike = 0;
    unsigned strikes = 0;
    bool previousShort = false;
};

// All depths are in source frames. The target includes one endpoint period.
// The drift controller tracks the mean reserve AFTER a render request.
struct StreamQueue
{
    uint32_t period, reserve, floor, ceiling, step, margin;
    uint32_t started, lastChange, quietSince;
    bool adaptive, startup, volumeHint, inGap;
    StreamFill fill;
    StreamDecision wake = StreamDecision::Wait;
    uint32_t lastLow = 0, lastWarning = 0, priorWarning = 0, boost = 0;
    unsigned lowCount = 0;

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
        *this = {};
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
        started = lastChange = quietSince = now;
        lastWarning = priorWarning = now - 5000;
        startup = adaptive;
    }

    uint32_t Excess(uint32_t queued, uint32_t demand) const
    {
        const uint64_t normal = uint64_t(demand) + reserve;
        return queued > normal + margin ? uint32_t(queued - normal) : 0;
    }

    void InputReady(uint32_t now)
    {
        if (!startup || volumeHint) return;
        volumeHint = true;
        quietSince = now;
    }

    void ObserveEndpoint(uint32_t now, uint32_t padding, uint32_t requested, uint32_t written,
        double wakeSeconds, bool gap, bool spareSource)
    {
        wake = fill.Observe(now, padding, requested, written, wakeSeconds, gap, spareSource);
        if (wake == StreamDecision::Refill) lastChange = now;
    }

    StreamDecision Adjust(uint32_t now, bool gap, bool newGap = false, bool nearEmpty = false,
        bool deferred = false, bool discontinuity = false)
    {
        using D = StreamDecision;
        if (!adaptive) return D::Wait;
        const auto amount = startup ? step : (step + 1) / 2;
        const bool firstGap = !inGap || newGap;
        inGap = gap;
        if (gap || discontinuity || wake == D::Pressure || wake == D::Refill)
        {
            // One continuous dropout can span many render calls.
            if (gap && firstGap && reserve < ceiling)
            {
                reserve = (std::min)(ceiling, reserve + amount);
                lastChange = now;
            }
            boost = lowCount = 0;
            quietSince = now;
            return gap ? D::Gap : discontinuity ? D::Reset : wake;
        }

        // The two most recent warnings suffice to detect a repeat anywhere
        // in a rolling five-second window. A deferred tail is one episode.
        if (nearEmpty || deferred || wake == D::Partial || wake == D::Jitter)
        {
            if (nearEmpty || deferred || wake != D::Partial) priorWarning = lastWarning;
            lastWarning = now;
            if (!nearEmpty && !deferred) return wake;
            if (!lowCount || now - lastLow > 1000) { lowCount = 0; lastLow = now; }
            if (++lowCount >= (deferred ? 2u : 3u) && now - lastChange >= 3000)
            {
                if (reserve < ceiling) {
                    boost = (std::min)(ceiling - reserve, (step + 3) / 4);
                    reserve += boost;
                    lastChange = quietSince = now;
                }
                lowCount = 0;
            }
            return deferred ? D::Partial : D::Low;
        }

        if (fill.Growing()) return D::Refill;
        if (reserve == floor && fill.AtMinimum()) return D::Floor;
        // Only unwind the last preventive increment early. Real gaps, trims
        // and endpoint pressure cancel that privilege.
        const bool recover = !startup && boost && now - lastWarning >= 2000;
        if (!recover) {
            if (now - quietSince < (startup && !volumeHint ? 15000u : 5000u)) return D::Wait;
            if (now - lastWarning < 500 || now - priorWarning < 5000) return D::Settling;
        }
        // Change at most one target per step.
        const bool source = reserve > floor;
        if (source)
            reserve -= (std::min)(recover ? boost : amount, reserve - floor);
        else
            fill.Reduce();
        boost = 0;
        startup = false;
        lastChange = quietSince = now;
        return source ? D::ReserveDown : D::FillDown;
    }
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
