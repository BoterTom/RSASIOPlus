// Standalone synthetic endpoint. No ASIO driver or Windows audio session.
#include "../RS_ASIO/stdafx.h"
#include "../RS_ASIO/WasapiStreamOutput.h"
#include "Check.h"
#include <cmath>

static std::wstring configPath;
std::wstring GetConfigFilePath() { return configPath; }

struct StreamOutputTests
{
    static void StartupThreshold()
    {
        // 44.1 kHz ASIO / 64 produces up to 70 frames at the game rate.
        // 58 blocks fit in the ring, but a 59th block cannot be published.
        AudioRingBuffer ring;
        CHECK(ring.Initialize(4096));
        float data[140]{};
        const auto target=StreamQueue::PrimeTarget(4096,70,3600+106,480);
        CHECK(target>=3706 && target<=4060);
        while (ring.GetAvailableFrames()<target) CHECK(ring.WriteStereo(data,70,2));
        CHECK(ring.GetAvailableFrames()==4060 && !ring.GetDroppedFrames());
        CHECK(StreamQueue::PrimeTarget(4096,64,823,480)==1303);
        CHECK(StreamQueue::PrimeTarget(4096,64,823,0)==823);
        CHECK(!StreamQueue::PrimeTarget(4096,70,4100,0));
    }

    static void RecoverWithoutSurplus(WasapiStreamOutput& s, const WAVEFORMATEX& format)
    {
        // After one shortened packet, supply exactly one period per wake.
        // No artificial burst is available to clear the outstanding tail.
        float source[2*520], output[2*540];
        std::fill_n(source,2*520,0.25f);
        for (bool direct : {false,true}) {
            s.m_ring.Reset();
            s.ResetResampler();
            s.m_usingDirectPath=direct;
            s.m_fadeGain=1;
            s.m_inGap=false;
            s.m_queue.Configure(48000,64,480,0,41,4096,true,0);
            s.m_queue.reserve=s.m_queue.floor;
            UINT32 padding=240, recovered=0, maxTail=0;
            for (UINT32 i=0;i<1200;++i) {
                CHECK(s.m_ring.WriteStereo(source,i ? 480 : s.InputNeeded(474),2));
                const auto request=720-padding;
                const auto available=s.m_ring.GetAvailableFrames();
                const auto n=s.SelectPacket(request,padding,480,available);
                CHECK((i || n==474) && n<=request && request-n<=60);
                s.RenderFrames(reinterpret_cast<BYTE*>(output),n,&format);
                CHECK(!s.m_blockGap && std::abs(output[2*n-1]-.25f)<1e-5);
                s.UpdateResampleStep(n,request-n,50000+10*i);
                padding=padding+n-480;
                maxTail=(std::max)(maxTail,request-n);
                if (padding==240 && !recovered) recovered=i*10;
            }
            const auto reserve=s.m_ring.GetAvailableFrames()+s.HeldFrames();
            CHECK(recovered && padding==240 && reserve+4>=s.m_queue.floor);
            if (s.m_stats) std::printf("Stream recovery from %s: max tail %u, fill restored at %u ms, reserve %u frames\n",
                direct?"direct":"FIR",maxTail,recovered,reserve);
        }
        // A 128-frame period has less guard than the FIR lookahead.
        s.m_ring.Reset();
        s.ResetResampler();
        s.m_resampleStep=.9999;
        CHECK(s.SelectPacket(128,64,128,128)==128 && s.Direct());
        CHECK(s.m_ring.WriteStereo(source,128,2));
        s.RenderFrames(reinterpret_cast<BYTE*>(output),128,&format);
        CHECK(!s.m_blockGap);
    }

    static void SynchronousRefill(WasapiStreamOutput& s, const WAVEFORMATEX& format)
    {
        s.m_ring.Reset();
        s.ResetResampler();
        s.m_inGap=false;
        auto& q=s.m_queue;
        q.Configure(48000,64,480,0,41,4096,true,0);
        q.fill.Configure(1056,480,48000,true,0);
        q.InputReady(0);
        for (unsigned t=5000; t<=25000; t+=5000) {
            q.ObserveEndpoint(t,q.fill.target-480,480,480,.01,false,false);
            q.Adjust(t,false);
        }
        CHECK(q.fill.target==528 && q.reserve==q.floor);
        float source[960]{}, out[1024]{};
        CHECK(s.m_ring.WriteStereo(source,q.reserve,2));
        UINT32 previous=528;
        for (DWORD i=1; i<=1200; ++i) {
            const auto now=25000+10*i;
            CHECK(s.m_ring.WriteStereo(source,480,2));
            const UINT32 padding=previous-480;
            previous=q.fill.target;
            const auto n=previous-padding;
            CHECK(n<=512 && s.SelectPacket(n,padding,480,s.m_ring.GetAvailableFrames())==n);
            s.RenderFrames(reinterpret_cast<BYTE*>(out),n,&format);
            CHECK(!s.m_blockGap);
            auto queued=s.m_ring.GetAvailableFrames()+s.HeldFrames();
            q.ObserveEndpoint(now,padding,n,n,i<=2?.0112:.010,false,q.Spare(queued),480,.0001);
            s.UpdateResampleStep(n,0,now,false,queued);
        }
        CHECK(q.fill.target==540 && !q.fill.Growing() && q.ControlReserve(false)==q.floor);
        if (s.m_stats) {
            auto& e=s.m_stats->endpoint;
            CHECK(e.failed==1);
            e.Record(540,10,0,false,false,false);
            e.Record(528,5010,5,false,true,false);
            e.Record(534,7010,2,true,false,false);
            e.Record(540,7510,.5,false,false,false);
            e.Record(540,17510,10,false,false,true);
            CHECK(e.firstFloor==5010 && e.levels[0].firstStable==17510);
            CHECK(e.levels[0].seconds==15 && e.levels[1].seconds==2 && e.other==.5 && e.total==17.5);
        }
    }

    static void ShortPacket(WasapiStreamOutput& s, const WAVEFORMATEX& format)
    {
        // Model a late game block. Compare consecutive output to an uninterrupted
        // stream across the partial write and the next two engine wakes.
        float source[4096], output[2048];
        for (unsigned i=0;i<2048;++i) {
            source[2*i]=float(std::sin(.024*i));
            source[2*i+1]=-source[2*i];
        }
        for (double ratio : {1.,1.0002,.9998,48000./44100.,.5}) {
            s.m_ring.Reset();
            s.m_nominalResampleStep=ratio;
            s.m_outputSampleRate=ratio==.5?96000:(ratio>1.01?44100:48000);
            s.m_resampler.Initialize(ratio,true,0,s.m_outputSampleRate);
            s.ResetResampler();
            s.m_inGap=false;
            s.m_fadeGain=1;
            const UINT32 first=s.InputNeeded(474);
            CHECK(s.m_ring.WriteStereo(source,first,2));
            const UINT32 n=s.PlanRender(480,240,480,first);
            CHECK(n>=474 && n<480 && s.InputNeeded(n)<=first && s.InputNeeded(n+1)>first);
            CHECK(s.PlanRender(480,0,480,first)==480);
            CHECK(s.PlanRender(480,240,480,1)==480);
            s.m_adaptiveLatency=false;
            CHECK(s.PlanRender(480,240,480,first)==480);
            s.m_adaptiveLatency=true;
            s.RenderFrames(reinterpret_cast<BYTE*>(output),n,&format);
            CHECK(!s.m_blockGap);
            CHECK(s.m_ring.WriteStereo(source+first*2,2048-first,2));
            const auto next=s.PlanRender(960-n,240+n-480,480,2048-first);
            CHECK(n+next==960);
            s.RenderFrames(reinterpret_cast<BYTE*>(output+2*n),next,&format);
            CHECK(!s.m_blockGap);
            for (unsigned j=100;j<960;++j) {
                CHECK(std::abs(output[j*2]-std::sin(.024*j*ratio))<.0001);
                CHECK(output[j*2]==-output[j*2+1]);
            }
        }
        // First wake can arrive before the producer has delivered more audio.
        s.m_ring.Reset();
        s.m_outputSampleRate=48000;
        s.m_nominalResampleStep=1;
        s.m_resampler.Initialize(1);
        s.ResetResampler();
        s.m_queue.Configure(48000,64,480,0,41,s.m_ring.GetCapacityFrames(),true,0);
        CHECK(s.m_queue.reserve==103);
        CHECK(s.m_ring.WriteStereo(source,720+103+480,2));
        s.RenderFrames(reinterpret_cast<BYTE*>(output),720,&format);
        s.RenderFrames(reinterpret_cast<BYTE*>(output),480,&format);
        CHECK(!s.m_blockGap && s.m_ring.GetAvailableFrames()==103);
    }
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
        CHECK(StreamFill::FillTarget(960,480,true)==720);
        CHECK(StreamFill::FillTarget(480,480,true)==480);
        CHECK(StreamFill::FillTarget(960,480,false)==960);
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
        s.UpdateResampleStep(32,0,GetTickCount());
        render(256);
        CHECK(s.m_newGap && out[511]==0);
        render(16);
        CHECK(s.m_blockGap && !s.m_newGap);
        if (s.m_stats) {
            CHECK(s.m_stats->startup.gaps==2 && s.m_stats->startup.blocks==1);
            s.m_queue.InputReady(s.m_sessionStart);
            s.m_queue.Adjust(s.m_sessionStart+5000,false);
            render(16);
            s.UpdateResampleStep(16,0,GetTickCount());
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
        ShortPacket(s,format);
        RecoverWithoutSurplus(s,format);
        SynchronousRefill(s,format);
        // A volume hint only arms the countdown. It must also work without diagnostics.
        s.m_sessionStart = 1000;
        s.m_queue.Configure(48000,64,480,0,41,4096,true,s.m_sessionStart);
        s.m_volumeHint.Begin();
        s.m_ring.Reset();
        s.ResetResampler();
        s.m_inGap=s.m_low=false;
        CHECK(s.m_ring.WriteStereo(data,128,2));
        if (s.m_stats) *s.m_stats = {};
        auto tick = [&](DWORD ms) {
            CHECK(s.m_ring.WriteStereo(data,128,2));
            render(128);
            CHECK(!s.m_blockGap);
            s.UpdateResampleStep(128,0,s.m_sessionStart+ms);
        };
        ++StreamVolumeHint::writes[0];
        ++StreamVolumeHint::writes[1];
        tick(1000);
        CHECK(!s.m_queue.volumeHint);
        ++StreamVolumeHint::writes[0];
        tick(3100);
        CHECK(s.m_queue.volumeHint && s.m_queue.startup);
        tick(8099);
        CHECK(s.m_queue.startup);
        tick(8100);
        CHECK(!s.m_queue.startup);
        if (s.m_stats) CHECK(s.m_stats->volumeHintMs==3100 && s.m_stats->firstReductionMs==8100);
        s.m_volumeHint.Begin();
        CHECK(!s.m_volumeHint.Ready());
    }
};

int main(int argc,char** argv)
{
    CHECK(argc==3);
    StreamOutputTests::StartupThreshold();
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
