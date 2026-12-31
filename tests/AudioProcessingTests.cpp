#include "../RS_ASIO/stdafx.h"
#include "../RS_ASIO/AudioProcessing.h"
#include "Check.h"
#include <cmath>

#include "../RS_ASIO/FirDispatch.h"
#include <random>

std::wstring GetConfigFilePath() { return {}; }
static void TestDirectRoutes()
{
    if (!SupportsAvx2()) return;
    std::mt19937 random(111);
    const float edges[] = { NAN, INFINITY, -INFINITY, -1.f, 1.f, 0.f, -0.f,
        0x1p-32f, -0x1p-32f, 0x1.fffffep-33f, -0x1.fffffep-33f, 0x1.fffffep-1f, 1.5f, -2.f };
    for (unsigned n=8; n<=257; ++n)
    for (float gain : {0.f,0x1p-100f,0.17f,0.5f,1.f,2.f})
    {
        std::vector<float> input(n*2), copy(n*2), left(n), right(n), captured(n);
        std::vector<int> l(n), r(n);
        for (auto& x : input) { auto bits = random(); memcpy(&x,&bits,4); }
        std::copy(std::begin(edges),std::end(edges),input.begin());
        AudioProcessing::ToFloatStereo((BYTE*)input.data(),ASIOSTFloat32LSB,2,n,copy.data());
        for (unsigned j=0;j<2*n;++j)
            CHECK(copy[j]==(std::isfinite(input[j])?input[j]:0.f));
        RenderAvx2(input.data(),l.data(),r.data(),n,gain,true);
        RenderAvx2(input.data(),left.data(),right.data(),n,gain,false);
        for (unsigned j=0;j<2*n;++j)
        {
            float v=copy[j]*gain;
            if (!std::isfinite(v)) v=0;
            const auto pcm=int(std::clamp(std::round(double(v)*2147483648.),-2147483648.,2147483647.));
            CHECK((j%2 ? right:left)[j/2]==v && (j%2 ? r:l)[j/2]==pcm);
            copy[j]=v;
        }
        for (auto& i:l) i=int(random());
        CaptureAvx2(l.data(),captured.data(),n,gain,true);
        for (unsigned j=0;j<n;++j) CHECK(captured[j]==float(l[j]/2147483648.)*gain);
        CaptureAvx2(input.data(),captured.data(),n,gain,false);
        for (unsigned j=0;j<n;++j) CHECK(captured[j]==copy[j]);
    }
    std::cout<<"AVX2 stereo, mono, PCM ties and tails passed\n";
}

static void TestPcmAlignment()
{
    using namespace AudioProcessing;
    // Compare fused SSE2 with integer quantization and the gain/ramp fallback.
    {
        std::mt19937 rng(14);
        int32_t samples[1031] = {INT32_MIN, INT32_MAX, -32768, 32768, -32767, 32767, -32769, 32769};
        for (int i=8; i<1031; ++i) samples[i]=int32_t(rng());
        for (float gain : {0.f, .17f, .5f, 1.f, 1.5f, 10.f}) {
            int16_t pcm[1031];
            CapturePcm16((BYTE*)samples, (BYTE*)pcm, 1031, gain);
            for (int i=0; i<1031; ++i) {
                const double scaled = gain==1.f ? double(samples[i])/65536. :
                    double(float(samples[i])*0x1p-31f*gain)*32768.;
                CHECK(pcm[i]==std::clamp(std::round(scaled),-32768.,32767.));
            }
        }
    }
    const ASIOSampleType aligned[] = {ASIOSTInt32LSB16, ASIOSTInt32LSB18, ASIOSTInt32LSB20, ASIOSTInt32LSB24};
    const unsigned bits[] = {16, 18, 20, 24};
    for (unsigned k = 0; k < std::size(aligned); ++k)
    {
        const auto format = aligned[k];
        const int scale = 1 << (bits[k] - 1);
        const float src[] = {-1.5f, -.5f, -.5f/scale, 0.f, .5f/scale, .5f, 1.f, NAN, INFINITY};
        const int32_t expected[] = {-scale, -scale/2, -1, 0, 1, scale/2, scale-1, 0, 0};
        constexpr DWORD n = DWORD(std::size(src));
        int32_t pcm[n], wave[n];
        float decoded[n];
        CHECK(GetAsioSampleTypeNumBytes(format) == 4);
        CHECK(CopyConvertFormat((BYTE*)src, ASIOSTFloat32LSB, 4, n, (BYTE*)pcm, format, 4));
        CHECK(!memcmp(expected, pcm, sizeof(pcm)));
        CHECK(CopyConvertFormat((BYTE*)pcm, format, 4, n, (BYTE*)decoded, ASIOSTFloat32LSB, 4));
        CopyToValidPcm((BYTE*)pcm, format, 4, n, (BYTE*)wave, 4, 4, WORD(bits[k]));
        for (unsigned i = 0; i < n; ++i)
        {
            CHECK(decoded[i] == float(expected[i]) / scale);
            CHECK(uint32_t(wave[i]) == (uint32_t(expected[i]) << (32 - bits[k])));
        }
        CHECK(CopyConvertFormat((BYTE*)wave, ASIOSTInt32LSB, 4, n, (BYTE*)pcm, format, 4));
        CHECK(!memcmp(expected, pcm, sizeof(pcm)));
        CHECK(!CopyConvertFormat((BYTE*)pcm, format, 3, n, (BYTE*)decoded, ASIOSTFloat32LSB, 4));
    }
    // At 20 valid bits in a 24-bit container, rounding 7.75 to 8 first
    // would give 16 rather than 0. Leave the other channel untouched.
    const double values[] = {7.75, 8., -7.75, -8., 8388608., -8388608.};
    const uint32_t expected[] = {0, 16, 0, 0xfffff0, 0x7ffff0, 0x800000};
    double source[6];
    uint32_t result[6];
    for (int i = 0; i < 6; ++i) source[i] = values[i] / 8388608.;
    memset(result, 0xad, sizeof(result));
    CopyToValidPcm((BYTE*)source, ASIOSTFloat64LSB, 8, 6, (BYTE*)result, 4, 3, 20);
    for (int i = 0; i < 6; ++i) CHECK(result[i] == (0xad000000u | expected[i]));
    CHECK(!GetConverter(ASIOSTInt16MSB, ASIOSTFloat32LSB));
    CHECK(!GetConverter(ASIOSTInt32LSB, ASIOSampleType(21)));
    CHECK(!GetConverter(ASIOSampleType(-1), ASIOSTInt32LSB24));
}

int main()
{
    using namespace AudioProcessing;
    TestDirectRoutes();
    TestPcmAlignment();
    for (WORD bytes : {2,3,4,8})
    for (DWORD frames : {1,3,4,7,64,129}) {
        std::vector<BYTE> data(2*bytes*frames+1,0xad);
        for (DWORD i=0; i<frames*bytes; ++i) data[i]=BYTE(17*i);
        ExpandMono(data.data(),bytes,frames);
        CHECK(data.back()==0xad);
        for (DWORD i=0; i<frames; ++i)
            for (WORD j=0; j<2*bytes; ++j)
                CHECK(data[2*i*bytes+j]==BYTE(17*(i*bytes+j%bytes)));
    }
    CHECK(DurationToAudioFrames(AudioFramesToDuration(64,48000),48000)==64);
    CHECK(RefTimeToMilisecs(13333)==1.3333);
    int32_t wide[]={INT32_MAX,INT32_MIN,32767,32768,-32768,-32769};
    float converted[6];
    const auto from32 = GetConverter(ASIOSTInt32LSB,ASIOSTFloat32LSB);
    CHECK(from32);
    from32((BYTE*)wide,4,(BYTE*)converted,4,6);
    for (int i=0; i<6; ++i) CHECK(converted[i]==wide[i]/2147483648.f);
    float invalidFloat[] = {NAN,INFINITY,-INFINITY,0.f,1.5f,NAN};
    const auto same32 = GetConverter(ASIOSTFloat32LSB,ASIOSTFloat32LSB);
    CHECK(same32);
    same32((BYTE*)invalidFloat,4,(BYTE*)converted,4,6);
    for (int i=0; i<6; ++i) CHECK(converted[i]==(i==4 ? 1.5f : 0.f));
    int16_t shortPcm[6]{};
    CHECK(CopyConvertFormat((BYTE*)wide,ASIOSTInt32LSB,4,6,(BYTE*)shortPcm,ASIOSTInt16LSB,2));
    const int16_t expected[]={32767,-32768,0,1,-1,-1};
    CHECK(!memcmp(expected,shortPcm,sizeof(expected)));
    CopyToValidPcm((BYTE*)wide, ASIOSTInt32LSB, 4, 6, (BYTE*)wide, 4, 4, 16);
    for (int i=0;i<6;++i) CHECK(wide[i]==expected[i]*65536);
    unsigned remaining=0;
    float block[128],level=0;
    std::fill_n(block,128,1.f);
    Ramp(block,32,1,level,remaining,48000);
    Ramp(block+64,32,1,level,remaining,48000);
    for (int i=0;i<64;++i) CHECK(std::abs(block[2*i]-(std::min)(1.f,(i+1)/48.f))<1.e-6f);
    for (unsigned size : {16u,32u}) {
        float mono[65], gain=0.f;
        std::fill_n(mono,65,1.f);
        for (unsigned offset=0; offset<64; offset+=size)
            Ramp(mono+offset,size,1.f,gain,remaining,48000,true);
        CHECK(gain==1.f && !remaining && mono[64]==1.f);
        for (int j=0;j<64;++j) CHECK(std::abs(mono[j]-block[2*j])<1.e-6f);
    }
    unsigned char packed[15]{};
    float decoded[5];
    for (int i=0;i<5;++i) memcpy(packed+i*3,((BYTE*)&wide[i])+1,3);
    CHECK(CopyConvertFormat(packed,ASIOSTInt24LSB,3,5,(BYTE*)decoded,ASIOSTFloat32LSB,4));
    for (int i=0;i<5;++i) CHECK(decoded[i]==wide[i]/2147483648.f);
    for (int v = -32768; v <= 32767; ++v)
    {
        int16_t in = (int16_t)v, out = 0;
        for (auto format : {ASIOSTInt24LSB, ASIOSTInt32LSB, ASIOSTFloat32LSB, ASIOSTFloat64LSB,
                            ASIOSTInt32LSB16, ASIOSTInt32LSB18, ASIOSTInt32LSB20, ASIOSTInt32LSB24})
        {
            BYTE b[8];
            memset(b, 0xff, sizeof b);
            CHECK(CopyConvertFormat((BYTE*)&in, ASIOSTInt16LSB, 2, 1, b, format, 8));
            if (format == ASIOSTInt24LSB || format == ASIOSTInt32LSB) CHECK(b[0] == 0);
            if (format == ASIOSTInt32LSB) CHECK(b[1] == 0);
            CHECK(CopyConvertFormat(b, format, 8, 1, (BYTE*)&out, ASIOSTInt16LSB, 2));
            CHECK(in == out);
        }
    }
    int16_t data[] = {-32768, 32767, 50, -50, 0, 1, 2, 3, 4, -4};
    float mix[10]{};
    ToFloatStereo((BYTE*)data, ASIOSTInt16LSB, 2, 5, mix);
    for (int i=0; i<10; ++i) CHECK(mix[i] == data[i] / 32768.f);
    float gain = -1;
    Ramp(mix, 5, 2, gain, remaining, 5000);
    CHECK(gain == 2);
    CHECK(CopyConvertFormat((BYTE*)mix, ASIOSTFloat32LSB,4,10,(BYTE*)data, ASIOSTInt16LSB,2));
    CHECK(data[0] == -32768 && data[1] == 32767 && data[2] == 100 && data[9] == -8);
    std::fill_n(mix,10,1.f);
    Ramp(mix, 5, 0, gain, remaining, 5000);
    for (int i=0; i<10; ++i) CHECK(std::abs(mix[i] - (4-i/2)*0.4f) < 1e-6f);
    float invalid[] = {NAN, INFINITY, -INFINITY, 1.5f};
    ToFloatStereo((BYTE*)invalid, ASIOSTFloat32LSB, 1, 4, mix);
    for (int i=0; i<8; ++i) CHECK(mix[i] == (i<6 ? 0.f : 1.5f));
    std::cout << "PCM round trips, gain and saturation passed\n";
}
