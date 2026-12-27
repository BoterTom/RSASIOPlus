// x86 test executable. Uses its own in-process fixture through the normal driver factory.
#include "stdafx.h"
#include "RSAsioAudioClient.h"
#include "RSAsioDevice.h"
#include "Configurator.h"
#include "Check.h"
#include <cmath>

std::wstring GetConfigFilePath() { return {}; }
static unsigned gameRate;
unsigned GetGameSampleRate() { return gameRate; }
#ifdef PLUS
const RSStreamOutputConfig& GetStreamOutputConfig() { static RSStreamOutputConfig cfg{}; return cfg; }
#endif
static ASIOCallbacks callbacks;
static unsigned running, alive;
static double rate; static int N,mode;
struct Driver : IAsioDriver {
    float left[2][256]{};
    float right[2][256]{};
    float in[2][256]{};
    Driver() { ++alive; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID,void**) override { return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { auto n=--refs; if (!n) {--alive; delete this;} return n; }
    ULONG refs = 1;
    ASIOBool init(void*) override { return ASIOTrue; }
    void getDriverName(char* s) override { strcpy_s(s,32,"Synthetic"); }
    long getDriverVersion() override { return 1; }
    void getErrorMessage(char* s) override { *s=0; }
    ASIOError start() override { CHECK(!running++); return ASE_OK; }
    ASIOError stop() override { running=0; return ASE_OK; }
    ASIOError getChannels(long* a,long* b) override {*a=1;*b=2;return ASE_OK;}
    ASIOError getLatencies(long* a,long* b) override {*a=*b=64;return ASE_OK;}
    ASIOError getBufferSize(long* a,long* b,long* c,long* d) override {*a=*b=*c=N;*d=0;return ASE_OK;}
    ASIOError canSampleRate(double r) override {return r==rate ? ASE_OK : ASE_NoClock;}
    ASIOError getSampleRate(double* r) override {*r=rate; return ASE_OK;}
    ASIOError setSampleRate(double r) override {return canSampleRate(r);}
    ASIOError getClockSources(ASIOClockSource*,long*) override {return ASE_NotPresent;}
    ASIOError setClockSource(long) override {return ASE_NotPresent;}
    ASIOError getSamplePosition(ASIOSamples*,ASIOTimeStamp*) override {return ASE_NotPresent;}
    ASIOError getChannelInfo(ASIOChannelInfo* i) override {
        i->type=mode ? ASIOSTInt32LSB : ASIOSTFloat32LSB;
        return ASE_OK;
    }
    ASIOError createBuffers(ASIOBufferInfo* b,long n,long size,ASIOCallbacks* c) override {
        CHECK(n==3 && size==N);
        for (int i=0;i<2;++i) {
            b[0].buffers[i]=left[i]; b[1].buffers[i]=right[i]; b[2].buffers[i]=in[i];

        }
        callbacks=*c;
        return ASE_OK;
    }
    ASIOError disposeBuffers() override {CHECK(!running);return ASE_OK;}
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
    CHECK(GetModuleFileNameA(nullptr,path,MAX_PATH));
    auto* h=new AsioSharedHost(CLSID{},path);
    CHECK(h->IsValid());
    auto* drv=static_cast<Driver*>(h->GetDriver());
    HANDLE events[]{CreateEventW(nullptr,FALSE,FALSE,nullptr), CreateEventW(nullptr,FALSE,FALSE,nullptr)};
    auto open=[&](bool output) {
        RSAsioDevice::Config cfg{};
        cfg.isOutput=output;cfg.numAsioChannels=output?2:1;
        auto* device=new RSAsioDevice(*h,L"test",cfg);
        auto* client=new RSAsioAudioClient(*device);
        if(!output)device->SetMasterVolumeLevelScalar(0.5f); device->Release();
        WAVEFORMATEXTENSIBLE ext{};
        auto &fmt=ext.Format; fmt.wFormatTag=WAVE_FORMAT_EXTENSIBLE;fmt.nChannels=output?2:1;fmt.nSamplesPerSec=gameRate;
        fmt.wBitsPerSample=mode==1?16:32;fmt.nBlockAlign=fmt.nChannels*fmt.wBitsPerSample/8;fmt.nAvgBytesPerSec=fmt.nBlockAlign*gameRate;fmt.cbSize=22;
        ext.Samples.wValidBitsPerSample=fmt.wBitsPerSample;ext.dwChannelMask=output?3:4;
        ext.SubFormat=mode==1?KSDATAFORMAT_SUBTYPE_PCM:KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
        if(FAILED(client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE,AUDCLNT_STREAMFLAGS_EVENTCALLBACK,13333,13333,&fmt,nullptr))){printf("unsupported %d %d %.0f\n",mode,N,rate);return (RSAsioAudioClient*)nullptr;}
        CHECK(client->SetEventHandle(events[output])==S_OK);
        return client;
    };
    auto* out=open(true);
    if(!out){h->Release();return;}auto* in=open(false);
    IAudioRenderClient* w=nullptr;
    IAudioCaptureClient* r=nullptr;
    CHECK(out->GetService(IID_PPV_ARGS(&w))==S_OK);
    CHECK(in->GetService(IID_PPV_ARGS(&r))==S_OK);
    UINT32 n=0;
    CHECK(out->GetBufferSize(&n)==S_OK && n==unsigned(std::ceil(N*gameRate/rate)));
    BYTE* p=nullptr;
    CHECK(out->Start()==S_OK && in->Start()==S_OK);
    LARGE_INTEGER f; QueryPerformanceFrequency(&f);
    auto tick=[](){LARGE_INTEGER c;QueryPerformanceCounter(&c);return c.QuadPart;};
    int k=30000; std::vector<long long> a(k),b(k);
    double sum=0,mag=0,mag2=0; int peak=-1,peak2=-1;unsigned offset=0;
    for(int i=0;i<k+1000;++i){
        auto start=tick();
        auto hr=w->GetBuffer(n,&p);
        if(hr==S_OK){
            memset(p,0,n*(mode==1?4:8));
            if(i>=100){for(unsigned j=0;j<2*n;j++){if(mode==1)((short*)p)[j]=(short)(j*931);else ((float*)p)[j]=float((int(j%57)-28)/32.0);}}
            if(i==10){if(mode==1)((short*)p)[32]=16384;else ((float*)p)[32]=0.5f;}
            CHECK(w->ReleaseBuffer(n,0)==S_OK);
        }else CHECK(rate!=gameRate);
        auto id=i%2;
        if(i==100||i==101)for(int j=0;j<N;j++){if(mode)((int*)drv->in[id])[j]=j*5678911;else drv->in[id][j]=float(j%31)/32.f;}
        if(i==10){offset=0; if(mode)((int*)drv->in[id])[16]=1073741824;else drv->in[id][16]=0.5f;}
        auto t=tick();callbacks.bufferSwitch(id,0);auto u=tick();
        DWORD flags;UINT32 m;CHECK(r->GetBuffer(&p,&m,&flags,nullptr,nullptr)==S_OK && m && p);
        if(i>=10 && i<22){
            for(int j=0;j<N;j++){double val=mode?((int*)drv->left[id])[j]/2147483648.:drv->left[id][j];if(fabs(val)>mag){mag=fabs(val);peak=(i-10)*N+j;}}
            for(unsigned j=0;j<m;j++){double val=mode==1?((short*)p)[j]/32768.:((float*)p)[j];if(fabs(val)>mag2){mag2=fabs(val);peak2=offset+j;}}
            offset+=m;drv->in[id][16]=0;
        }
        CHECK(r->ReleaseBuffer(m)==S_OK);
        auto end=tick();if(i>=1000){a[i-1000]=u-t;b[i-1000]=end-start;}
    }
    auto stats=[&](auto& v){std::sort(v.begin(),v.end());double s=0;for(int j=0;j<k;j++)s+=v[j];printf(" %.4f %.4f",s*1e6/f.QuadPart/k,v[k*99/100]*1e6/f.QuadPart);};
    printf("%d %d %.0f %d %d",mode,N,rate,peak,peak2);stats(a);stats(b);puts("");fflush(stdout);
    out->Stop();in->Stop();w->Release();r->Release();out->Release();in->Release();h->Release();for(auto e:events) CloseHandle(e);
}
int main(){gameRate=48000;for(mode=0;mode<3;++mode){rate=48000;for(int size:{32,64,128,256}){N=size;Run();}if(!mode){N=64;rate=96000;Run();rate=44100;Run();}}}
