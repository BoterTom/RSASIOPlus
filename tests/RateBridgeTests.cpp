#include "RateBridge.h"
#include <chrono>
#include <cstdio>
#include "Check.h"
#include <memory>

static void CompareFir()
{
    auto simd = std::make_unique<PolyphaseResampler>();
    auto fallback = std::make_unique<PolyphaseResampler>();
    float input[1282]{};
    for (int i=0; i<258; ++i) input[i] = float(std::sin(0.19*i) + std::cos(0.03*i));
    double maxError = 0;
    for (auto ratio : {1.0, 48000./44100., 2.0, 0.5})
    {
        simd->Initialize(ratio);
        fallback->Initialize(ratio, false);
        for (int i=0; i<=16384; ++i)
        {
            float l, r, a, b;
            simd->Process(input, i/16384., l, r);
            fallback->Process(input, i/16384., a, b);
            maxError = std::max({maxError, std::abs(double(l-a)), std::abs(double(r-b))});
            CHECK(std::isfinite(l) && std::isfinite(r) && maxError < 1e-6);
        }
    }
    auto bench = [&](PolyphaseResampler& f) {
        double best = 1e9;
        for (int j=0; j<5; ++j) {
            volatile float sum = 0;
            const auto start = std::chrono::steady_clock::now();
            for (int i=0; i<200000; ++i) {
                float l, r;
                f.Process(input, (i % 1024) / 1024., l,r);
                sum += l+r;
            }
            best = std::min(best, std::chrono::duration<double,std::nano>(std::chrono::steady_clock::now()-start).count()/200000);
        }
        return best;
    };
    printf("AVX2 %d, max diff %.9g, fallback %.1f ns, auto %.1f ns per stereo FIR frame\n",
        SupportsAvx2(), maxError, bench(*fallback), bench(*simd));
}

static void TestRate(uint32_t in, uint32_t out)
{
    auto bridge = std::make_unique<RateBridge>(in, out, 512);
    float data[1024]{}, result[1024]{};
    uint32_t totalIn = 0, totalOut = 0;
    double worst = 0;
    for (int k=0; k<1000; ++k)
    {
        const unsigned frames = 1 + (k * 37) % 119;
        const auto add = bridge->Needed(frames) - bridge->Available();
        CHECK(add <= 512);
        for (unsigned i=0; i<add; ++i) {
            data[2*i] = float(std::sin(double(totalIn+i) * 997 * 6.283185307179586/in));
            data[2*i+1] = -data[2*i];
        }
        totalIn += add;
        bridge->Append(data,add);
        uint32_t consumed;
        CHECK(bridge->Produce(result,frames,consumed) == frames);
        for(unsigned i=0; i<frames; ++i, ++totalOut) {
            const double t = double(totalOut)*in/out -
#ifdef RS_FIR_KAISER
                bridge->Delay();
#else
                64;
#endif
            CHECK(result[2*i] == -result[2*i+1]);
            if (t > 128) worst = std::max(worst, std::abs(result[2*i] - std::sin(t*997*6.283185307179586/in)));
        }
        CHECK(totalIn - bridge->Available() == uint64_t(totalOut) * in/out);
    }
    printf("%u -> %u: worst sine error %.9g\n",in,out,worst);
    CHECK(worst < 0.0001);
    bridge->Reset();
    CHECK(!bridge->Available());
    uint32_t a=0,b=0;
    for (int i=0; i<1600; ++i) {
        unsigned n=1+(i*41)%119, consumed;
        bridge->Append(nullptr,n);
        a+=n;
        b+=bridge->Produce(result,512,consumed);
        CHECK(!bridge->Available() && b==(uint64_t(a)*out+in-1)/in);
    }
}
int main()
{
    CompareFir();
    for (unsigned rate : { 44100u, 88200u, 96000u, 192000u }) {
        TestRate(rate,48000);
        TestRate(48000,rate);
    }
}
