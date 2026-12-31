#pragma once

#include "ComBaseUnknown.h"
#include "AsioSharedHost.h"
#include "MyUnknown.h"
#include "AudioProcessing.h"

class AsioSharedHost;
class RSAsioDevice;
class RSAsioAudioRenderClient;
class RSAsioAudioCaptureClient;
class WasapiStreamOutput;
class RateBridge;

class RSAsioAudioClient : public ComBaseUnknown<IAudioClient3>, protected IAsioBufferSwitchListener
{
public:
	RSAsioAudioClient(RSAsioDevice& asioDevice);
	RSAsioAudioClient(const RSAsioAudioClient&) = delete;
	RSAsioAudioClient(RSAsioAudioClient&&) = delete;
	virtual ~RSAsioAudioClient();

	virtual HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override;

	// IAudioClient
	virtual HRESULT STDMETHODCALLTYPE Initialize(AUDCLNT_SHAREMODE ShareMode, DWORD StreamFlags, REFERENCE_TIME hnsBufferDuration, REFERENCE_TIME hnsPeriodicity, const WAVEFORMATEX *pFormat, LPCGUID AudioSessionGuid) override;
	virtual HRESULT STDMETHODCALLTYPE GetBufferSize(UINT32 *pNumBufferFrames) override;
	virtual HRESULT STDMETHODCALLTYPE GetStreamLatency(REFERENCE_TIME *phnsLatency) override;
	virtual HRESULT STDMETHODCALLTYPE GetCurrentPadding(UINT32 *pNumPaddingFrames) override;
	virtual HRESULT STDMETHODCALLTYPE IsFormatSupported(AUDCLNT_SHAREMODE ShareMode, const WAVEFORMATEX *pFormat, WAVEFORMATEX **ppClosestMatch) override;
	virtual HRESULT STDMETHODCALLTYPE GetMixFormat(WAVEFORMATEX **ppDeviceFormat) override;
	virtual HRESULT STDMETHODCALLTYPE GetDevicePeriod(REFERENCE_TIME *phnsDefaultDevicePeriod, REFERENCE_TIME *phnsMinimumDevicePeriod) override;
	virtual HRESULT STDMETHODCALLTYPE Start() override;
	virtual HRESULT STDMETHODCALLTYPE Stop() override;
	virtual HRESULT STDMETHODCALLTYPE Reset() override;
	virtual HRESULT STDMETHODCALLTYPE SetEventHandle(HANDLE eventHandle) override;
	virtual HRESULT STDMETHODCALLTYPE GetService(REFIID riid, void **ppv) override;

	// IAudioClient2
	virtual HRESULT STDMETHODCALLTYPE IsOffloadCapable(AUDIO_STREAM_CATEGORY Category, BOOL *pbOffloadCapable) override;
	virtual HRESULT STDMETHODCALLTYPE SetClientProperties(const AudioClientProperties *pProperties) override;
	virtual HRESULT STDMETHODCALLTYPE GetBufferSizeLimits(const WAVEFORMATEX *pFormat, BOOL bEventDriven, REFERENCE_TIME *phnsMinBufferDuration, REFERENCE_TIME *phnsMaxBufferDuration) override;

	// IAudioClient3
	virtual HRESULT STDMETHODCALLTYPE GetSharedModeEnginePeriod(const WAVEFORMATEX *pFormat, UINT32 *pDefaultPeriodInFrames, UINT32 *pFundamentalPeriodInFrames, UINT32 *pMinPeriodInFrames, UINT32 *pMaxPeriodInFrames) override;
	virtual HRESULT STDMETHODCALLTYPE GetCurrentSharedModeEnginePeriod(WAVEFORMATEX **ppFormat, UINT32 *pCurrentPeriodInFrames) override;
	virtual HRESULT STDMETHODCALLTYPE InitializeSharedAudioStream(DWORD StreamFlags, UINT32 PeriodInFrames, const WAVEFORMATEX *pFormat, LPCGUID AudioSessionGuid) override;

	RSAsioDevice& GetAsioDevice() { return m_AsioDevice; }

	std::vector<BYTE>& GetBackBuffer() { return m_buffers[m_back]; }
	DWORD GetBufferNumFrames() const { return m_bufferNumFrames; }
	DWORD GetBackBufferNumFrames() const { return m_backBufferFrames; }
	void SubmitBuffer(bool silent);

protected:
	bool OnAsioBufferSwitch(unsigned buffIdx,unsigned syncGeneration) override;
	void OnAsioInvalidated() override
	{
		if (m_IsStarted.load() && m_EventHandle) SetEvent(m_EventHandle);
	}
    bool IsCapture() const override { return m_CaptureClient!=nullptr; }

private:
	friend class RSAsioAudioCaptureClient;
    friend struct StreamOutputTests;
    bool PublishStream(const BYTE* data, float gain);
    void CommitStreamMix(bool prepared, float gain);
    std::vector<float> m_streamMix;
    float m_streamGain=-1;
    float m_submittedGain=-1;
    bool m_mixReady=false;
    unsigned m_gainFrames=0, m_streamGainFrames=0;
    uint64_t m_firstFrameQpc=0, m_captureTicks=0;
    long m_cachedLatency=-1;
    unsigned m_seenSync=0;
    double m_ticksPerFrame=0, m_captureDelay=0;
    std::unique_ptr<AudioTiming> m_submitTime;
    template<class> friend class RSAsioAudioClientServiceBase;
	void UpdateChannelMap();
	void LogRoutes(bool output, bool resample, bool monoInput) const;
	void ResetResamplerState();

	RSAsioDevice& m_AsioDevice;
	AsioSharedHost& m_AsioSharedHost;

	WAVEFORMATEXTENSIBLE m_WaveFormat;
	ASIOSampleType m_gameSampleType = ASIOSTFloat32LSB;
	WORD m_gameSampleBytes = 0;

	bool m_IsInitialized = false;
	std::atomic<bool> m_IsStarted{false};
	bool m_UsingEventHandle = false;
	HANDLE m_EventHandle = NULL;

	RSAsioAudioRenderClient* m_RenderClient = nullptr;
	RSAsioAudioCaptureClient* m_CaptureClient = nullptr;
	std::unique_ptr<WasapiStreamOutput> m_StreamOutput;

	// Capture rotates writer, latest complete packet and reader. Only one
	// packet is pending. Render needs just two slots and a ready flag.
	std::vector<BYTE> m_buffers[3];
	unsigned m_front=0, m_back=1;
	DWORD m_frontBufferFrames = 0;
	DWORD m_backBufferFrames = 0;
	std::atomic<bool> m_renderReady{false};
	bool m_silent = false;

	DWORD m_AsioSampleRate = 0;
	std::unique_ptr<RateBridge> m_bridge;
	float m_previousGain = -1;
	bool m_PendingRenderNotify = false;
	bool m_debug = false;
	enum class DirectPath { Generic, FloatAvx2, Pcm16Sse2 };
	DirectPath m_directPath = DirectPath::Generic;
	bool m_avxRender = false;
	WORD m_validBits = 0;
	AudioProcessing::Converter m_captureConvert = nullptr;
	struct Route { ASIOBufferInfo* buffer; ASIOSampleType type; WORD bytes; int mix; AudioProcessing::Converter raw, scaled; };
	std::vector<Route> m_routes;
	std::vector<AsioSharedHost::Output> m_unusedOutputs;
	bool m_duplicateMono = false;
	std::vector<float> m_mix, m_converted;

	uint64_t m_silenceFrames=0, m_replacedPackets=0;
	bool m_renderPrimed=false;

	std::mutex m_controlMutex;
	DWORD m_bufferNumFrames = 0;


	// this is used for ... hacks
	MyUnknown* m_MyUnknown = nullptr;
};
