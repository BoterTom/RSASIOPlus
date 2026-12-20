// Standalone synthetic endpoint. No ASIO driver or Windows audio session.
#include "../RS_ASIO/stdafx.h"
#include "../RS_ASIO/WasapiStreamOutput.h"
#include <cassert>
#include <cmath>

static std::wstring configPath;
std::wstring GetConfigFilePath() { return configPath; }

struct StreamOutputTests
{
    static void Run(bool debug, bool statistics)
    {
        auto stream = std::make_unique<WasapiStreamOutput>();
        auto& s = *stream;
        assert(s.Initialize("default",48000,0,100,128,0,true,false,statistics,true));
        assert(bool(s.m_stats) == (debug && statistics));
        WAVEFORMATEX format{WAVE_FORMAT_IEEE_FLOAT,2,48000,384000,8,32,0};
        s.m_bits = s.m_validBits = 32;
        s.m_float = true;
        s.m_outputSampleRate = 48000;
        s.m_resampler.Initialize(1);
        s.ResetResampler();
        s.m_queue.Configure(48000,128,128,0,65,s.m_ring.GetCapacityFrames(),true,GetTickCount());
        float data[512], out[512];
        auto render = [&](unsigned n) {
            s.RenderFrames(reinterpret_cast<BYTE*>(out),n,&format);
            for (unsigned i=0; i<2*n; ++i) assert(std::isfinite(out[i]));
        };
        std::fill_n(data,512,0.75f);
        s.m_ring.WriteStereo(data,128,2);
        render(128);
        assert(!s.m_blockGap && out[254]==0.75f);
        render(1);
        assert(s.m_blockGap && s.m_newGap);
        float last=out[0];
        std::fill_n(data,512,-0.75f);
        s.m_ring.WriteStereo(data,256,2);
        render(128);
        assert(std::abs(out[0]-last)<0.02f && out[254]==-0.75f);
        s.m_resampleStep=1.00001;
        render(32);
        assert(!s.m_blockGap && !s.m_usingDirectPath && s.HeldFrames()==64);
        assert(std::abs(out[0]+0.75f)<1e-5f);
        s.UpdateResampleStep(32);
        render(256);
        assert(s.m_newGap && out[511]==0);
        render(16);
        assert(s.m_blockGap && !s.m_newGap);
        if (s.m_stats) {
            assert(s.m_stats->startup.gaps==2 && s.m_stats->startup.blocks==1);
            s.m_queue.started = GetTickCount()-46000;
            render(16);
            s.UpdateResampleStep(16);
            assert(s.m_stats->play.blocks==1 && s.m_stats->play.missing==16);
        }
    }
};

int main(int argc,char** argv)
{
    assert(argc==3);
    bool logging=argv[1][0]=='1', debug=argv[2][0]=='1';
    wchar_t path[MAX_PATH]{};
    assert(GetFullPathNameW(L"stream-test.ini",MAX_PATH,path,nullptr));
    configPath=path;
    std::ofstream ini("stream-test.ini");
    ini<<"[Config]\nEnableLogging="<<logging<<"\nEnableDebug="<<debug<<"\n";
    ini.close();
    rslog::InitLog();
    assert(rslog::DebugEnabled()==(logging && debug));
    for (bool stats : {false,true}) StreamOutputTests::Run(logging && debug,stats);
    rslog::CleanupLog();
    std::cout<<"Synthetic stream passed, logging="<<logging<<", debug="<<debug<<"\n";
}
