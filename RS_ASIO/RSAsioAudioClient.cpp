#include "stdafx.h"

#include <cmath>

#include "AsioSharedHost.h"
#include "RSAsioDevice.h"
#include "RSAsioAudioClient.h"
#include "RSAsioAudioRenderClient.h"
#include "RSAsioAudioCaptureClient.h"
#include "AudioProcessing.h"
#include "Configurator.h"
#include "WasapiStreamOutput.h"
#include "RateBridge.h"
#include "FirDispatch.h"

RSAsioAudioClient::RSAsioAudioClient(RSAsioDevice& asioDevice)
	: m_AsioDevice(asioDevice)
	, m_AsioSharedHost(m_AsioDevice.GetAsioHost())
{
	m_MyUnknown = new MyUnknown();
	m_AsioDevice.AddRef();
	m_AsioSharedHost.AddRef();


	m_MyUnknown->RefCountHackEnabled = asioDevice.GetConfig().enableRefCountHack.value_or(m_AsioSharedHost.GetIsAsio4All());

	memset(&m_WaveFormat, 0, sizeof(m_WaveFormat));
}

RSAsioAudioClient::~RSAsioAudioClient()
{
	RS_INFO << m_AsioDevice.GetIdRef() << " " << __FUNCTION__ << std::endl;

	m_MyUnknown->Release();

	Stop();
	m_AsioSharedHost.RemoveBufferSwitchListener(this);

	if (m_RenderClient)
	{
		m_RenderClient->Release();
		m_RenderClient = nullptr;
	}

	if (m_CaptureClient)
	{
		m_CaptureClient->Release();
		m_CaptureClient = nullptr;
	}

	m_AsioSharedHost.Release();
	m_AsioDevice.Release();
}

HRESULT RSAsioAudioClient::QueryInterface(REFIID riid, void **ppvObject)
{
	if (!ppvObject)
		return E_POINTER;

	if (riid == __uuidof(IAudioClient) || riid == __uuidof(IAudioClient2) || riid == __uuidof(IAudioClient3))
	{
		*ppvObject = this;
		AddRef();
		return S_OK;
	}
	else if (riid == __uuidof(MyUnknown))
	{
		*ppvObject = m_MyUnknown;
		m_MyUnknown->AddRef();
		return S_OK;
	}

	return ComBaseUnknown<IAudioClient3>::QueryInterface(riid, ppvObject);
}

HRESULT RSAsioAudioClient::Initialize(AUDCLNT_SHAREMODE ShareMode, DWORD StreamFlags, REFERENCE_TIME hnsBufferDuration, REFERENCE_TIME hnsPeriodicity, const WAVEFORMATEX *pFormat, LPCGUID AudioSessionGuid)
{
	std::lock_guard<std::mutex> g(m_controlMutex);

	const bool useEventCallback = StreamFlags & AUDCLNT_STREAMFLAGS_EVENTCALLBACK;

	static std::atomic<bool> first{true};
	if (first.exchange(false))
	{
		if (!useEventCallback)
		{
			MessageBox(GetGameWindow(), TEXT("Tried to initialize audio without using an event callback.\nDid you set Win32UltraLowLatencyMode=1 in Rocksmith.ini?"), TEXT("RS-ASIO Error"), MB_OK | MB_ICONERROR);
		}
	}

	if (!pFormat)
		return E_POINTER;

	if (m_IsInitialized)
		return AUDCLNT_E_ALREADY_INITIALIZED;

	if (useEventCallback && hnsBufferDuration != hnsPeriodicity)
		return AUDCLNT_E_BUFDURATION_PERIOD_NOT_EQUAL;

	if (!m_AsioSharedHost.IsValid())
		return AUDCLNT_E_DEVICE_INVALIDATED;

	if (FAILED(IsFormatSupported(ShareMode, pFormat, nullptr)))
		return AUDCLNT_E_UNSUPPORTED_FORMAT;

	const bool isFloat = pFormat->wFormatTag == WAVE_FORMAT_IEEE_FLOAT || (pFormat->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
		reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(pFormat)->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
	if (!AsioSampleTypeFromFormat(&m_gameSampleType, pFormat->wBitsPerSample, isFloat))
		return AUDCLNT_E_UNSUPPORTED_FORMAT;
	m_gameSampleBytes = GetAsioSampleTypeNumBytes(m_gameSampleType);
	if (!m_gameSampleBytes || !pFormat->nChannels || pFormat->nBlockAlign != m_gameSampleBytes * pFormat->nChannels)
		return AUDCLNT_E_UNSUPPORTED_FORMAT;

	if (pFormat->nSamplesPerSec < 8000 || pFormat->nSamplesPerSec > 384000 || pFormat->nChannels > 2)
		return AUDCLNT_E_UNSUPPORTED_FORMAT;
	m_validBits = 0;
	if (!isFloat && pFormat->wFormatTag == WAVE_FORMAT_EXTENSIBLE)
		m_validBits = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(pFormat)->Samples.wValidBitsPerSample;
    auto lifecycle=m_AsioSharedHost.LockSetup();
    struct SetupGuard {
        AsioSharedHost& host;
        bool rollback;
        ~SetupGuard() { if (rollback) host.Reset(); }
    } setup{m_AsioSharedHost,!m_AsioSharedHost.IsSetup()};
    if (m_AsioSharedHost.SetSamplerate(pFormat->nSamplesPerSec) != ASE_OK)
		return E_FAIL;

	const DWORD asioSampleRate = m_AsioSharedHost.GetAsioSampleRate() ? m_AsioSharedHost.GetAsioSampleRate() : pFormat->nSamplesPerSec;

	RS_INFO << std::dec << m_AsioDevice.GetIdRef() << " " << __FUNCTION__ << " - host requested buffer duration: " << RefTimeToMilisecs(hnsBufferDuration) << "ms (" << std::dec << DurationToAudioFrames(hnsBufferDuration, pFormat->nSamplesPerSec) << " frames)" << std::endl;
	RS_INFO << m_AsioDevice.GetIdRef() << " " << (*pFormat);

	// calculate buffer duration (in ASIO frames)
	DWORD bufferDurationFrames = (DWORD)DurationToAudioFrames(hnsBufferDuration, asioSampleRate);
	switch (m_AsioDevice.GetConfig().bufferSizeMode)
	{
		case RSAsioDevice::BufferSizeMode_Host:
			break;
		case RSAsioDevice::BufferSizeMode_Driver:
			if (!m_AsioSharedHost.GetPreferredBufferSize(bufferDurationFrames))
			{
				RS_ERROR << m_AsioDevice.GetIdRef() << " " << __FUNCTION__ << " - Couldn't get driver preferred buffer size" << std::endl;
				return E_FAIL;
			}
			break;
		case RSAsioDevice::BufferSizeMode_Custom:
			bufferDurationFrames = m_AsioDevice.GetConfig().customBufferSize;
			break;
		default:
			RS_ERROR << m_AsioDevice.GetIdRef() << " " << __FUNCTION__ << " - unhandled buffer size mode" << std::endl;
			return E_INVALIDARG;
	}

	// clamp the buffer size to device limits if we're not using the preferred size from the driver
	if (m_AsioDevice.GetConfig().bufferSizeMode != RSAsioDevice::BufferSizeMode_Driver)
	{
		if (!m_AsioSharedHost.ClampBufferSizeToLimits(bufferDurationFrames))
		{
			RS_ERROR << m_AsioDevice.GetIdRef() << " " << __FUNCTION__ << " - Couldn't clamp buffer size to limits" << std::endl;
			return E_FAIL;
		}
	}

	if (!bufferDurationFrames || bufferDurationFrames > 65536 || asioSampleRate < 8000 || asioSampleRate > 384000)
		return AUDCLNT_E_UNSUPPORTED_FORMAT;
	const REFERENCE_TIME actualBufferDuration = AudioFramesToDuration(bufferDurationFrames, asioSampleRate);
	RS_INFO << std::dec << m_AsioDevice.GetIdRef() << " " << __FUNCTION__ << " - actual buffer duration: " << (1000.0 * bufferDurationFrames / asioSampleRate) << "ms (" << std::dec << bufferDurationFrames << " ASIO frames)" << std::endl;
	if (!m_AsioDevice.GetConfig().isOutput && actualBufferDuration > MilisecsToRefTime(4))
	{
		DWORD recommendedFrames = 64;
		while (recommendedFrames * 2 <= (DWORD)std::lround((double)asioSampleRate * 0.0032))
		{
			recommendedFrames *= 2;
		}
		RS_INFO << std::dec << m_AsioDevice.GetIdRef() << " " << __FUNCTION__
			<< " - WARNING: ASIO input buffer size (" << bufferDurationFrames << " frames / "
			<< RefTimeToMilisecs(actualBufferDuration) << "ms at " << asioSampleRate
			<< "Hz) exceeds Rocksmith's ~3ms capture window and may cause pitch/fret tracking errors on low strings. "
			<< "Recommended ASIO buffer size for " << asioSampleRate << "Hz is " << recommendedFrames << " samples." << std::endl;
	}

	// setup ASIO streaming
    try {
        if (m_AsioSharedHost.Setup(*pFormat,bufferDurationFrames)!=ASE_OK) return E_FAIL;
    } catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }

	memset(&m_WaveFormat, 0, sizeof(m_WaveFormat));
	if (pFormat->wFormatTag == WAVE_FORMAT_EXTENSIBLE)
	{
		m_WaveFormat = *(WAVEFORMATEXTENSIBLE*)pFormat;
	}
	else
	{
		m_WaveFormat.Format = *pFormat;
	}

	try
	{
		m_debug = rslog::DebugEnabled();
		UpdateChannelMap();
		if (m_routes.empty()) return AUDCLNT_E_UNSUPPORTED_FORMAT;

		const UINT32 asioNumFrames = m_AsioSharedHost.GetBufferNumFrames();
		m_AsioSampleRate = m_AsioSharedHost.GetAsioSampleRate() ? m_AsioSharedHost.GetAsioSampleRate() : pFormat->nSamplesPerSec;
		const bool resample = m_AsioSampleRate != pFormat->nSamplesPerSec;

		UINT32 numFrames = asioNumFrames;
		if (resample)
		{
			numFrames = (UINT32)(((std::uint64_t)asioNumFrames * pFormat->nSamplesPerSec + m_AsioSampleRate - 1) / m_AsioSampleRate);
			RS_INFO << std::dec << m_AsioDevice.GetIdRef() << " " << __FUNCTION__
				<< " - real-time resampling active: ASIO " << m_AsioSampleRate << "Hz (" << asioNumFrames
				<< " frames) <-> Host " << pFormat->nSamplesPerSec << "Hz (up to " << numFrames << " frames)" << std::endl;
		}

		if (!numFrames || numFrames > 262144) return AUDCLNT_E_UNSUPPORTED_FORMAT;
		m_bufferNumFrames = numFrames;
		m_frontBufferFrames = numFrames;
		m_backBufferFrames = numFrames;
		m_frontBuffer.assign(pFormat->nBlockAlign * numFrames, 0);
		m_backBuffer.assign(pFormat->nBlockAlign * numFrames, 0);

		// Optional independent WASAPI stream output. It receives the processed mix
		// from the callback and never participates in the ASIO device's render path.
		m_StreamOutput.reset();
		m_bridge.reset();
		if (m_AsioDevice.GetConfig().isOutput)
		{
			const DWORD maxCallbackFrames = numFrames;
			const RSStreamOutputConfig& streamConfig = GetStreamOutputConfig();
			if (streamConfig.enabled && streamConfig.windowsAudio)
			{
				std::unique_ptr<WasapiStreamOutput> stream(new WasapiStreamOutput());
				if (stream->Initialize(streamConfig.device, pFormat->nSamplesPerSec, streamConfig.bufferMilliseconds,
					streamConfig.volumePercent, maxCallbackFrames, streamConfig.periodMilliseconds,
					streamConfig.adaptiveLatency, streamConfig.rawMode, streamConfig.statistics, streamConfig.autoReconnect))
					m_StreamOutput = std::move(stream);
                if (m_StreamOutput) {
                    m_streamMix.resize(2*numFrames);
                    if (m_debug && streamConfig.statistics) { m_submitTime=std::make_unique<AudioTiming>(); m_submitTime->Init(); }
                }
			}
		}

		const auto maxFrames = (std::max)(numFrames, asioNumFrames);
		m_mix.resize(2 * maxFrames);
		const bool output = m_AsioDevice.GetConfig().isOutput;
		if (resample)
		{
			m_converted.resize(2 * maxFrames);
			m_bridge = std::make_unique<RateBridge>(output ? pFormat->nSamplesPerSec : m_AsioSampleRate,
				output ? m_AsioSampleRate : pFormat->nSamplesPerSec, maxFrames,!output && pFormat->nChannels==1);
            if (m_debug) RS_INFO << "  ASIO Kaiser " << m_bridge->Delay()*2+1 << " taps, delay "
                << 1000.*m_bridge->Delay()/(output?pFormat->nSamplesPerSec:m_AsioSampleRate) << " ms" << std::endl;
		}
		// Select the common direct route once. Mixed and mirrored channels use the general path.
		m_fastFloat = !resample && numFrames >= 8 && m_gameSampleType == ASIOSTFloat32LSB &&
			(m_routes[0].type == ASIOSTFloat32LSB || m_routes[0].type == ASIOSTInt32LSB) &&
			(output ? pFormat->nChannels == 2 && m_routes.size() == 2 && m_routes[0].mix == 0 &&
				m_routes[1].mix == 1 && m_routes[0].type == m_routes[1].type :
				pFormat->nChannels == 1 && m_routes.size() == 1) && SupportsAvx2();
		if (output) m_RenderClient = new RSAsioAudioRenderClient(*this);
		else m_CaptureClient = new RSAsioAudioCaptureClient(*this);
		m_UsingEventHandle = useEventCallback;
		if (!output) {
            LARGE_INTEGER frequency{};
            QueryPerformanceFrequency(&frequency);
            m_cachedLatency=m_AsioSharedHost.InputLatency();
            m_qpcHz=frequency.QuadPart;
            m_captureTicks=(uint64_t(m_cachedLatency+(m_bridge?m_bridge->Delay():0))*m_qpcHz)/m_AsioSampleRate;
        }
        m_AsioSharedHost.AddBufferSwitchListener(this);
        setup.rollback=false;
		m_IsInitialized = true;
	}
	catch (const std::bad_alloc&)
	{
		if (m_RenderClient) { m_RenderClient->Release(); m_RenderClient = nullptr; }
		if (m_CaptureClient) { m_CaptureClient->Release(); m_CaptureClient = nullptr; }
		return E_OUTOFMEMORY;
	}

	return S_OK;
}

HRESULT RSAsioAudioClient::GetBufferSize(UINT32 *pNumBufferFrames)
{
	if (!pNumBufferFrames)
		return E_POINTER;

	if (!m_IsInitialized)
		return AUDCLNT_E_NOT_INITIALIZED;

	if (!m_AsioSharedHost.IsValid())
		return AUDCLNT_E_DEVICE_INVALIDATED;

	*pNumBufferFrames = m_bufferNumFrames;

	return S_OK;
}

HRESULT RSAsioAudioClient::GetStreamLatency(REFERENCE_TIME *phnsLatency)
{
	if (!phnsLatency)
		return E_POINTER;

	if (!m_IsInitialized)
		return AUDCLNT_E_NOT_INITIALIZED;

	if (!m_AsioSharedHost.IsValid())
		return AUDCLNT_E_DEVICE_INVALIDATED;

	REFERENCE_TIME in, out;
	if (!m_AsioSharedHost.GetLatencyTime(in, out))
		return E_FAIL;

	*phnsLatency = m_AsioDevice.GetConfig().isOutput ? out : in;

	return S_OK;
}

HRESULT RSAsioAudioClient::GetCurrentPadding(UINT32 *pNumPaddingFrames)
{
	if (!pNumPaddingFrames)
		return E_POINTER;

	if (!m_IsInitialized)
		return AUDCLNT_E_NOT_INITIALIZED;

	std::lock_guard<std::mutex> g(m_bufferMutex);

	bool isBufferWaiting = false;

	if (m_AsioDevice.GetConfig().isOutput)
	{
		if (m_RenderClient)
			isBufferWaiting = m_RenderClient->HasNewBufferWaiting() || m_RenderClient->HasOutstandingBuffer();
		*pNumPaddingFrames = isBufferWaiting ? 0 : m_bufferNumFrames;
	}
	else
	{
		if (m_CaptureClient)
			isBufferWaiting = m_CaptureClient->HasNewBufferWaiting();
		const auto replay=m_CaptureClient ? m_CaptureClient->ReplaySize() : 0;
        *pNumPaddingFrames = replay ? replay : isBufferWaiting ? m_frontBufferFrames : 0;
	}

	return S_OK;
}

HRESULT RSAsioAudioClient::IsFormatSupported(AUDCLNT_SHAREMODE ShareMode, const WAVEFORMATEX *pFormat, WAVEFORMATEX **ppClosestMatch)
{
	if (ppClosestMatch) *ppClosestMatch = nullptr;
	if (!pFormat) return E_POINTER;

	if (!m_AsioSharedHost.IsValid())
		return AUDCLNT_E_DEVICE_INVALIDATED;

	static std::atomic<bool> first{true};
	if (first.exchange(false))
	{
		if (ShareMode != AUDCLNT_SHAREMODE_EXCLUSIVE)
		{
			MessageBox(GetGameWindow(), TEXT("Tried to initialize audio without exclusivity.\nDid you set ExclusiveMode=1 in Rocksmith.ini?"), TEXT("RS-ASIO Error"), MB_OK | MB_ICONERROR);
		}
	}

	// we only support exclusive mode
	if (ShareMode != AUDCLNT_SHAREMODE_EXCLUSIVE)
	{
		RS_ERROR << "  shared mode is not supported" << std::endl;
		return AUDCLNT_E_UNSUPPORTED_FORMAT;
	}

	// check channels
	if ((pFormat->wFormatTag == WAVE_FORMAT_EXTENSIBLE && pFormat->cbSize < sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) ||
		pFormat->nChannels > m_AsioDevice.GetNumWasapiChannels())
	{
		RS_ERROR << "  unsupported number of channels: " << pFormat->nChannels << std::endl;
		return AUDCLNT_E_UNSUPPORTED_FORMAT;
	}
	if (m_AsioDevice.GetConfig().numAsioChannels == 0)
	{
		RS_ERROR << "  endpoint has no configured channels" << std::endl;
		return AUDCLNT_E_UNSUPPORTED_FORMAT;
	}

	// check compatibility with asio host
	if (!m_AsioSharedHost.IsWaveFormatSupported(*pFormat, m_AsioDevice.GetConfig().isOutput, m_AsioDevice.GetConfig().baseAsioChannelNumber, m_AsioDevice.GetConfig().numAsioChannels))
	{
		RS_INFO << "  requested format is not supported" << std::endl;
		return AUDCLNT_E_UNSUPPORTED_FORMAT;
	}

	return S_OK;
}

HRESULT RSAsioAudioClient::GetMixFormat(WAVEFORMATEX **ppDeviceFormat)
{
	if (!ppDeviceFormat)
		return E_POINTER;
	*ppDeviceFormat = nullptr;
	if (!m_AsioSharedHost.IsValid())
		return AUDCLNT_E_DEVICE_INVALIDATED;

	// Report the effective Rocksmith rate independently of the hardware clock.
	const DWORD reportedRate = GetGameSampleRate();

	WAVEFORMATEX* fmt = (WAVEFORMATEX*)CoTaskMemAlloc(sizeof(WAVEFORMATEX));
	if (!fmt)
		return E_OUTOFMEMORY;
	fmt->wFormatTag = WAVE_FORMAT_PCM;
	fmt->nChannels = m_AsioDevice.GetNumWasapiChannels();
	fmt->wBitsPerSample = 16;
	fmt->nSamplesPerSec = reportedRate;
	fmt->nBlockAlign = fmt->nChannels * (fmt->wBitsPerSample / 8);
	fmt->nAvgBytesPerSec = fmt->nBlockAlign * fmt->nSamplesPerSec;
	fmt->cbSize = 0; // no extra info

	*ppDeviceFormat = fmt;

	return S_OK;
}

HRESULT RSAsioAudioClient::GetDevicePeriod(REFERENCE_TIME *phnsDefaultDevicePeriod, REFERENCE_TIME *phnsMinimumDevicePeriod)
{
	if (!phnsDefaultDevicePeriod && !phnsMinimumDevicePeriod)
		return E_POINTER;

	if (!m_AsioSharedHost.IsValid())
		return AUDCLNT_E_DEVICE_INVALIDATED;

	const auto period = m_IsInitialized ? AudioFramesToDuration(m_AsioSharedHost.GetBufferNumFrames(), m_AsioSampleRate) : MilisecsToRefTime(3);
	if (phnsDefaultDevicePeriod)
	{
		*phnsDefaultDevicePeriod = period;
	}
	if (phnsMinimumDevicePeriod)
	{
		*phnsMinimumDevicePeriod = period;
	}

	return S_OK;
}

HRESULT RSAsioAudioClient::Start()
{
	std::lock_guard<std::mutex> g(m_controlMutex);

	if (!m_IsInitialized)
		return AUDCLNT_E_NOT_INITIALIZED;

	if (m_UsingEventHandle && !m_EventHandle)
		return AUDCLNT_E_EVENTHANDLE_NOT_SET;

	if (!m_AsioSharedHost.IsValid())
		return AUDCLNT_E_DEVICE_INVALIDATED;

	if (m_IsStarted)
		return AUDCLNT_E_NOT_STOPPED;

	if (m_StreamOutput) {
        if (m_submitTime) { *m_submitTime={}; m_submitTime->Init(); }
        m_StreamOutput->Start();
    }
	{
		std::lock_guard<std::mutex> lock(m_bufferMutex);
        // Stop pauses the stream. Only Reset discards its audio and position.
        if (m_StreamOutput && m_BuffersWereSwapped) {
            float gain=1;
            m_AsioDevice.GetSoftwareVolumeScalar(&gain);
            PublishStream(m_frontBuffer.data(),gain);
        }
		if (m_debug) m_skippedBufferSwitches.store(0, std::memory_order_relaxed);
		m_IsStarted = true;
		if (m_UsingEventHandle && ((m_RenderClient && m_RenderClient->HasNewBufferWaiting()) ||
            (m_CaptureClient && (m_CaptureClient->HasNewBufferWaiting() || m_CaptureClient->ReplaySize()))))
			SetEvent(m_EventHandle);
	}

	// start ASIO streaming
	if (m_AsioSharedHost.Start() != ASE_OK)
	{
		{
			std::lock_guard<std::mutex> lock(m_bufferMutex);
			m_IsStarted = false;
		}
		if (m_StreamOutput)
			m_StreamOutput->Stop();
		return E_FAIL;
	}

	return S_OK;
}

HRESULT RSAsioAudioClient::Stop()
{
	std::lock_guard<std::mutex> g(m_controlMutex);

	if (!m_IsInitialized)
		return AUDCLNT_E_NOT_INITIALIZED;

	if (m_IsStarted)
	{
		m_AsioSharedHost.Stop();
	}

	// Quiesce a shared driver callback before stopping the stream worker.
	{
		std::lock_guard<std::mutex> g2(m_bufferMutex);
		m_IsStarted = false;
	}

	if (m_StreamOutput)
		m_StreamOutput->Stop();
    if (m_submitTime && m_submitTime->count)
        RS_INFO << "Stream.Output: ReleaseBuffer to queue avg/max us "
            << m_submitTime->ticks*m_submitTime->us/m_submitTime->count << "/"
            << m_submitTime->longest*m_submitTime->us << std::endl;
    const uint64_t skipped = m_debug ? m_skippedBufferSwitches.exchange(0, std::memory_order_relaxed) : 0;
	if (skipped > 0)
		RS_INFO << m_AsioDevice.GetIdRef() << " skipped " << skipped
			<< " ASIO buffer callbacks because the audio buffer was busy" << std::endl;

	return S_OK;
}

HRESULT RSAsioAudioClient::Reset()
{
	std::lock_guard<std::mutex> g(m_controlMutex);

	if (!m_IsInitialized)
		return AUDCLNT_E_NOT_INITIALIZED;

	if (m_IsStarted)
		return AUDCLNT_E_NOT_STOPPED;

	std::lock_guard<std::mutex> lock(m_bufferMutex);
	if ((m_RenderClient && m_RenderClient->HasOutstandingBuffer()) ||
		(m_CaptureClient && m_CaptureClient->HasOutstandingBuffer())) return AUDCLNT_E_BUFFER_OPERATION_PENDING;
	m_BuffersWereSwapped = false;
	if (m_RenderClient) m_RenderClient->ResetPending(true);
	if (m_CaptureClient) m_CaptureClient->ResetPending(false);
	ResetResamplerState();

	return S_OK;
}

HRESULT RSAsioAudioClient::SetEventHandle(HANDLE eventHandle)
{
	std::lock_guard<std::mutex> g(m_controlMutex);

	if (!m_AsioSharedHost.IsValid())
		return AUDCLNT_E_DEVICE_INVALIDATED;

	if (!m_IsInitialized)
		return AUDCLNT_E_NOT_INITIALIZED;

	if (!m_UsingEventHandle)
		return AUDCLNT_E_EVENTHANDLE_NOT_EXPECTED;

	// the docs don't mention which error to return - if any - when we attempt to set the event handle
	// after calling Start()
	if (m_IsStarted)
		return E_FAIL;

	if (!eventHandle || eventHandle == INVALID_HANDLE_VALUE) return E_INVALIDARG;
	m_EventHandle = eventHandle;

	return S_OK;
}

HRESULT RSAsioAudioClient::GetService(REFIID riid, void **ppv)
{
	if (!ppv) return E_POINTER;
	*ppv = nullptr;
	if (riid == __uuidof(IAudioRenderClient))
	{
		if (m_RenderClient)
		{
			RS_INFO << "  returning render client" << std::endl;
			m_RenderClient->AddRef();
			*ppv = m_RenderClient;
			return S_OK;
		}
	}
	else if (riid == __uuidof(IAudioCaptureClient))
	{
		if (m_CaptureClient)
		{
			RS_INFO << "  returning capture client" << std::endl;
			m_CaptureClient->AddRef();
			*ppv = m_CaptureClient;
			return S_OK;
		}
	}

	return E_NOINTERFACE;
}


HRESULT RSAsioAudioClient::IsOffloadCapable(AUDIO_STREAM_CATEGORY Category, BOOL *pbOffloadCapable)
{
	return E_NOTIMPL;
}

HRESULT RSAsioAudioClient::SetClientProperties(const AudioClientProperties *pProperties)
{
	if (!pProperties)
		return E_POINTER;

	return E_NOTIMPL;
}

HRESULT RSAsioAudioClient::GetBufferSizeLimits(const WAVEFORMATEX *pFormat, BOOL bEventDriven, REFERENCE_TIME *phnsMinBufferDuration, REFERENCE_TIME *phnsMaxBufferDuration)
{
	if (!pFormat || !phnsMinBufferDuration || !phnsMaxBufferDuration)
		return E_POINTER;

	return E_NOTIMPL;
}


HRESULT RSAsioAudioClient::GetSharedModeEnginePeriod(const WAVEFORMATEX *pFormat, UINT32 *pDefaultPeriodInFrames, UINT32 *pFundamentalPeriodInFrames, UINT32 *pMinPeriodInFrames, UINT32 *pMaxPeriodInFrames)
{
	if (!pFormat || !pDefaultPeriodInFrames || !pFundamentalPeriodInFrames || !pMinPeriodInFrames || !pMaxPeriodInFrames)
		return E_POINTER;

	return E_NOTIMPL;
}

HRESULT RSAsioAudioClient::GetCurrentSharedModeEnginePeriod(WAVEFORMATEX **ppFormat, UINT32 *pCurrentPeriodInFrames)
{
	if (!ppFormat || !pCurrentPeriodInFrames)
		return E_POINTER;

	return E_NOTIMPL;
}

HRESULT RSAsioAudioClient::InitializeSharedAudioStream(DWORD StreamFlags, UINT32 PeriodInFrames, const WAVEFORMATEX *pFormat, LPCGUID AudioSessionGuid)
{
	if (!pFormat)
		return E_POINTER;

	return E_NOTIMPL;
}

void RSAsioAudioClient::PublishStream(const BYTE* data,float gain)
{
    // The producer is ReleaseBuffer, or Start for a pre-filled block.
    if (m_gameSampleType==ASIOSTFloat32LSB && m_WaveFormat.Format.nChannels==2 &&
        gain==1 && (m_streamGain<0 || m_streamGain==1)) {
        m_StreamOutput->PushFloatInterleaved(reinterpret_cast<const float*>(data),m_bufferNumFrames,2);
        m_streamGain=1;
        return;
    }
    AudioProcessing::ToFloatStereo(data,m_gameSampleType,m_WaveFormat.Format.nChannels,m_bufferNumFrames,m_streamMix.data());
    AudioProcessing::Ramp(m_streamMix.data(),m_bufferNumFrames,gain,m_streamGain,m_streamGainFrames,m_WaveFormat.Format.nSamplesPerSec);
    m_StreamOutput->PushFloatInterleaved(m_streamMix.data(),m_bufferNumFrames,2);
}

void RSAsioAudioClient::SubmitBuffer(bool silent)
{
	const auto start=m_submitTime?AudioTiming::Now():0;
    if (silent) memset(m_backBuffer.data(), 0, m_backBuffer.size());
    // The outstanding render buffer belongs to the game until the swap.
    // Serialize with Start/Stop, but leave the callback mutex free during conversion.
    std::unique_lock<std::mutex> control(m_controlMutex,std::defer_lock);
    if (m_StreamOutput) control.lock();
    if (m_StreamOutput && m_IsStarted) {
        float gain=1;
        m_AsioDevice.GetSoftwareVolumeScalar(&gain);
        PublishStream(m_backBuffer.data(),gain);
        if (m_submitTime) m_submitTime->Observe(AudioTiming::Now()-start);
    }
    std::lock_guard<std::mutex> lock(m_bufferMutex);
    SwapBuffersLocked();
    m_silent=silent;
    m_BuffersWereSwapped = true;
}

void RSAsioAudioClient::SwapBuffersLocked()
{
	std::swap(m_frontBuffer, m_backBuffer);
	std::swap(m_frontBufferFrames, m_backBufferFrames);
}

bool RSAsioAudioClient::OnAsioBufferSwitch(unsigned buffIdx,bool resync)
{
    std::unique_lock<std::mutex> lock(m_bufferMutex, std::try_to_lock);
    if (!lock)
    {
        if (m_debug) m_skippedBufferSwitches.fetch_add(1, std::memory_order_relaxed);
        if (m_CaptureClient) ++m_missed;
        return false;
    }
    if (!m_IsStarted) { m_missed=0; return false; }
    if (!m_AsioSharedHost.IsValid()) {
        if (m_EventHandle) SetEvent(m_EventHandle);
        return false;
    }
    if (m_CaptureClient) {
        const auto latency=m_AsioSharedHost.InputLatency();
        if (latency && latency!=m_cachedLatency) {
            m_cachedLatency=latency;
            m_captureTicks=(uint64_t(latency+(m_bridge?m_bridge->Delay():0))*m_qpcHz)/m_AsioSampleRate;
        }
        const auto stamp=AudioTiming::Now();
        m_firstFrameQpc=latency && stamp>m_captureTicks ? stamp-m_captureTicks : 0;
        if (resync || m_missed) {
            m_CaptureClient->Skip(m_missed*m_AsioSharedHost.GetBufferNumFrames()*m_WaveFormat.Format.nSamplesPerSec/m_AsioSampleRate);
            m_missed=0;
            if (m_bridge) m_bridge->Reset();
        }
    }

    const auto frames = m_AsioSharedHost.GetBufferNumFrames();
    const auto& fmt = m_WaveFormat.Format;
    float gain = 1.f;
    m_AsioDevice.GetSoftwareVolumeScalar(&gain);
    bool signal = false, written=false;
    float* const mix = m_mix.data();
    // Volume transitions retain the existing sample-by-sample ramp.
    const bool direct = m_fastFloat && std::isfinite(gain) && (m_previousGain < 0 || m_previousGain == gain);

    if (m_RenderClient)
    {
        const bool fresh = m_BuffersWereSwapped;
        const bool process = m_bridge || gain != 1.f || (m_previousGain >= 0 && m_previousGain != gain);
        const float* monitor = mix;
        written=fresh || !!m_bridge;
        if (written && m_routes.size()!=m_AsioSharedHost.ActiveOutputs()) m_AsioSharedHost.ClearOutputs(buffIdx);
        uint32_t streamed = frames;
        const bool silence=fresh && m_silent && !m_bridge;
        if (silence) {
            written=false;
            m_previousGain=gain;
            m_gainFrames=0;
        }
        else if (fresh && direct)
        {
            RenderAvx2((const float*)m_frontBuffer.data(), m_routes[0].buffer->buffers[buffIdx],
                m_routes[1].buffer->buffers[buffIdx], nullptr,
                frames, gain, m_routes[0].type == ASIOSTInt32LSB);
            m_previousGain = gain;
        }
        else if (fresh && process)
        {
            AudioProcessing::ToFloatStereo(m_frontBuffer.data(), m_gameSampleType, fmt.nChannels, m_bufferNumFrames, mix);
            AudioProcessing::Ramp(mix,m_bufferNumFrames,gain,m_previousGain,m_gainFrames,fmt.nSamplesPerSec);
        }
        else if (fresh)
            m_previousGain = gain;

        if (m_bridge)
        {
            if (fresh)
            {
                if (!m_bridge->Append(mix,m_bufferNumFrames)) {
                    m_bridge->Reset();
                    if (!m_bridge->Append(mix,m_bufferNumFrames)) return false;
                }
                m_PendingRenderNotify = true;
            }
            const auto need = m_bridge->Needed(frames);
            if (need>m_bridge->Available() && !m_bridge->Append(nullptr,need-m_bridge->Available())) return false;
            m_bridge->Produce(m_converted.data(), frames, streamed);
            monitor = m_converted.data();
        }
        if (!silence && !direct && (fresh || m_bridge))
        {
            for (const auto& ch : m_routes)
            {
                const BYTE* src = process ? (const BYTE*)(monitor + ch.mix) :
                    m_frontBuffer.data() + ch.mix * m_gameSampleBytes;
                (process?ch.scaled:ch.raw)(src,process?2*sizeof(float):fmt.nBlockAlign,
                    (BYTE*)ch.buffer->buffers[buffIdx],ch.bytes,frames);
            }
        }
        // A fractional phase can require one extra source sample for the next block.
        if (m_bridge ? m_PendingRenderNotify && m_bridge->Available() < m_bridge->Needed(frames) : fresh)
        {
            signal = m_RenderClient->NotifyNewBuffer();
            m_PendingRenderNotify = false;
        }
        m_BuffersWereSwapped = false;
    }
    else if (direct)
    {
        const auto& ch = m_routes[0];
        CaptureAvx2(ch.buffer->buffers[buffIdx], (float*)m_frontBuffer.data(), frames, gain,
            ch.type == ASIOSTInt32LSB);
        m_previousGain = gain;
        m_frontBufferFrames = frames;
        signal = m_CaptureClient->NotifyNewBuffer();
    }
    else
    {
        const bool process = m_bridge || gain != 1.f || (m_previousGain >= 0 && m_previousGain != gain);
        m_frontBufferFrames = frames;
        if (process && m_routes.size()<fmt.nChannels) std::fill_n(mix,2*frames,0.f);
        if (!process && m_routes.size() < fmt.nChannels)
            std::fill(m_frontBuffer.begin(), m_frontBuffer.end(), 0);
        for (const auto& ch : m_routes)
        {
            BYTE* dst = process ? (BYTE*)(mix + ch.mix) : m_frontBuffer.data() + ch.mix * m_gameSampleBytes;
            (process?ch.scaled:ch.raw)((BYTE*)ch.buffer->buffers[buffIdx],ch.bytes,
                dst,process?2*sizeof(float):fmt.nBlockAlign,frames);
        }
        if (process)
        {
            if (fmt.nChannels == 1 && !m_bridge)
                for (DWORD i=0; i<frames; ++i) mix[2*i+1] = mix[2*i];
            float* captured = mix;
            if (m_bridge)
            {
                if (!m_bridge->Append(mix,frames)) {
                    m_CaptureClient->Skip(uint64_t(m_bridge->Available())*fmt.nSamplesPerSec/m_AsioSampleRate);
                    m_bridge->Reset();
                    if (!m_bridge->Append(mix,frames)) return false;
                }
                uint32_t consumed;
                captured = m_converted.data();
                m_frontBufferFrames = m_bridge->Produce(captured, m_bufferNumFrames, consumed);
            }
            AudioProcessing::Ramp(captured,m_frontBufferFrames,gain,m_previousGain,m_gainFrames,fmt.nSamplesPerSec);
            AudioProcessing::CopyConvertFormat((BYTE*)captured, ASIOSTFloat32LSB,
                fmt.nChannels == 1 ? 2*sizeof(float) : sizeof(float), m_frontBufferFrames * fmt.nChannels,
                m_frontBuffer.data(), m_gameSampleType, m_gameSampleBytes);
        }
        else m_previousGain = gain;
        if (m_validBits && m_validBits<fmt.wBitsPerSample)
            AudioProcessing::RoundValidBits(m_frontBuffer.data(),m_frontBufferFrames*fmt.nChannels,m_gameSampleBytes,m_validBits);
        signal = m_frontBufferFrames && m_CaptureClient->NotifyNewBuffer();
    }
    if (signal && m_UsingEventHandle && m_EventHandle) SetEvent(m_EventHandle);
    return written;
}

void RSAsioAudioClient::UpdateChannelMap()
{
	const bool isOutput = m_AsioDevice.GetConfig().isOutput;
	const WORD baseChannel = m_AsioDevice.GetConfig().baseAsioChannelNumber;
	const WORD altOutputBaseChannel = m_AsioDevice.GetConfig().altOutputBaseAsioChannelNumber.value_or((unsigned)baseChannel);
	const WORD maxAsioChannel = isOutput ? m_AsioSharedHost.GetNumOutputChannels() : m_AsioSharedHost.GetNumInputChannels();

	const WORD numRequestedChannels = m_AsioDevice.GetConfig().numAsioChannels;
	const WORD numBufferChannels = m_WaveFormat.Format.nChannels;

	std::vector<int> channelMap(isOutput ? maxAsioChannel : numBufferChannels);
	for (auto& c : channelMap)
		c = -1;

	if (isOutput)
	{
		WORD i = baseChannel;
		WORD srcChannel = 0;
		while (i < channelMap.size() && srcChannel < numRequestedChannels)
		{
			channelMap[i] = srcChannel % numBufferChannels;
			++srcChannel;
			++i;
		}

		if (altOutputBaseChannel != baseChannel)
		{
			i = altOutputBaseChannel;
			srcChannel = 0;
			while (i < channelMap.size() && srcChannel < numRequestedChannels)
			{
				// don't overwrite primary base channel
				if (channelMap[i] == -1)
					channelMap[i] = srcChannel % numBufferChannels;
				++srcChannel;
				++i;
			}
		}
	}
	else
	{
		for (WORD i = 0; i < numBufferChannels; ++i)
		{
			const WORD wantedAsioBuffer = baseChannel + (i % numRequestedChannels);
			if (wantedAsioBuffer < maxAsioChannel)
				channelMap[i] = wantedAsioBuffer;
		}
	}
	m_routes.clear();
	for (unsigned i=0; i<channelMap.size(); ++i)
	{
		if (channelMap[i] < 0) continue;
		const auto ch = isOutput ? i : unsigned(channelMap[i]);
		auto* info = isOutput ? m_AsioSharedHost.GetOutputChannelInfo(ch) : m_AsioSharedHost.GetInputChannelInfo(ch);
		auto* buf = isOutput ? m_AsioSharedHost.GetOutputBuffer(ch) : m_AsioSharedHost.GetInputBuffer(ch);
		if (info && buf && GetAsioSampleTypeNumBytes(info->type))
			{
            const auto select=[&](ASIOSampleType t) {
                return isOutput ? AudioProcessing::GetConverter(t,info->type) : AudioProcessing::GetConverter(info->type,t);
            };
            auto raw=select(m_gameSampleType), scaled=select(ASIOSTFloat32LSB);
            if (raw && scaled)
                m_routes.push_back({buf, info->type, GetAsioSampleTypeNumBytes(info->type),
                    isOutput ? channelMap[i] : int(i), raw, scaled});
        }
	}
}

void RSAsioAudioClient::ResetResamplerState()
{
	m_streamGain=m_previousGain=-1;
    m_gainFrames=m_streamGainFrames=0;
	m_PendingRenderNotify = false;
	if (m_bridge) m_bridge->Reset();
}
