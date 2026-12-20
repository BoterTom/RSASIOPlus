#include "../RS_ASIO/stdafx.h"
#include "../RS_ASIO/AudioProcessing.h"
#include <cassert>
#include <cmath>

#include "../RS_ASIO/FirDispatch.h"
#include <random>

static void TestDirectRoutes()
{
    if (!SupportsAvx2()) return;
    std::mt19937 random(111);
    const float edges[] = { NAN, INFINITY, -INFINITY, -1.f, 1.f, 0.f, -0.f,
        0x1p-32f, -0x1p-32f, 0x1.fffffep-33f, -0x1.fffffep-33f, 0x1.fffffep-1f, 1.5f, -2.f };
    for (unsigned n=8; n<=257; ++n)
    for (float gain : {0.f,0.17f,0.5f,1.f,2.f})
    {
        std::vector<float> input(n*2), copy(n*2), mix(n*2), left(n), right(n), captured(n);
        std::vector<int> l(n), r(n);
        for (auto& x : input) { auto bits = random(); memcpy(&x,&bits,4); }
        std::copy(std::begin(edges),std::end(edges),input.begin());
        AudioProcessing::ToFloatStereo((BYTE*)input.data(),ASIOSTFloat32LSB,2,n,copy.data());
        for (unsigned j=0;j<2*n;++j)
            assert(copy[j]==(std::isfinite(input[j])?input[j]:0.f));
        RenderAvx2(input.data(),l.data(),r.data(),mix.data(),n,gain,true);
        RenderAvx2(input.data(),left.data(),right.data(),nullptr,n,gain,false);
        for (unsigned j=0;j<2*n;++j)
        {
            float v=copy[j]*gain;
            if (!std::isfinite(v)) v=0;
            const auto pcm=int(std::clamp(std::round(double(v)*2147483648.),-2147483648.,2147483647.));
            assert(mix[j]==v && (j%2 ? right:left)[j/2]==v && (j%2 ? r:l)[j/2]==pcm);
        }
        for (auto& i:l) i=int(random());
        CaptureAvx2(l.data(),captured.data(),n,gain,true);
        for (unsigned j=0;j<n;++j) assert(captured[j]==float(l[j]/2147483648.)*gain);
        CaptureAvx2(input.data(),captured.data(),n,gain,false);
        for (unsigned j=0;j<n;++j) assert(captured[j]==mix[j]);
    }
    std::cout<<"AVX2 stereo, stream copy, mono, PCM ties and tails passed\n";
}

int main()
{
    using namespace AudioProcessing;
    TestDirectRoutes();
    for (int v = -32768; v <= 32767; ++v)
    {
        int16_t in = (int16_t)v, out = 0;
        for (auto format : {ASIOSTInt24LSB, ASIOSTInt32LSB, ASIOSTFloat32LSB, ASIOSTFloat64LSB})
        {
            BYTE b[8];
            memset(b, 0xff, sizeof b);
            assert(CopyConvertFormat((BYTE*)&in, ASIOSTInt16LSB, 2, 1, b, format, 8));
            if (format == ASIOSTInt24LSB || format == ASIOSTInt32LSB) assert(b[0] == 0);
            if (format == ASIOSTInt32LSB) assert(b[1] == 0);
            assert(CopyConvertFormat(b, format, 8, 1, (BYTE*)&out, ASIOSTInt16LSB, 2));
            assert(in == out);
        }
    }
    int16_t data[] = {-32768, 32767, 50, -50, 0, 1, 2, 3, 4, -4};
    float mix[10]{};
    ToFloatStereo((BYTE*)data, ASIOSTInt16LSB, 2, 5, mix);
    for (int i=0; i<10; ++i) assert(mix[i] == data[i] / 32768.f);
    float gain = -1;
    ScaleStereo(mix, 5, 2, gain);
    assert(gain == 2);
    assert(CopyConvertFormat((BYTE*)mix, ASIOSTFloat32LSB,4,10,(BYTE*)data, ASIOSTInt16LSB,2));
    assert(data[0] == -32768 && data[1] == 32767 && data[2] == 100 && data[9] == -8);
    std::fill_n(mix,10,1.f);
    ScaleStereo(mix, 5, 0, gain);
    for (int i=0; i<10; ++i) assert(std::abs(mix[i] - (4-i/2)*0.4f) < 1e-6f);
    float invalid[] = {NAN, INFINITY, -INFINITY, 1.5f};
    ToFloatStereo((BYTE*)invalid, ASIOSTFloat32LSB, 1, 4, mix);
    for (int i=0; i<8; ++i) assert(mix[i] == (i<6 ? 0.f : 1.5f));
    std::cout << "PCM round trips, gain and saturation passed\n";
}
