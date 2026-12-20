#include "../RS_ASIO/stdafx.h"
#include "../RS_ASIO/AudioProcessing.h"
#include <cassert>
#include <cmath>

int main()
{
    using namespace AudioProcessing;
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
