// Standalone synthetic endpoint. No ASIO driver or Windows audio session.
#include "../RS_ASIO/stdafx.h"
#include "../RS_ASIO/WasapiStreamOutput.h"
#include "Check.h"
#include <cmath>

static std::wstring configPath;
std::wstring GetConfigFilePath() { return configPath; }

struct StreamOutputTests
{
    static void Run(bool debug, bool statistics)
    {
        auto stream = std::make_unique<WasapiStreamOutput>();
        auto& s = *stream;
        CHECK(s.Initialize("default",48000,0,100,128,0,true,false,statistics,true));
        CHECK(bool(s.m_stats) == (debug && statistics));
        WAVEFORMATEX format{WAVE_FORMAT_IEEE_FLOAT,2,48000,384000,8,32,0};
        s.m_bits = s.m_validBits = 32;
        s.m_float = true;
        s.m_outputSampleRate = 48000;
        s.m_resampler.Initialize(1);
        s.ResetResampler();
        s.m_sessionStart=GetTickCount();
        s.m_queue.Configure(48000,128,128,0,41,s.m_ring.GetCapacityFrames(),true,GetTickCount());
        CHECK(s.m_taps==81 && s.m_queue.floor==111);
        CHECK(StreamQueue::FillTarget(960,480,true)==720);
        CHECK(StreamQueue::FillTarget(480,480,true)==480);
        CHECK(StreamQueue::FillTarget(960,480,false)==960);
        float data[512], out[512];
        auto render = [&](unsigned n) {
            s.RenderFrames(reinterpret_cast<BYTE*>(out),n,&format);
            for (unsigned i=0; i<2*n; ++i) CHECK(std::isfinite(out[i]));
        };
        std::fill_n(data,512,0.75f);
        s.m_ring.WriteStereo(data,128,2);
        render(128);
        CHECK(!s.m_blockGap && out[254]==0.75f);
        render(1);
        CHECK(s.m_blockGap && s.m_newGap);
        float last=out[0];
        std::fill_n(data,512,-0.75f);
        s.m_ring.WriteStereo(data,256,2);
        render(128);
        CHECK(std::abs(out[0]-last)<0.02f && out[254]==-0.75f);
        s.m_resampleStep=1.00001;
        render(32);
        CHECK(!s.m_blockGap && !s.m_usingDirectPath && s.HeldFrames()==40);
        CHECK(std::abs(out[0]+0.75f)<1e-5f);
        s.UpdateResampleStep(32);
        render(256);
        CHECK(s.m_newGap && out[511]==0);
        render(16);
        CHECK(s.m_blockGap && !s.m_newGap);
        if (s.m_stats) {
            CHECK(s.m_stats->startup.gaps==2 && s.m_stats->startup.blocks==1);
            s.m_sessionStart = GetTickCount()-46000;
            render(16);
            s.UpdateResampleStep(16);
            CHECK(s.m_stats->play.blocks==1 && s.m_stats->play.missing==16);
        }
        // Sustain drift, wrap the ring and verify a seamless transition to FIR.
        s.m_ring.Reset();
        s.ResetResampler();
        s.m_fadeGain=1.f; s.m_inGap=false;
        unsigned submitted=0;
        double time=0;
        for (int i=0;i<500;++i) {
            s.m_resampleStep = i<4 ? 1. : (i<250 ? 1.0002 : .9998);
            const unsigned n=i==0?192:127;
            for (unsigned j=0;j<n;++j) {
                data[2*j]=float(std::sin(0.1*(submitted+j)));
                data[2*j+1]=-data[2*j];
            }
            CHECK(s.m_ring.WriteStereo(data,n,2));
            submitted+=n;
            render(127);
            CHECK(!s.m_blockGap);
            for (unsigned j=0;j<127;++j) {
                CHECK(std::abs(out[2*j]-std::sin(0.1*time))<0.0001);
                CHECK(out[2*j]==-out[2*j+1]);
                time+=s.m_resampleStep;
            }
        }
        CHECK(s.m_ring.GetAvailableFrames()+s.HeldFrames()>=64);
    }
};

int main(int argc,char** argv)
{
    CHECK(argc==3);
    bool logging=argv[1][0]=='1', debug=argv[2][0]=='1';
    wchar_t path[MAX_PATH]{};
    CHECK(GetFullPathNameW(L"stream-test.ini",MAX_PATH,path,nullptr));
    configPath=path;
    std::ofstream ini("stream-test.ini");
    ini<<"[Config]\nEnableLogging="<<logging<<"\nEnableDebug="<<debug<<"\n";
    ini.close();
    rslog::InitLog();
    CHECK(rslog::DebugEnabled()==(logging && debug));
    for (bool stats : {false,true}) StreamOutputTests::Run(logging && debug,stats);
    rslog::CleanupLog();
    std::cout<<"Synthetic stream passed, logging="<<logging<<", debug="<<debug<<"\n";
}
