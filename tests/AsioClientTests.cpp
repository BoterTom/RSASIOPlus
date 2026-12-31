// x86 test executable. Uses its own in-process fixture through the normal driver factory.
#include "../RS_ASIO/stdafx.h"
#include "../RS_ASIO/RSAsioAudioClient.h"
#include "../RS_ASIO/RSAsioDevice.h"
#include "../RS_ASIO/DebugDeviceEnum.h"
#include "../RS_ASIO/RSAggregatorDeviceEnum.h"
#include "../RS_ASIO/Utils.h"
#include "../RS_ASIO/Configurator.h"
#include "Check.h"
#include "../RS_ASIO/WasapiStreamOutput.h"
#include <cmath>
#include "../RS_ASIO/PolyphaseResampler.h"

std::wstring GetConfigFilePath() { return {}; }
static unsigned gameRate;
unsigned GetGameSampleRate() { return gameRate; }
const RSStreamOutputConfig& GetStreamOutputConfig() { static RSStreamOutputConfig cfg{}; return cfg; }
static ASIOCallbacks callbacks;
static unsigned running, alive;
static double rate;
static ASIOSampleType captureType = ASIOSTFloat32LSB;
struct Driver : IAsioDriver {
    float left[2][64]{};
    short right[2][64]{};
    short unused[2][64]{};
    float in[2][64]{};
    long latency=64;
    unsigned latencyCalls=0;
    bool notifyDuringQuery=false;
    bool failStop=false;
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
    ASIOError stop() override { CHECK(!--running); return failStop ? ASE_HWMalfunction : ASE_OK; }
    ASIOError getChannels(long* a,long* b) override {*a=1;*b=rate==gameRate ? 3 : 2;return ASE_OK;}
    ASIOError getLatencies(long* a,long* b) override {
        ++latencyCalls;
        *a=*b=latency;
        if (notifyDuringQuery) {
            notifyDuringQuery=false;
            CHECK(callbacks.asioMessage(kAsioLatenciesChanged,0,nullptr,nullptr));
        }
        return ASE_OK;
    }
    ASIOError getBufferSize(long* a,long* b,long* c,long* d) override {*a=16;*b=256;*c=64;*d=16;return ASE_OK;}
    ASIOError canSampleRate(double r) override {return r==rate ? ASE_OK : ASE_NoClock;}
    ASIOError getSampleRate(double* r) override {*r=rate; return ASE_OK;}
    ASIOError setSampleRate(double r) override {return canSampleRate(r);}
    ASIOError getClockSources(ASIOClockSource*,long*) override {return ASE_NotPresent;}
    ASIOError setClockSource(long) override {return ASE_NotPresent;}
    ASIOError getSamplePosition(ASIOSamples*,ASIOTimeStamp*) override {return ASE_NotPresent;}
    ASIOError getChannelInfo(ASIOChannelInfo* i) override {
        i->type=i->isInput ? captureType : i->channel ? ASIOSTInt16LSB : ASIOSTFloat32LSB;
        return ASE_OK;
    }
    ASIOError createBuffers(ASIOBufferInfo* b,long n,long size,ASIOCallbacks* c) override {
        CHECK(n==(rate==gameRate ? 4 : 3) && size==64);
        for (int i=0;i<2;++i) {
            b[0].buffers[i]=left[i]; b[1].buffers[i]=right[i]; b[n-1].buffers[i]=in[i];
            if (n==4) b[2].buffers[i]=unused[i];
            std::fill_n(in[i],64,0.25f);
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

// Inject a queue with no worker. The sample must be observable before the
// driver's next callback, and the callback must not produce a duplicate.
struct StreamOutputTests {
    static void Attach(RSAsioAudioClient& out) {
        out.m_StreamOutput=std::make_unique<WasapiStreamOutput>();
        auto& s=*out.m_StreamOutput;
        CHECK(s.Initialize("default",gameRate,0,100,out.m_bufferNumFrames,0,true,false,false,false));
        out.m_streamMix.resize(2*out.m_bufferNumFrames);
        s.m_ready=CreateEventW(nullptr,FALSE,FALSE,nullptr);
        CHECK(s.m_ready);
        s.m_accept=true;
    }
    static void Verify(RSAsioAudioClient& out,unsigned expected) {
        auto& q=out.m_StreamOutput->m_ring;
        CHECK(q.GetAvailableFrames()==expected);
        q.BeginRead();
        float l,r;
        for (unsigned j=0;j<expected;++j) CHECK(q.ReadNext(l,r) && l==0.5f && r==-0.25f);
        q.EndRead();
    }
    static void Detach(RSAsioAudioClient& out) { out.m_StreamOutput.reset(); }
    static void CheckCaptureDelay(RSAsioAudioClient& in,double frames) {
        CHECK(std::abs(double(in.m_captureTicks)-frames*in.m_ticksPerFrame)<=1.);
    }
    static void CaptureDuringControl(RSAsioAudioClient& in) {
        // No driver-side wait even when a game-side call holds the control lock.
        std::lock_guard<std::mutex> hold(in.m_controlMutex);
        std::thread callback([] { callbacks.bufferSwitch(0,0); });
        callback.join();
    }
};
static void Run()
{
    char path[MAX_PATH]{};
    CHECK(GetModuleFileNameA(nullptr,path,MAX_PATH));
    auto* h=new AsioSharedHost(CLSID{},path);
    CHECK(h->IsValid());
    auto* drv=static_cast<Driver*>(h->GetDriver());
    DWORD suggested=154;
    CHECK(h->GetRecommendedBufferSize(suggested) && suggested==144);
    HANDLE events[]{CreateEventW(nullptr,FALSE,FALSE,nullptr), CreateEventW(nullptr,FALSE,FALSE,nullptr)};
    auto open=[&](bool output) {
        RSAsioDevice::Config cfg{};
        cfg.isOutput=output;cfg.numAsioChannels=output?2:1;
        if (rate==48000 && gameRate==48000) cfg.bufferSizeMode=RSAsioDevice::BufferSizeMode_Host;
        if (!output) cfg.inputVolumeWrites=&StreamVolumeHint::writes[0];
        auto* device=new RSAsioDevice(*h,L"test",cfg);
        auto* client=new RSAsioAudioClient(*device);
        device->Release();
        WAVEFORMATEX* mix = nullptr;
        CHECK(client->GetMixFormat(&mix)==S_OK && mix->nSamplesPerSec==gameRate);
        CoTaskMemFree(mix);
        WAVEFORMATEXTENSIBLE fmt{};
        fmt.Format={WAVE_FORMAT_IEEE_FLOAT,2,gameRate,gameRate*8,8,32,0};
        if (!output) {
            fmt.Format.wFormatTag=WAVE_FORMAT_EXTENSIBLE;
            fmt.Format.cbSize=sizeof(fmt)-sizeof(fmt.Format);
            fmt.Samples.wValidBitsPerSample=32;
            fmt.SubFormat=KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
        }
        const REFERENCE_TIME duration=output ? 13333 : 16667;
        CHECK(client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE,AUDCLNT_STREAMFLAGS_EVENTCALLBACK,duration,duration,&fmt.Format,nullptr)==S_OK);
        CHECK(client->SetEventHandle(events[output])==S_OK);
        return client;
    };
    auto* out=open(true);
    auto* in=open(false);
    StreamVolumeHint hint;
    hint.Begin();
    IAudioEndpointVolume* volume=nullptr;
    CHECK(in->GetAsioDevice().Activate(__uuidof(IAudioEndpointVolume),CLSCTX_ALL,nullptr,
        reinterpret_cast<void**>(&volume))==S_OK);
    CHECK(volume->SetMasterVolumeLevelScalar(-1.f,nullptr)==E_INVALIDARG);
    CHECK(volume->SetMasterVolumeLevelScalar(1.f,nullptr)==S_OK && !hint.Ready());
    CHECK(volume->SetMasterVolumeLevelScalar(1.f,nullptr)==S_OK && hint.Ready());
    volume->Release();
    IAudioRenderClient* w=nullptr;
    IAudioCaptureClient* r=nullptr;
    CHECK(out->GetService(IID_PPV_ARGS(&w))==S_OK);
    CHECK(in->GetService(IID_PPV_ARGS(&r))==S_OK);
    UINT32 n=0;
    CHECK(out->GetBufferSize(&n)==S_OK && n==unsigned(std::ceil(64*gameRate/rate)));
    BYTE* p=nullptr;
    CHECK(w->GetBuffer(n,&p)==S_OK);
    CHECK(out->Reset()==AUDCLNT_E_BUFFER_OPERATION_PENDING);
    CHECK(w->ReleaseBuffer(n,AUDCLNT_BUFFERFLAGS_SILENT)==S_OK);
    CHECK(out->Reset()==S_OK);
    CHECK(out->Start()==S_OK && in->Start()==S_OK);
    callbacks.bufferSwitch(-1,0);
    StreamOutputTests::Attach(*out);
    PolyphaseResampler capture, render;
    const auto divisor=std::gcd(unsigned(rate),gameRate);
    capture.Initialize(rate/gameRate,true,gameRate/divisor,gameRate);
    render.Initialize(gameRate/rate,true,unsigned(rate)/divisor,unsigned(rate));
    REFERENCE_TIME inDelay=0,outDelay=0;
    CHECK(in->GetStreamLatency(&inDelay)==S_OK && out->GetStreamLatency(&outDelay)==S_OK);
    const auto driverDelay=AudioFramesToDuration(64,unsigned(rate));
    CHECK(inDelay==driverDelay+(rate==gameRate ? 0 : AudioFramesToDuration(capture.Delay(),unsigned(rate))));
    CHECK(outDelay==driverDelay+(rate==gameRate ? 0 : AudioFramesToDuration(render.Delay(),gameRate)));
    UINT64 position=0;
    for (int i=0;i<2000;++i) {
        if (WaitForSingleObject(events[1],0)==WAIT_OBJECT_0) {
            CHECK(w->GetBuffer(n,&p)==S_OK);
            for (unsigned j=0;j<n;++j) {
                ((float*)p)[2*j]=0.5f;
                ((float*)p)[2*j+1]=-0.25f;
            }
            CHECK(w->ReleaseBuffer(n,0)==S_OK);
            if (i<75) StreamOutputTests::Verify(*out,n);
        }
        const auto calls=drv->latencyCalls;
        if (i==25 || i==29 || i==32 || i==36) {
            drv->latency=i==25 ? 0 : i==32 ? -1 : 64;
            drv->notifyDuringQuery=i==36;
            CHECK(callbacks.asioMessage(kAsioLatenciesChanged,0,nullptr,nullptr));
        }
        callbacks.bufferSwitch(i%2,0);
        CHECK(calls==drv->latencyCalls);
        const bool stale=i==25 || i==29 || i==32 || i==33 || i==36 || i==37;
        CHECK((h->InputLatency()<0)==stale);
        if (i==25) {
            UINT32 count=0;
            CHECK(in->GetBufferSize(&count)==S_OK && count==n);
            CHECK(drv->latencyCalls==calls+1 && h->InputLatency()==drv->latency);
        }
        if (!stale) {
            const double offset=position*rate/gameRate-i*64.;
            const double delay=drv->latency+(rate==gameRate ? 0. : capture.Delay())-offset;
            StreamOutputTests::CheckCaptureDelay(*in,delay);
        }
        if (i<75) StreamOutputTests::Verify(*out,0);
        if (i==74) StreamOutputTests::Detach(*out);
        // Each filter needs its entire source window before the DC check.
        if (i*64*gameRate/rate >= render.Taps()) {
            for (int j=0;j<64;++j) {
                if (std::abs(drv->left[i%2][j]-0.5f)>=1e-5f) { fprintf(stderr,"failure at rate %.0f block %d sample %d values %g %d\n",rate,i,j,drv->left[i%2][j],drv->right[i%2][j]); abort(); }
                CHECK(drv->right[i%2][j]==-8192);
            }
        }
        CHECK(WaitForSingleObject(events[0],0)==WAIT_OBJECT_0);
        DWORD flags; UINT32 frames,pending; UINT64 pos,t;
        CHECK(r->GetNextPacketSize(&pending)==S_OK && pending);
        CHECK(r->GetBuffer(&p,&frames,&flags,&pos,&t)==S_OK && pos==position);
        CHECK(stale ? (!t && flags==AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) : (t && !flags));
        if (stale) {
            CHECK(drv->latencyCalls==calls+(i==33 ? 0u : 1u));
            CHECK((h->InputLatency()<0)==(i==32 || i==33 || i==36));
            if (i==33) {
                drv->latency=64;
                UINT32 count=0;
                CHECK(in->GetBufferSize(&count)==S_OK && count==n && h->InputLatency()==64);
            }
        }
        CHECK(frames==pending && r->GetNextPacketSize(&pending)==S_OK && !pending);
        if (i*64>=capture.Taps()) for (unsigned j=0;j<frames*2;++j) CHECK(std::abs(((float*)p)[j]-0.25f)<1e-5f);
        if (i==12) {
            const auto old=p;
            const auto oldTime=t;
            const auto oldFrames=frames;
            CHECK(r->ReleaseBuffer(frames+1)==AUDCLNT_E_INVALID_SIZE);
            CHECK(r->ReleaseBuffer(0)==S_OK);
            UINT32 next=0;
            CHECK(r->GetNextPacketSize(&next)==S_OK && next==oldFrames);
            CHECK(r->GetBuffer(&p,&frames,&flags,&pos,&t)==S_OK);
            CHECK(p==old && t==oldTime && pos==position && frames==oldFrames);
        }
        position+=frames;
        CHECK(r->ReleaseBuffer(frames)==S_OK);
        if (i==80 || i==627) {
            CHECK(in->Stop()==S_OK && out->Stop()==S_OK && !running);
            CHECK(out->Start()==S_OK && in->Start()==S_OK);
        }
    }
    CHECK(callbacks.asioMessage(kAsioSelectorSupported,kAsioResyncRequest,nullptr,nullptr));
    CHECK(callbacks.asioMessage(kAsioResyncRequest,0,nullptr,nullptr));
    callbacks.bufferSwitch(0,0);
    DWORD flags=0; UINT32 size=0;
    CHECK(r->GetBuffer(&p,&size,&flags,nullptr,nullptr)==S_OK);
    CHECK(flags&AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY);
    CHECK(r->ReleaseBuffer(size)==S_OK);
    // Resync marks just the first packet. After filter warmup the original
    // guitar signal must be present in both requested channels.
    for (unsigned i=1; i<=1+capture.Taps()/64; ++i) {
        callbacks.bufferSwitch(i%2,0);
        CHECK(r->GetBuffer(&p,&size,&flags,nullptr,nullptr)==S_OK && !flags && size);
        if (i*64>=capture.Taps()) for (unsigned j=0;j<2*size;++j)
            CHECK(std::abs(((float*)p)[j]-.25f)<1e-5f);
        CHECK(r->ReleaseBuffer(size)==S_OK);
    }
    CHECK(out->Stop()==S_OK && running==1);
    CHECK(out->Stop()==S_FALSE && running==1);
    CHECK(in->Stop()==S_OK && !running);
    CHECK(in->Reset()==S_OK && out->Reset()==S_OK);
    if (rate==gameRate) {
        CHECK(out->Start()==S_OK);
        StreamOutputTests::Attach(*out);
        CHECK(out->GetAsioDevice().SetMasterVolumeLevelScalar(.5f));
        CHECK(w->GetBuffer(n,&p)==S_OK);
        for (unsigned j=0;j<n;++j) {
            ((float*)p)[2*j]=1.f;
            ((float*)p)[2*j+1]=-.5f;
        }
        CHECK(w->ReleaseBuffer(n,0)==S_OK);
        StreamOutputTests::Verify(*out,n);
        CHECK(out->GetAsioDevice().SetMasterVolumeLevelScalar(1.f));
        std::fill_n(drv->unused[0],64,123);
        callbacks.bufferSwitch(0,0);
        CHECK(drv->left[0][0]==.5f && drv->right[0][0]==-8192);
        for (auto value : drv->unused[0]) CHECK(value==0);
        StreamOutputTests::Detach(*out);
        CHECK(out->Stop()==S_OK);
    }
    CHECK(in->Start()==S_OK);
    std::fill_n(drv->left[1],64,1.f);
    std::fill_n(drv->right[1],64,123);
    callbacks.bufferSwitch(1,0);
    for (unsigned j=0;j<64;++j) CHECK(!drv->left[1][j] && !drv->right[1][j]);
    UINT64 resetPos=1;
    CHECK(r->GetBuffer(&p,&size,&flags,&resetPos,nullptr)==S_OK && resetPos==0);
    CHECK(r->ReleaseBuffer(size)==S_OK);
    StreamOutputTests::CaptureDuringControl(*in);
    UINT32 pending=0;
    CHECK(r->GetNextPacketSize(&pending)==S_OK && pending);
    callbacks.bufferSwitch(1,0);
    CHECK(r->GetBuffer(&p,&size,&flags,&resetPos,nullptr)==S_OK);
    CHECK((flags&AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) && resetPos==UINT64(std::ceil(128*gameRate/rate)));
    // The driver must never reclaim a packet on loan, including a replay.
    const auto saved=p;
    const auto bytes=size*2*sizeof(float);
    std::vector<BYTE> copy(p,p+bytes);
    for (auto& block:drv->in) std::fill_n(block,64,-0.5f);
    for(unsigned j=0;j<4;++j) callbacks.bufferSwitch(j%2,0);
    CHECK(!std::memcmp(copy.data(),saved,bytes));
    CHECK(r->ReleaseBuffer(0)==S_OK);
    callbacks.bufferSwitch(0,0);
    CHECK(WaitForSingleObject(events[0],0)==WAIT_OBJECT_0);
    CHECK(r->GetBuffer(&p,&size,&flags,&resetPos,nullptr)==S_OK && p==saved);
    CHECK(!std::memcmp(copy.data(),p,bytes));
    CHECK(r->ReleaseBuffer(size)==S_OK);
    CHECK(WaitForSingleObject(events[0],0)==WAIT_OBJECT_0);
    CHECK(r->GetBuffer(&p,&size,&flags,&resetPos,nullptr)==S_OK);
    CHECK((flags&AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) && resetPos==UINT64(std::ceil(448*gameRate/rate)));
    CHECK(r->ReleaseBuffer(size)==S_OK);
    CHECK(WaitForSingleObject(events[0],0)==WAIT_TIMEOUT);
    if (rate==gameRate) CHECK(callbacks.asioMessage(kAsioResetRequest,0,nullptr,nullptr));
    else callbacks.sampleRateDidChange(rate+1);
    CHECK(WaitForSingleObject(events[0],0)==WAIT_OBJECT_0);
    DWORD state=0;
    CHECK(in->GetAsioDevice().GetState(&state)==S_OK && state==DEVICE_STATE_NOTPRESENT);
    CHECK(r->GetNextPacketSize(&size)==AUDCLNT_E_DEVICE_INVALIDATED);
    CHECK(r->GetBuffer(&p,&size,&flags,nullptr,nullptr)==AUDCLNT_E_DEVICE_INVALIDATED);
    drv->failStop=rate==gameRate;
    CHECK(in->Stop()==(drv->failStop ? AUDCLNT_E_DEVICE_INVALIDATED : S_OK));
    CHECK(in->Reset()==AUDCLNT_E_DEVICE_INVALIDATED && in->Start()==AUDCLNT_E_DEVICE_INVALIDATED);
    CHECK(out->Release()>0 && in->Release()>0);
    w->Release(); r->Release();
    h->Release();
    CHECK(!alive);
    for (auto e:events) CloseHandle(e);
    printf("Game %u / ASIO duplex %.0f Hz passed\n",gameRate,rate);
}
struct RetryEnumerator : RSBaseDeviceEnum {
    explicit RetryEnumerator(IMMDevice* device) : device(RetainInterface(device)) {}
    ScopedInterface<IMMDevice> device;
    int attempts=0;
    HRESULT UpdateAvailableDevices(Devices& next) override {
        next.capture.devices.AddDevice(RetainInterface(device.get()));
        if (++attempts==1) return E_FAIL;
        next.capture.defaults[eConsole]=RetainInterface(device.get());
        return S_OK;
    }
};
static ScopedInterface<IAudioClient> OpenWrapped(IMMDevice* device) {
    ScopedInterface<RetryEnumerator> source(new RetryEnumerator(device));
    ScopedInterface<RSAggregatorDeviceEnum> aggregate(new RSAggregatorDeviceEnum);
    aggregate->AddDeviceEnumerator(source.get(),false,true);
    ScopedInterface<DebugDeviceEnum> wrapper(new DebugDeviceEnum(aggregate.get()));
    IMMDeviceCollection* list=nullptr;
    CHECK(wrapper->EnumAudioEndpoints(eAll,DEVICE_STATE_ACTIVE,nullptr)==E_POINTER && source->attempts==0);
    CHECK(wrapper->EnumAudioEndpoints(eAll,DEVICE_STATE_ACTIVE,&list)==E_FAIL && !list);
    CHECK(wrapper->EnumAudioEndpoints(eAll,DEVICE_STATE_ACTIVE,&list)==S_OK && source->attempts==2);
    UINT count=0;
    CHECK(list->GetCount(&count)==S_OK && count==1);
    list->Release();
    IMMDevice* input=nullptr;
    CHECK(wrapper->GetDefaultAudioEndpoint(eCapture,eConsole,&input)==S_OK);
    IAudioClient* audio=nullptr;
    CHECK(input->Activate(__uuidof(IAudioClient),CLSCTX_ALL,nullptr,(void**)&audio)==S_OK);
    input->Release();
    return ScopedInterface<IAudioClient>(audio);
}

static void CheckAlignedCapture() {
    rate=gameRate=48000;
    captureType=ASIOSTInt32LSB24;
    char path[MAX_PATH]{};
    CHECK(GetModuleFileNameA(nullptr,path,MAX_PATH));
    ScopedInterface<AsioSharedHost> host(new AsioSharedHost(CLSID{},path));
    CHECK(host->IsValid());
    RSAsioDevice::Config config{};
    config.enableSoftwareEndpointVolmeControl=false;
    ScopedInterface<RSAsioDevice> device(new RSAsioDevice(*host,L"aligned",config));
    IAudioEndpointVolume* volume=nullptr;
    CHECK(device->Activate(__uuidof(IAudioEndpointVolume),CLSCTX_ALL,nullptr,(void**)&volume)==S_OK);
    float level=0;
    CHECK(volume->GetMasterVolumeLevelScalar(&level)==E_NOTIMPL);
    CHECK(volume->SetMasterVolumeLevelScalar(1.f,nullptr)==E_NOTIMPL);
    CHECK(volume->SetMasterVolumeLevel(0.f,nullptr)==E_NOTIMPL);
    volume->Release();
    auto client=OpenWrapped(device.get());
    WAVEFORMATEXTENSIBLE ext{};
    ext.Format={WAVE_FORMAT_EXTENSIBLE,1,48000,144000,3,24,22};
    ext.SubFormat=KSDATAFORMAT_SUBTYPE_PCM;
    ext.Samples.wValidBitsPerSample=18;
    CHECK(client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE,AUDCLNT_STREAMFLAGS_EVENTCALLBACK,13333,13333,&ext.Format,nullptr)==S_OK);
    HANDLE event=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    CHECK(event && client->SetEventHandle(event)==S_OK);
    IAudioCaptureClient* capture=nullptr;
    CHECK(client->GetService(IID_PPV_ARGS(&capture))==S_OK);
    IAudioCaptureClient* again=nullptr;
    CHECK(client->GetService(IID_PPV_ARGS(&again))==S_OK && capture==again);
    again->Release();
    CHECK(client->Start()==S_OK);
    const int32_t raw[]={31,32,-31,-32,0x7fffff,-0x800000};
    const int32_t expected[]={0,64,0,-64,0x7fffc0,-0x800000};
    memcpy(static_cast<Driver*>(host->GetDriver())->in[0],raw,sizeof(raw));
    callbacks.bufferSwitch(0,0);
    UINT32 frames=0;
    DWORD flags=0;
    BYTE* p=nullptr;
    CHECK(capture->GetBuffer(&p,&frames,&flags,nullptr,nullptr)==S_OK && frames==64);
    for (unsigned i=0;i<std::size(expected);++i) CHECK(!memcmp(p+3*i,&expected[i],3));
    CHECK(capture->ReleaseBuffer(frames)==S_OK && client->Stop()==S_OK);
    client.reset();
    CHECK(capture->GetNextPacketSize(&frames)==S_OK && !frames);
    capture->Release();
    CloseHandle(event);
    captureType=ASIOSTFloat32LSB;
    puts("Aligned ASIO capture, packed valid PCM and disabled volume passed");
}

int main() {
    DWORD before=0,after=0;
    CHECK(GetProcessHandleCount(GetCurrentProcess(),&before));
    for(unsigned game : {48000u,44100u})
        for(double r : {48000.,44100.,96000.,192000.}) { gameRate=game; rate=r; Run(); }
    CheckAlignedCapture();
    CHECK(GetProcessHandleCount(GetCurrentProcess(),&after));
    printf("ASIO lifetime handles %lu -> %lu, live drivers %u\n",before,after,alive);
    CHECK(!alive && after<=before+2);
}
