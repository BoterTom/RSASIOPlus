// Standalone tests for the SPSC queue and polyphase resampler.
// Build with: g++ -std=c++17 -O2 -DNDEBUG -pthread tests/AudioRingBufferStress.cpp -o rsasio_audio_tests

#include "../RS_ASIO/AudioRingBuffer.h"
#include "../RS_ASIO/StreamQueue.h"
#include "../RS_ASIO/PolyphaseResampler.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <thread>
#include <vector>

static void Check(bool condition, const char* message)
{
    if (!condition)
    {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

static void TestRingBuffer()
{
    AudioRingBuffer edge;
    Check(edge.Initialize(8), "ring initialization");

    float stereo[12];
    for (int i = 0; i < 6; ++i)
    {
        stereo[i * 2] = (float)i;
        stereo[i * 2 + 1] = -(float)i;
    }
    Check(edge.WriteStereo(stereo, 6, 2), "stereo queue write");

    float left = 0.0f;
    float right = 0.0f;
    for (int i = 0; i < 5; ++i)
    {
        Check(edge.TryReadFrame(left, right), "stereo queue read");
        Check(left == (float)i && right == -(float)i, "stereo sample order");
    }

    const float wrappedStereo[] = {
        10.0f, -10.0f, 11.0f, -11.0f, 12.0f, -12.0f,
        13.0f, -13.0f, 14.0f, -14.0f
    };
    Check(edge.WriteStereo(wrappedStereo, 5, 2), "wrapped queue write");
    Check(edge.DiscardFrames(1) == 1, "consumer backlog discard");
    for (int i = 0; i < 5; ++i)
    {
        Check(edge.TryReadFrame(left, right), "wrapped queue read");
        Check(left == 10.0f + i && right == -10.0f - i, "wrapped sample order");
    }
    Check(!edge.TryReadFrame(left, right), "empty queue detection");

    AudioRingBuffer mono;
    Check(mono.Initialize(8), "mono ring initialization");
    const float monoInput[] = { 0.25f, -0.5f, 0.75f };
    Check(mono.WriteStereo(monoInput, 3, 1), "mono queue write");
    for (int i = 0; i < 3; ++i)
    {
        Check(mono.TryReadFrame(left, right), "mono queue read");
        Check(left == monoInput[i] && right == monoInput[i], "mono duplication");
    }

    AudioRingBuffer multichannel;
    Check(multichannel.Initialize(8), "multichannel ring initialization");
    const float surroundInput[] = {
        0.1f, 0.2f, 0.3f, 0.4f,
        0.5f, 0.6f, 0.7f, 0.8f
    };
    Check(multichannel.WriteStereo(surroundInput, 2, 4), "multichannel queue write");
    for (int i = 0; i < 2; ++i)
    {
        Check(multichannel.TryReadFrame(left, right), "multichannel queue read");
        Check(std::fabs(left - surroundInput[i * 4]) < 1.0e-7f &&
            std::fabs(right - surroundInput[i * 4 + 1]) < 1.0e-7f,
            "multichannel first-pair mapping");
    }
}

static void TestPolyphaseResampler()
{
    std::unique_ptr<PolyphaseResampler> resampler(new PolyphaseResampler());
    resampler->Initialize(1.0);
    Check(resampler->IsInitialized(), "polyphase initialization");

    // A normalized low-pass interpolation filter must preserve DC at every phase.
    float constantWindow[129 * 2];
    for (std::size_t i = 0; i < 129; ++i)
    {
        constantWindow[i * 2] = 0.25f;
        constantWindow[i * 2 + 1] = -0.5f;
    }
    for (int phase = 0; phase <= 10; ++phase)
    {
        float left = 0.0f;
        float right = 0.0f;
        resampler->Process(constantWindow, phase / 10.0, left, right);
        Check(std::fabs(left - 0.25f) < 1.0e-5f, "left DC preservation");
        Check(std::fabs(right + 0.5f) < 1.0e-5f, "right DC preservation");
    }

    // At unity rate and zero fractional phase, the polyphase kernel reconstructs
    // the center input sample (the no-rate-change reference point).
    float rampWindow[129 * 2];
    for (std::size_t i = 0; i < 129; ++i)
    {
        rampWindow[i * 2] = (float)i;
        rampWindow[i * 2 + 1] = -(float)i;
    }
    float left = 0.0f;
    float right = 0.0f;
    resampler->Process(rampWindow, 0.0, left, right);
    const std::size_t center = resampler->Delay();
    Check(std::fabs(left - (float)center) < 1.0e-4f, "unity-rate center sample");
    Check(std::fabs(right + (float)center) < 1.0e-4f, "unity-rate stereo center sample");

    // A 2:1 downsampling filter should strongly reject a source tone above the
    // destination Nyquist frequency (0.4 cycles/source-frame > 0.25).
    std::unique_ptr<PolyphaseResampler> downsampler(new PolyphaseResampler());
    downsampler->Initialize(2.0);
    float highTone[129 * 2];
    for (std::size_t i = 0; i < 129; ++i)
    {
        const double sample = std::sin(2.0 * 3.14159265358979323846 * 0.4 * ((int)i - 64));
        highTone[i * 2] = (float)sample;
        highTone[i * 2 + 1] = (float)sample;
    }
    downsampler->Process(highTone, 0.0, left, right);
    Check(std::fabs(left) < 0.08f && std::fabs(right) < 0.08f, "downsampling alias rejection");

    // A 48 kHz -> 44.1 kHz conversion must suppress frequencies above the
    // destination Nyquist (0.5 / (48000 / 44100) cycles per source frame).
    std::unique_ptr<PolyphaseResampler> rateConverter(new PolyphaseResampler());
    rateConverter->Initialize(48000.0 / 44100.0);
    float nearNyquist[129 * 2];
    const double passbandFrequency = 0.40;
    for (std::size_t i = 0; i < 129; ++i)
    {
        const double sample = std::cos(2.0 * 3.14159265358979323846 * passbandFrequency *
            ((int)i - 64));
        nearNyquist[i * 2] = (float)sample;
        nearNyquist[i * 2 + 1] = (float)sample;
    }
    rateConverter->Process(nearNyquist, 0.0, left, right);
    Check(std::fabs(left - 1.0f) < 0.02f && std::fabs(right - 1.0f) < 0.02f,
        "48 kHz to 44.1 kHz passband preservation");

    const double stopbandFrequency = 0.459;
    for (std::size_t i = 0; i < 129; ++i)
    {
        const double sample = std::cos(2.0 * 3.14159265358979323846 * stopbandFrequency *
            ((int)i - 64));
        nearNyquist[i * 2] = (float)sample;
        nearNyquist[i * 2 + 1] = (float)sample;
    }
    rateConverter->Process(nearNyquist, 0.0, left, right);
    Check(std::fabs(left) < 0.01f && std::fabs(right) < 0.01f,
        "44.1 kHz downsampling stopband attenuation");
}

static void TestConcurrentRingStress()
{
    AudioRingBuffer ring;
    Check(ring.Initialize(1u << 20), "stress ring initialization");

    const uint32_t totalFrames = 2'000'000;
    std::atomic<bool> failed{ false };

    std::thread producer([&]()
    {
        std::vector<float> block(64 * 2);
        uint32_t frame = 0;
        while (frame < totalFrames)
        {
            const uint32_t count = (std::min)(64u, totalFrames - frame);
            for (uint32_t i = 0; i < count; ++i)
            {
                block[(size_t)i * 2] = (float)(frame + i);
                block[(size_t)i * 2 + 1] = -(float)(frame + i);
            }
            if (ring.WriteStereo(block.data(), count, 2))
                frame += count;
            else
                std::this_thread::yield();
        }
    });

    for (uint32_t expected = 0; expected < totalFrames;)
    {
        float left = 0.0f;
        float right = 0.0f;
        if (!ring.TryReadFrame(left, right))
        {
            std::this_thread::yield();
            continue;
        }
        if (left != (float)expected || right != -(float)expected)
            failed.store(true, std::memory_order_relaxed);
        // Keep draining after a mismatch so the producer cannot deadlock on a
        // full queue before it reaches join().
        ++expected;
    }

    producer.join();
    Check(!failed.load(std::memory_order_relaxed), "SPSC sample ordering");
    Check(ring.GetAvailableFrames() == 0, "SPSC queue empty after stress");
}

static void TestClock()
{
    for (double dt : {0.002, 0.01, 0.02})
    for (double drift : {-0.0004, -0.00005, 0.0, 0.00005, 0.0004})
    {
        StreamClock clock;
        double error = 0;
        for (unsigned i = 0; i * dt < 120; ++i)
        {
            // Alternating producer quantization, then a 1 ms target change.
            if (i == 100) error -= 0.001;
            clock.Update(error + (i % 2 ? 0.0006 : -0.0006), dt, i > 100 + 6 / dt, false);
            error += dt * (drift - clock.correction);
            Check(std::abs(clock.correction) <= 0.001, "bounded clock correction");
        }
        Check(std::abs(error) < 0.00001, "clock converges to target");
        Check(std::abs(clock.correction - drift) < 0.000005, "clock tracks device drift");
    }
}

static void TestDeviceClock()
{
    // Use positions well beyond double's exact integer range. A quarter-second
    // observation spans 12,000 nominal source frames and 2,500,000 device ticks.
    const uint64_t origin = UINT64_MAX - 1000000000;
    for (int direction : {-1, 1})
    {
        StreamClock clock;
        auto sample = [&](unsigned i, unsigned jitter = 32) {
            const uint64_t source = origin + i * (12000 + direction * 3) + (i % 2) * jitter;
            clock.ObserveClocks(source, origin + i * 2500000ull, 10000000, 48000);
        };
        for (unsigned i = 0; i < 48; ++i) sample(i);
        Check(!clock.estimated, "wait for a full clock window");
        sample(48);
        Check(clock.estimated && std::abs(clock.drift - direction * 250e-6) < 1e-9,
            "drift sign and clock units with alternating block jitter");
        clock.Update(0, 0.01, false, false);
        Check(clock.integral == 0, "freeze clock learning during recovery");
        clock.Update(-direction * .002, 0.01, false, true);
        Check(direction * clock.integral > 0 && std::abs(clock.integral) <= 5.01e-9,
            "bounded hardware influence while ignoring a queue target change");
        for (unsigned i = 49; i <= 96; ++i) sample(i, 288);
        Check(!clock.estimated, "reject noisy observations");
        for (unsigned i = 97; i <= 144; ++i) sample(i);
        Check(clock.estimated, "recover with a stable clock");
        sample(143);
        Check(!clock.estimated, "reject clock reversal");
        for (unsigned i = 144; i <= 191; ++i) sample(i);
        Check(clock.estimated, "recover after position reset");
        for (int i = 0; i < 160; ++i) clock.Update(0, 0.01, true, true);
        Check(!clock.estimated && clock.drift == 0, "stale clock fallback");
        clock.ObserveClocks(0, 0, 0, 0, false);
        Check(!clock.estimated && std::isfinite(clock.correction), "no hardware clock available");
    }
}

static void TestEndpointFill()
{
    StreamQueue q{};
    const uint32_t start = UINT32_MAX - 10000;
    auto configure = [&](uint32_t capacity, uint32_t period, uint32_t rate, bool adaptive = true) {
        q.Configure(48000, 64, 480, 0, 41, 4096, adaptive, start);
        q.fill.Configure(capacity, period, rate, adaptive, start);
    };
    configure(1056, 480, 48000);
    auto wake = [&](uint32_t ms, uint32_t padding, double dt = 0.010, bool spare = true,
                    unsigned deferred = 0) {
        const auto request = q.fill.target - padding;
        q.ObserveEndpoint(start + ms, padding, request, request - deferred, dt, false, spare);
        q.Adjust(start + ms, false);
        return q.fill.target;
    };
    Check(wake(14999, 240) == 720 && q.startup && q.reserve == 103, "wait without a volume hint");
    Check(wake(15000, 240) == 720 && !q.startup && q.reserve == 79, "stable fallback lowers only source reserve");
    Check(wake(20000, 240) == 660 && wake(25000, 180) == 600, "fallback continues every five seconds");

    configure(1056, 480, 48000);
    q.InputReady(start + 3200);
    q.InputReady(start + 8000);
    Check(wake(8199, 240) == 720 && q.startup, "wait five seconds after volume hint");
    Check(wake(8200, 240) == 720 && !q.startup && q.reserve == 79, "later volume writes do not delay startup");
    Check(wake(13200, 240) == 660, "first endpoint reduction");
    Check(wake(18100, 180, 0.013) == 660, "late wake inhibits reduction");
    Check(wake(23099, 180) == 660, "wait for quiet period");
    Check(wake(23100, 180) == 600 && wake(28100, 120) == 540 && wake(90000, 60) == 528, "reach 1.1 period floor");
    Check(wake(90010, 48, 0.010, true, 6) == 528 && wake(90020, 42) == 528,
        "temporary source deficit does not grow endpoint fill");
    Check(wake(90030, 48, 0.013) == 528, "ignore isolated wake pressure");
    Check(wake(90040, 48, 0.013, false) == 528, "no growth without spare audio");
    Check(wake(90050, 48) == 534 && wake(90060, 48) == 534, "bounded growth and cooldown");
    Check(wake(90300, 0, 0.020) == 540, "empty endpoint restores headroom gradually");
    Check(wake(90550, 60, 0.010, true, 2) == 540 && wake(90560, 58) == 540,
        "suspend growth during a short write and catch-up");
    Check(wake(90570, 60) == 540 && !q.fill.Growing(), "restore the previous target exactly");
    Check(wake(105039, 60) == 540 && wake(105040, 60) == 528, "retry a failed step after 15 seconds");
    Check(wake(105050, 0) == 528 && wake(105060, 48) == 534 && wake(105310, 54) == 540,
        "second failure restores the same level");
    Check(wake(135049, 60)==540 && wake(135050, 60)==528, "double the retry delay after a repeat failure");

    // A 10 ms endpoint with recurring 0.69 ms variation fits 11.25 ms.
    // The final step needs a tighter distribution. Include a clock wrap.
    configure(1056,480,48000);
    q.InputReady(start);
    uint32_t last=720;
    for (unsigned t=10; t<=30000; t+=10) {
        auto target=q.fill.target;
        auto request=target-(last-480);
        q.ObserveEndpoint(start+t,last-480,request,request,t%100==0?.01069:.010,false,true,480,.00016);
        q.Adjust(start+t,false);
        last=target;
    }
    Check(q.fill.target==540 && q.fill.ShortMinimum(480)==522, "allow safe steps despite bounded jitter");
    for (unsigned t=30010; t<=35500; t+=10) wake(t,60);
    Check(q.fill.target==528 && q.fill.ShortMinimum(480)==510, "allow the final step once stable");
    for (unsigned t=35510; t<=42000; t+=10) wake(t,q.fill.target-480,t%100==0?.01069:.010);
    Check(q.fill.target==540 && !q.fill.Growing(), "restore the previous level when sustained timing risk returns");

    configure(1056,480,48000);
    q.InputReady(start);
    for (unsigned t=10; t<=30000; t+=10) {
        auto request=q.fill.target-120;
        q.ObserveEndpoint(start+t,120,request,request,.010,false,true,528,.00016);
        q.Adjust(start+t,false);
    }
    Check(q.fill.target==600, "actual consumption and render cost limit reduction even at steady intervals");

    configure(1056, 480, 48000, false);
    q.InputReady(start);
    Check(wake(90000, 576) == 1056, "fixed endpoint unchanged");
    configure(1056, 0, 48000);
    Check(wake(90000, 576) == 1056, "unknown endpoint period");
    configure(512, 480, 48000);
    Check(wake(90000, 32) == 512, "endpoint capacity below adaptive floor");
    configure(1024, 441, 44100);
    wake(15000, 221);
    Check(wake(20000, 221) == 606 && wake(25000, 165) == 550 &&
        wake(30000, 109) == 494 && wake(35000, 53) == 486, "round fractional period floor up");
}

static void TestQueuePolicy()
{
    for (uint32_t rate : {44100u, 48000u, 96000u, 192000u})
    for (uint32_t block : {32u, 64u, 256u, 1024u})
    for (uint32_t period : {rate / 500, rate / 100, rate / 50})
    {
        StreamQueue q{};
        q.Configure(rate, block, period, rate / 20, 65, 65536, true, 0);
        const auto initial = q.reserve;
        Check(!q.Excess(period + q.reserve + block, period), "normal callback jitter");
        Check(q.Excess(period + q.reserve + q.margin + 10, period) == q.margin + 10, "late worker recovery");
        q.InputReady(100);
        q.Adjust(1100, true);
        Check(q.reserve == initial + q.step, "startup gap adds one millisecond");
        const auto raised = q.reserve;
        q.Adjust(1500, true);
        Check(q.reserve == raised, "one continuous stall");
        q.Adjust(6499, false);
        Check(q.reserve == raised && q.startup, "hold for five stable seconds");
        q.Adjust(6500, false);
        Check(q.reserve == initial && !q.startup, "first reduction ends startup");
        q.Adjust(11500, false);
        Check(q.reserve == q.floor && q.floor >= 65 + (block + 1)/2, "filter and callback floor");
        q.Adjust(31500, true);
        q.InputReady(33000);
        q.Adjust(36499, false);
        Check(q.reserve == q.floor + (q.step + 1)/2 && !q.startup, "playback gap adds half a millisecond");
        q.Adjust(36500, false);
        Check(q.reserve == q.floor, "recover after gameplay gap");
        q.Configure(rate, block, period, rate / 200, 65, 65536, false, 0);
        const auto fixed = q.reserve;
        q.Adjust(50, true);
        Check(q.reserve == fixed && fixed >= q.floor && fixed + period >= rate / 200, "manual fixed queue");

        const uint32_t start = UINT32_MAX - 2000;
        q.Configure(rate, block, period, 0, 65, 65536, true, start);
        Check(q.reserve < q.ceiling && q.ceiling + period <= 65536, "auto headroom");
        for (unsigned i=0;i<30;++i)
        {
            q.Adjust(start + 300*i, true);
            q.Adjust(start + 300*i+50, false);
        }
        Check(q.reserve == q.ceiling, "automatic cap");
        q.Adjust(start + 23000, false);
        Check(q.startup, "a gap resets the fallback window");
        for (unsigned i=0;i<=26;++i) q.Adjust(start + 24000 + i*5000, false);
        Check(q.reserve == q.floor && !q.startup, "recover across clock wrap");
        q.Configure(rate, block, period, 0, 65, 65536, false, 0);
        const auto autoFixed = q.reserve;
        q.Adjust(1000, true);
        q.Adjust(60000, false);
        Check(q.reserve == autoFixed && autoFixed >= 65 + block, "auto fixed queue");
    }
    AudioRingBuffer ring;
    ring.Initialize(8);
    float samples[] = {1,2,3,4,5,6,7,8,9,10,11,12};
    ring.WriteStereo(samples,6,2);
    ring.DiscardFrames(5);
    ring.WriteStereo(samples,6,2);
    ring.BeginRead();
    float l, r;
    for (int i=0; i<7; ++i)
        Check(ring.ReadNext(l,r) && l == (i ? i*2-1 : 11) && r == l+1, "wrapped batch");
    ring.EndRead();
    Check(ring.GetAvailableFrames()==0, "batch publication");
}

int main()
{
    StreamQueue q{};
    q.Configure(48000,64,144,0,65,4096,true,0);
    q.Adjust(15000,false);
    auto before=q.reserve;
    q.Adjust(50000,false,false,true);
    q.Adjust(50100,false,false,true);
    Check(q.reserve==before,"ignore isolated near misses");
    q.Adjust(50200,false,false,true);
    Check(q.reserve==before+12,"guard against repeated low water");
    q.Adjust(62200,false);
    Check(q.reserve==before,"low water guard expires");
    q.Adjust(66000,false,false,true,true);
    Check(q.reserve==before,"ignore a single deferred tail");
    q.Adjust(66100,false,false,true,true);
    Check(q.reserve==before+12,"repeated deferred tails increase source reserve");
    q.Adjust(78000,false,false,false,true);
    q.Adjust(78100,false);
    Check(q.reserve==before+12,"hold reserve after a fresh deferral");
    q.Adjust(90000,false);
    Check(q.reserve==before,"release reserve after stable playback");
    AudioRingBuffer quiet;
    quiet.Initialize(8,false);
    float zeros[16]{};
    Check(quiet.WriteStereo(zeros,8,2) && !quiet.WriteStereo(zeros,8,2) && !quiet.GetDroppedFrames(),"statistics disabled");
    TestClock();
    TestDeviceClock();
    TestEndpointFill();
    TestQueuePolicy();
    TestRingBuffer();
    TestPolyphaseResampler();
    TestConcurrentRingStress();
    std::cout << "RS_ASIO audio queue and resampler tests passed\n";
    return EXIT_SUCCESS;
}
