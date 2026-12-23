// Same endpoint simulation also builds against 1.11 with -Source.
#include "stdafx.h"
#include "WasapiStreamOutput.h"
#include "Check.h"
#include <chrono>
#include <cmath>

std::wstring GetConfigFilePath() { return {}; }
struct StreamOutputTests
{
    static void Bench(bool adaptive) {
        auto worker=std::make_unique<WasapiStreamOutput>();
        auto& s=*worker;
        CHECK(s.Initialize("default",48000,0,100,64,0,true,false,false,false));
        WAVEFORMATEX fmt{WAVE_FORMAT_IEEE_FLOAT,2,48000,384000,8,32,0};
        s.m_bits=s.m_validBits=32;
        s.m_float=true;
        s.m_outputSampleRate=48000;
        s.m_resampler.Initialize(1);
        s.ResetResampler();
        float input[960], output[960];
        for (int i=0;i<960;++i) input[i]=float(std::sin(.05*i));
        CHECK(s.m_ring.WriteStereo(input,256,2));
        using Clock=std::chrono::steady_clock;
        uint64_t ns=0;
        volatile float checksum=0;
        for (unsigned i=0;i<2200;++i) {
            CHECK(s.m_ring.WriteStereo(input,480,2));
            if (adaptive) s.m_resampleStep=i%200<100 ? 1.0002 : .9998;
            const auto start=Clock::now();
            s.RenderFrames(reinterpret_cast<BYTE*>(output),480,&fmt);
            const auto end=Clock::now();
            if (i>=200) ns+=std::chrono::duration_cast<std::chrono::nanoseconds>(end-start).count();
            CHECK(!s.m_blockGap);
            checksum+=output[i%960];
        }
        CHECK(std::isfinite(checksum));
        printf("stream %s %.3f us/480 frames\n",adaptive?"FIR":"direct",ns/2.e6);
    }
};
int main() {
    StreamOutputTests::Bench(false);
    StreamOutputTests::Bench(true);
}
