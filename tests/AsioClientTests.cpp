// x86 test executable. Uses its own in-process fixture through the normal driver factory.
#include "../RS_ASIO/stdafx.h"
#include "../RS_ASIO/RSAsioAudioClient.h"
#include "../RS_ASIO/RSAsioDevice.h"
#include "../RS_ASIO/Configurator.h"
#include <cassert>
#include <cmath>

std::wstring GetConfigFilePath() { return {}; }
static unsigned gameRate;
unsigned GetGameSampleRate() { return gameRate; }
const RSStreamOutputConfig& GetStreamOutputConfig() { static RSStreamOutputConfig cfg{}; return cfg; }
static ASIOCallbacks callbacks;
static unsigned running, alive;
static double rate;
struct Driver : IAsioDriver {
    float left[2][64]{};
    short right[2][64]{};
    float in[2][64]{};
    Driver() { ++alive; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID,void**) override { return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { auto n=--refs; if (!n) {--alive; delete this;} return n; }
    ULONG refs = 1;
    ASIOBool init(void*) override { return ASIOTrue; }
    void getDriverName(char* s) override { strcpy_s(s,32,"Synthetic"); }
    long getDriverVersion() override { return 1; }
    void getErrorMessage(char* s) override { *s=0; }
    ASIOError start() override { assert(!running++); return ASE_OK; }
    ASIOError stop() override { assert(!--running); return ASE_OK; }
    ASIOError getChannels(long* a,long* b) override {*a=1;*b=2;return ASE_OK;}
    ASIOError getLatencies(long* a,long* b) override {*a=*b=64;return ASE_OK;}
    ASIOError getBufferSize(long* a,long* b,long* c,long* d) override {*a=*b=*c=64;*d=0;return ASE_OK;}
    ASIOError canSampleRate(double r) override {return r==rate ? ASE_OK : ASE_NoClock;}
    ASIOError getSampleRate(double* r) override {*r=rate; return ASE_OK;}
    ASIOError setSampleRate(double r) override {return canSampleRate(r);}
    ASIOError getClockSources(ASIOClockSource*,long*) override {return ASE_NotPresent;}
    ASIOError setClockSource(long) override {return ASE_NotPresent;}
    ASIOError getSamplePosition(ASIOSamples*,ASIOTimeStamp*) override {return ASE_NotPresent;}
    ASIOError getChannelInfo(ASIOChannelInfo* i) override {
        i->type=i->channel ? ASIOSTInt16LSB : ASIOSTFloat32LSB;
        return ASE_OK;
    }
    ASIOError createBuffers(ASIOBufferInfo* b,long n,long size,ASIOCallbacks* c) override {
        assert(n==3 && size==64);
        for (int i=0;i<2;++i) {
            b[0].buffers[i]=left[i]; b[1].buffers[i]=right[i]; b[2].buffers[i]=in[i];
            std::fill_n(in[i],64,0.25f);
        }
        callbacks=*c;
        return ASE_OK;
    }
    ASIOError disposeBuffers() override {assert(!running);return ASE_OK;}
    ASIOError controlPanel() override {return ASE_NotPresent;}
    ASIOError future(long,void*) override {return ASE_NotPresent;}
    ASIOError outputReady() override {return ASE_OK;}
};
struct Factory : ComBaseUnknown<IClassFactory> {
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown*, REFIID, void** out) override { *out=new Driver; return S_OK; }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL) override { return S_OK; }
};
#pragma comment(linker,"/EXPORT:DllGetClassObject=_DllGetClassObject@12,PRIVATE")
extern "C" HRESULT __stdcall DllGetClassObject(REFCLSID,REFIID,void** out) { *out=new Factory; return S_OK; }

static void Run()
{
    char path[MAX_PATH]{};
    assert(GetModuleFileNameA(nullptr,path,MAX_PATH));
    auto* h=new AsioSharedHost(CLSID{},path);
    assert(h->IsValid());
    auto* drv=static_cast<Driver*>(h->GetDriver());
    HANDLE events[]{CreateEventW(nullptr,FALSE,FALSE,nullptr), CreateEventW(nullptr,FALSE,FALSE,nullptr)};
    auto open=[&](bool output) {
        RSAsioDevice::Config cfg{};
        cfg.isOutput=output;cfg.numAsioChannels=output?2:1;
        auto* device=new RSAsioDevice(*h,L"test",cfg);
        auto* client=new RSAsioAudioClient(*device);
        device->Release();
        WAVEFORMATEX* mix = nullptr;
        assert(client->GetMixFormat(&mix)==S_OK && mix->nSamplesPerSec==gameRate);
        CoTaskMemFree(mix);
        WAVEFORMATEX fmt{WAVE_FORMAT_IEEE_FLOAT,2,gameRate,gameRate*8,8,32,0};
        assert(client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE,AUDCLNT_STREAMFLAGS_EVENTCALLBACK,13333,13333,&fmt,nullptr)==S_OK);
        assert(client->SetEventHandle(events[output])==S_OK);
        return client;
    };
    auto* out=open(true);
    auto* in=open(false);
    IAudioRenderClient* w=nullptr;
    IAudioCaptureClient* r=nullptr;
    assert(out->GetService(IID_PPV_ARGS(&w))==S_OK);
    assert(in->GetService(IID_PPV_ARGS(&r))==S_OK);
    UINT32 n=0;
    assert(out->GetBufferSize(&n)==S_OK && n==unsigned(std::ceil(64*gameRate/rate)));
    BYTE* p=nullptr;
    assert(w->GetBuffer(n,&p)==S_OK);
    assert(out->Reset()==AUDCLNT_E_BUFFER_OPERATION_PENDING);
    assert(w->ReleaseBuffer(n,AUDCLNT_BUFFERFLAGS_SILENT)==S_OK);
    assert(out->Reset()==S_OK);
    assert(out->Start()==S_OK && in->Start()==S_OK);
    callbacks.bufferSwitch(-1,0);
    UINT64 position=0;
    for (int i=0;i<2000;++i) {
        if (WaitForSingleObject(events[1],0)==WAIT_OBJECT_0) {
            assert(w->GetBuffer(n,&p)==S_OK);
            for (unsigned j=0;j<n;++j) {
                ((float*)p)[2*j]=0.5f;
                ((float*)p)[2*j+1]=-0.25f;
            }
            assert(w->ReleaseBuffer(n,0)==S_OK);
        }
        callbacks.bufferSwitch(i%2,0);
        // The 129-tap filter needs its entire source window before the DC check.
        if (i*64*gameRate/rate >= 129) {
            for (int j=0;j<64;++j) {
                if (std::abs(drv->left[i%2][j]-0.5f)>=1e-5f) { fprintf(stderr,"failure at rate %.0f block %d sample %d values %g %d\n",rate,i,j,drv->left[i%2][j],drv->right[i%2][j]); abort(); }
                assert(drv->right[i%2][j]==-8192);
            }
        }
        assert(WaitForSingleObject(events[0],0)==WAIT_OBJECT_0);
        DWORD flags; UINT32 frames; UINT64 pos,t;
        assert(r->GetBuffer(&p,&frames,&flags,&pos,&t)==S_OK && t && !flags && pos==position);
        if (i*64>=129) for (unsigned j=0;j<frames*2;++j) assert(std::abs(((float*)p)[j]-0.25f)<1e-5f);
        position+=frames;
        assert(r->ReleaseBuffer(frames)==S_OK);
    }
    assert(out->Stop()==S_OK && running==1);
    assert(in->Stop()==S_OK && !running);
    assert(out->Release()>0 && in->Release()>0);
    w->Release(); r->Release();
    h->Release();
    assert(!alive);
    for (auto e:events) CloseHandle(e);
    printf("Game %u / ASIO duplex %.0f Hz passed\n",gameRate,rate);
}
int main() {
    for(unsigned game : {48000u,44100u})
        for(double r : {48000.,44100.,96000.,192000.}) { gameRate=game; rate=r; Run(); }
}
