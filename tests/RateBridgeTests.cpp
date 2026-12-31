#include "RateBridge.h"
#include <chrono>
#include <cstdio>
#include "Check.h"
#include <memory>

#ifdef RS_FIR_BLOCK
static void CompareBlocks()
{
    constexpr unsigned count = 127;
    float input[2*(PolyphaseResampler::MaxTaps+count*8+4)]{}, out[2*count];
    for (unsigned i=0; i<sizeof(input)/sizeof(float); ++i)
        input[i]=float(std::sin(0.45*i)+std::cos(0.03*i));
    for (const auto step : {0.5,0.99991,1.,1.00013,48000./44100.,2.,8.}) {
        PolyphaseResampler simd, fallback;
        simd.Initialize(step);
        fallback.Initialize(step,false);
        for (auto phase : {0.,0.99999999,2.375}) {
            for (auto* f : {&simd,&fallback}) {
                f->ProcessBlock(input,phase,step,out,count);
                for (unsigned i=0;i<count;++i) {
                    const auto t=phase+double(i)*step;
                    float l,r;
                    fallback.Process(input+2*unsigned(t),t-unsigned(t),l,r);
                    CHECK(std::abs(l-out[2*i])<1.e-6 && std::abs(r-out[2*i+1])<1.e-6);
                }
            }
        }
    }
    for (unsigned source : {44100u,48000u,96000u,192000u,384000u}) {
        const unsigned dest = source == 48000 ? 44100 : 48000;
        const unsigned phases = dest/std::gcd(source,dest);
        PolyphaseResampler simd, fallback;
        simd.Initialize(double(source)/dest,true,phases,dest);
        fallback.Initialize(double(source)/dest,false,phases,dest);
        for (bool mono : {false,true})
            for (unsigned i=0; i<phases; ++i) {
                float l,r,a,b;
                fallback.ProcessFixed(input,i,mono,l,r);
                simd.ProcessFixed(input,i,mono,a,b);
                CHECK(std::abs(l-a)<1.e-6 && std::abs(r-b)<1.e-6);
            }
    }
}

static void CheckCaptureSkips(unsigned in, unsigned out)
{
    RateBridge bridge(in,out,128,true);
    float x[256], y[512];
    std::fill_n(x,256,1.f);
    uint64_t input=0, output=0;
    for (unsigned i=0; i<300; ++i) {
        unsigned n=1+i*37%127, consumed=0;
        input+=n;
        CHECK(bridge.Append(x,n));
        if (i%7==0) {
            output+=bridge.Produce(y,1,consumed);
            const unsigned skipped=1+i%64;
            input+=skipped;
            output+=bridge.SkipInput(skipped);
        } else output+=bridge.Produce(y,256,consumed);
        CHECK(!bridge.Available() && output==(input*out+in-1)/in);
    }
    bridge.Reset();
    CHECK(bridge.Append(nullptr,128));
    uint32_t consumed=0;
    const auto n=bridge.Produce(y,256,consumed);
    for (unsigned i=0; i<n; ++i) CHECK(y[i]==0.f);
}

static void CheckImpulse(unsigned in, unsigned out, unsigned delay)
{
    // Pin the expected delay independently of Delay(). Put the impulse at
    // the end of a block so the peak must carry across a callback boundary.
    constexpr unsigned block = 65, impulse = block-1;
    const unsigned expected = ((impulse+delay)*out + in/2)/in;
    float x[2*block]{}, y[2*block*4];
    for (bool mono : {false,true}) {
        x[(mono ? 1 : 2)*impulse] = 1.f;
        x[2*impulse+1] = -1.f;
        RateBridge bridge(in,out,block,mono);
        CHECK(bridge.Delay()==delay);
        unsigned frame=0, peak=0;
        float level=0;
        for (unsigned b=0; b<5; ++b) {
            CHECK(bridge.Append(b ? nullptr : x,block));
            uint32_t consumed=0;
            const auto n=bridge.Produce(y,block*4,consumed);
            CHECK(consumed==block);
            for (unsigned i=0; i<n; ++i,++frame) {
                const float l=y[(mono ? 1 : 2)*i];
                CHECK(std::isfinite(l) && (mono || y[2*i+1]==-l));
                if (std::abs(l)>std::abs(level)) { level=l; peak=frame; }
            }
        }
        CHECK(level>0.f && peak==expected);
    }
}
#endif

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
#ifdef RS_FIR_BLOCK
    CompareBlocks();
    CheckCaptureSkips(44100,48000);
    CheckCaptureSkips(48000,44100);
    CheckCaptureSkips(192000,48000);
    CheckImpulse(44100,48000,40);
    CheckImpulse(48000,44100,64);
    CheckImpulse(96000,48000,60);
    CheckImpulse(48000,96000,40);
    CheckImpulse(192000,48000,96);
    CheckImpulse(48000,192000,40);
#endif
    CompareFir();
    for (unsigned rate : { 44100u, 88200u, 96000u, 192000u }) {
        TestRate(rate,48000);
        TestRate(48000,rate);
    }
}
