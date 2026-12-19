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
    int16_t data[] = {-20000, 20000};
    assert(DoSoftwareVolumeDsp((BYTE*)data, ASIOSTInt16LSB, 2, 0.005f));
    assert(data[0] == -100 && data[1] == 100);
    assert(DoSoftwareVolumeDsp((BYTE*)data, ASIOSTInt16LSB, 2, 400.f));
    assert(data[0] == -32768 && data[1] == 32767);
    std::cout << "PCM round trips, gain and saturation passed\n";
}
