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
    float constantWindow[PolyphaseResampler::TapCount * 2];
    for (std::size_t i = 0; i < PolyphaseResampler::TapCount; ++i)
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
    float rampWindow[PolyphaseResampler::TapCount * 2];
    for (std::size_t i = 0; i < PolyphaseResampler::TapCount; ++i)
    {
        rampWindow[i * 2] = (float)i;
        rampWindow[i * 2 + 1] = -(float)i;
    }
    float left = 0.0f;
    float right = 0.0f;
    resampler->Process(rampWindow, 0.0, left, right);
    const std::size_t center = PolyphaseResampler::TapCount / 2;
    Check(std::fabs(left - (float)center) < 1.0e-4f, "unity-rate center sample");
    Check(std::fabs(right + (float)center) < 1.0e-4f, "unity-rate stereo center sample");

    // A 2:1 downsampling filter should strongly reject a source tone above the
    // destination Nyquist frequency (0.4 cycles/source-frame > 0.25).
    std::unique_ptr<PolyphaseResampler> downsampler(new PolyphaseResampler());
    downsampler->Initialize(2.0);
    float highTone[PolyphaseResampler::TapCount * 2];
    for (std::size_t i = 0; i < PolyphaseResampler::TapCount; ++i)
    {
        const double sample = std::sin(2.0 * 3.14159265358979323846 * 0.4 * ((int)i - (int)center));
        highTone[i * 2] = (float)sample;
        highTone[i * 2 + 1] = (float)sample;
    }
    downsampler->Process(highTone, 0.0, left, right);
    Check(std::fabs(left) < 0.08f && std::fabs(right) < 0.08f, "downsampling alias rejection");

    // A 48 kHz -> 44.1 kHz conversion must suppress frequencies above the
    // destination Nyquist (0.5 / (48000 / 44100) cycles per source frame).
    std::unique_ptr<PolyphaseResampler> rateConverter(new PolyphaseResampler());
    rateConverter->Initialize(48000.0 / 44100.0);
    float nearNyquist[PolyphaseResampler::TapCount * 2];
    const double passbandFrequency = 0.40;
    for (std::size_t i = 0; i < PolyphaseResampler::TapCount; ++i)
    {
        const double sample = std::cos(2.0 * 3.14159265358979323846 * passbandFrequency *
            ((int)i - (int)center));
        nearNyquist[i * 2] = (float)sample;
        nearNyquist[i * 2 + 1] = (float)sample;
    }
    rateConverter->Process(nearNyquist, 0.0, left, right);
    Check(std::fabs(left - 1.0f) < 0.02f && std::fabs(right - 1.0f) < 0.02f,
        "48 kHz to 44.1 kHz passband preservation");

    const double stopbandFrequency = 0.459;
    for (std::size_t i = 0; i < PolyphaseResampler::TapCount; ++i)
    {
        const double sample = std::cos(2.0 * 3.14159265358979323846 * stopbandFrequency *
            ((int)i - (int)center));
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
            clock.Update(error + (i % 2 ? 0.0006 : -0.0006), dt, i > 100 + 6 / dt);
            error += dt * (drift - clock.correction);
            Check(std::abs(clock.correction) <= 0.001, "bounded clock correction");
        }
        Check(std::abs(error) < 0.00001, "clock converges to target");
        Check(std::abs(clock.correction - drift) < 0.000005, "clock tracks device drift");
    }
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
        q.Adjust(100, true);
        Check(q.reserve > initial, "raise after gap");
        const auto raised = q.reserve;
        q.Adjust(500, true);
        Check(q.reserve == raised, "one continuous stall");
        q.Adjust(3499, false);
        Check(q.reserve == raised, "hold while loading");
        q.Adjust(3500, false);
        Check(q.reserve == initial, "recover during loading");
        q.Adjust(6500, false);
        Check(q.reserve == q.floor && q.floor >= 65 + (block + 1)/2, "filter and callback floor");
        q.Adjust(44000, true);
        q.Adjust(47000, false);
        Check(q.reserve == q.floor, "late startup glitch has short hold");
        q.Adjust(48000, true);
        q.Adjust(59999, false);
        Check(q.reserve > q.floor, "longer hold in gameplay");
        q.Adjust(60000, false);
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
        for (unsigned i=1;i<=15;++i) q.Adjust(start + 9000 + i*3000, false);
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
    q.Adjust(45000,false);
    auto before=q.reserve;
    q.Adjust(50000,false,false,true);
    q.Adjust(50100,false,false,true);
    Check(q.reserve==before,"ignore isolated near misses");
    q.Adjust(50200,false,false,true);
    Check(q.reserve==before+24,"guard against repeated low water");
    q.Adjust(62200,false);
    Check(q.reserve==before,"low water guard expires");
    AudioRingBuffer quiet;
    quiet.Initialize(8,false);
    float zeros[16]{};
    Check(quiet.WriteStereo(zeros,8,2) && !quiet.WriteStereo(zeros,8,2) && !quiet.GetDroppedFrames(),"statistics disabled");
    TestClock();
    TestQueuePolicy();
    TestRingBuffer();
    TestPolyphaseResampler();
    TestConcurrentRingStress();
    std::cout << "RS_ASIO audio queue and resampler tests passed\n";
    return EXIT_SUCCESS;
}
