#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cmath>

enum class StreamDecision : uint8_t
{
    Wait, Jitter, Pressure, Refill, Low, Partial, Gap, Reset, Settling,
    ReserveDown, FillDown, Floor, Timing, Backoff, Rollback, Count
};

// Successful WASAPI writes only. Five one-second buckets keep peak demand
// and the fraction of writes close to the proposed target, with bounded work.
struct StreamBudget
{
    struct Bucket { uint32_t peak = 0, writes = 0, tight = 0; };
    std::array<Bucket, 5> buckets{};
    uint32_t start = 0, index = 0;
    Bucket total{};

    void Add(uint32_t now, uint32_t frames, bool tight)
    {
        if (now - start >= 1000) {
            if (now - start >= 5000) {
                *this = {};
                start = now;
            } else {
                do {
                    start += 1000;
                    index = (index + 1) % 5;
                    total.writes -= buckets[index].writes;
                    total.tight -= buckets[index].tight;
                    buckets[index] = {};
                } while (now - start >= 1000);
                total.peak = 0;
                for (const auto& b : buckets) total.peak = (std::max)(total.peak, b.peak);
            }
        }
        auto& b = buckets[index];
        b.peak = (std::max)(b.peak, frames);
        total.peak = (std::max)(total.peak, frames);
        ++b.writes;
        ++total.writes;
        if (tight) { ++b.tight; ++total.tight; }
    }
};

// Output frames only. The queue below is in source frames and can run at
// a different sample rate.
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
        margin = (std::max)(1u, (period + 63) / 64);
        budget.start = lastGrowth = now;
        lastOver = now - 5000;
    }

    static uint32_t Guard(uint32_t period) { return (std::max)(1u, period / 16); }
    bool AtMinimum() const { return target <= minimum; }
    bool Growing() const { return target < goal; }
    uint32_t Next() const { return (std::max)(minimum, target - step); }
    uint32_t Peak() const { return budget.total.peak; }
    uint32_t ShortMinimum(uint32_t enginePeriod) const
    {
        return (std::max)(enginePeriod + Guard(enginePeriod), Peak() + margin);
    }

    // An interval already includes one render. Use the larger of elapsed
    // frames and consumption plus this render's cost, never add those twice.
    StreamDecision Observe(uint32_t now, uint32_t padding, uint32_t requested, uint32_t written,
        double seconds, bool gap, bool spareSource, uint32_t consumed, double workSeconds)
    {
        using D = StreamDecision;
        if (!period) return D::Wait;
        const bool shortWrite = gap || written < requested;
        const bool catchingUp = shortWrite || previousShort;
        const bool timed = seconds > 0 && std::isfinite(seconds) && workSeconds >= 0 && std::isfinite(workSeconds);
        const double elapsed = timed ? seconds * rate : 0;
        const auto guard = Guard(period);
        const auto next = Next();
        const bool lastStep = next == minimum;
        const auto demand = timed ? uint32_t(std::ceil((std::min)(double(maximum),
            (std::max)(elapsed, double((std::max)(period, consumed)) + workSeconds * rate)))) : target;
        if (timed) {
            budget.Add(now, demand, demand + (lastStep ? guard : (guard + 1) / 2) > next);
            if (demand + margin > next) lastOver = now;
        }

        const bool pressure = !padding || elapsed >= target ||
            (!previousShort && padding < guard);
        const bool tightTail = !previousShort && shortWrite && !gap && target == minimum;
        // Enter the floor below 1% tight writes. Leave it above 5% after a
        // complete window, even if the endpoint hasn't run dry yet.
        const bool lostMargin = target == minimum && previous && now - lowered >= 5000 &&
            budget.total.writes >= 20 && budget.total.tight * 20u > budget.total.writes;
        const bool failedStep = lostMargin || (gap && previous && now - lowered < 5000);
        previousShort = shortWrite;
        if (!Growing() && (pressure || tightTail || failedStep)) {
            const bool repeated = pressure ? pressureHits.Repeat(now) : tightTail && tailHits.Repeat(now);
            // Revert a failed step to its exact predecessor (including the
            // small final step). Feed the extra frames only from spare audio.
            if (repeated || !padding || failedStep) {
                pressureHits = tailHits = {};
                if (previous > target) {
                    retry = failed == target ? (std::min)(60000u, retry * 2) : 15000u;
                    failed = target;
                    failureTime = now;
                    goal = previous;
                    previous = 0;
                    return D::Rollback;
                }
                if (pressure) goal = target + (std::min)(maximum - target, step);
            }
        }
        if (Growing() && spareSource && !catchingUp && now - lastGrowth >= 250) {
            target += (std::min)(goal - target, growth);
            lastGrowth = now;
            return D::Refill;
        }
        if (pressure) return D::Pressure;
        if (catchingUp) return D::Partial;
        if (!timed) return D::Timing;
        return D::Wait;
    }

    StreamDecision TryReduce(uint32_t now)
    {
        using D = StreamDecision;
        if (AtMinimum()) return D::Floor;
        if (Growing()) return D::Refill;
        const auto next = Next();
        if (failed && next <= failed && now - failureTime < retry) return D::Backoff;

        const bool lastStep = next == minimum;
        const auto& history = budget.total;
        // Ordinary steps tolerate at most 5% tight writes. Spend the final
        // fraction of a period only if 99% fit with the full guard intact.
        if (!history.writes || now - lastOver < 5000 || Peak() + margin > next ||
            history.tight * (lastStep ? 100u : 20u) > history.writes)
            return D::Jitter;
        previous = target;
        lowered = now;
        target = goal = next;
        pressureHits = tailHits = {};
        return D::FillDown;
    }

private:
    StreamBudget budget;
    uint32_t period = 0, rate = 0, minimum = 0, maximum = 0, step = 0, growth = 0, goal = 0, margin = 0;
    uint32_t lastGrowth = 0, lastOver = 0, previous = 0, lowered = 0;
    uint32_t failed = 0, failureTime = 0, retry = 0;
    struct Hits {
        uint32_t first = 0;
        bool seen = false;
        bool Repeat(uint32_t now) {
            if (seen && now - first <= 1000) return true;
            first = now;
            seen = true;
            return false;
        }
    } pressureHits, tailHits;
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
        const auto guard = (std::min)((callback + 1) / 2, RefillGuard());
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

    uint32_t RefillGuard() const { return (step + 7) / 8; }
    bool Spare(uint32_t queued) const { return queued >= reserve + RefillGuard(); }
    uint32_t ControlReserve(bool catchingUp) const
    {
        // Matched clocks can sit exactly at reserve indefinitely. Save enough
        // to cross the refill threshold, then remove this bias automatically.
        return reserve + (fill.Growing() && !catchingUp ? 2 * RefillGuard() : 0);
    }

    void ObserveEndpoint(uint32_t now, uint32_t padding, uint32_t requested, uint32_t written,
        double seconds, bool gap, bool spareSource, uint32_t consumed = 0, double workSeconds = 0)
    {
        wake = fill.Observe(now, padding, requested, written, seconds, gap, spareSource, consumed, workSeconds);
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
        if (gap || discontinuity || wake == D::Pressure || wake == D::Refill || wake == D::Rollback)
        {
            // One continuous dropout can span many render calls.
            if (gap && firstGap && reserve < ceiling)
            {
                reserve = (std::min)(ceiling, reserve + amount);
                lastChange = now;
            }
            boost = lowCount = 0;
            quietSince = now;
            if (wake == D::Rollback) return wake;
            return gap ? D::Gap : discontinuity ? D::Reset : wake;
        }

        // Only source shortages affect this timer. A deferred tail is one
        // episode, even if it needs several writes to clear.
        if (nearEmpty || deferred || wake == D::Partial)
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
        if (wake == D::Timing) return D::Timing;
        const uint32_t wait = startup && !volumeHint ? 15000u : 5000u;
        if (reserve == floor && fill.AtMinimum()) {
            // A capacity-limited endpoint may start at both minima.
            if (startup && now - quietSince >= wait) startup = false;
            return D::Floor;
        }
        // Only unwind the last preventive increment early. Real gaps, trims
        // and endpoint pressure cancel that privilege.
        const bool recover = !startup && boost && now - lastWarning >= 2000;
        if (!recover) {
            if (now - quietSince < wait) return D::Wait;
            if (now - lastWarning < 500 || now - priorWarning < 5000) return D::Settling;
        }
        // Change at most one target per step.
        const bool source = reserve > floor;
        if (source)
            reserve -= (std::min)(recover ? boost : amount, reserve - floor);
        else {
            const auto decision = fill.TryReduce(now);
            if (decision != D::FillDown) return decision;
        }
        boost = 0;
        startup = false;
        lastChange = quietSince = now;
        return source ? D::ReserveDown : D::FillDown;
    }
};

// Clock error and sample interval are in seconds. A new target freezes
// queue-based learning separately from the independent hardware estimate.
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

    void Update(double error, double dt, bool learn, bool clockValid)
    {
        if (fit.samples && (age += dt) > 1.5) ResetEstimate();
        filtered += dt / (0.2 + dt) * (std::clamp(error, -0.004, 0.004) - filtered);
        const double desired = 0.32 * filtered + integral;
        if ((learn || (estimated && clockValid)) && (std::abs(desired) < 0.001 || desired * filtered < 0))
        {
            // Hardware estimates can nudge the integrator by at most 0.5 ppm
            // per second. Queue feedback stays authoritative and works alone.
            // A target change invalidates the queue error for learning, but
            // does not change the independent clocks of the two devices.
            const double bias = estimated && clockValid ? std::clamp(drift - integral, -25e-6, 25e-6) : 0;
            integral = std::clamp(integral + 0.02 * dt * ((learn ? filtered : 0.) + bias), -0.00075, 0.00075);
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
