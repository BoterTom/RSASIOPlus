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

RSAsioAudioClient::RSAsioAudioClient(RSAsioDevice& asioDevice)
	: m_AsioDevice(asioDevice)
	, m_AsioSharedHost(m_AsioDevice.GetAsioHost())
{
	m_AsioDevice.AddRef();
	m_AsioSharedHost.AddRef();

	m_MyUnknown = new MyUnknown();
	m_MyUnknown->RefCountHackEnabled = asioDevice.GetConfig().enableRefCountHack.value_or(m_AsioSharedHost.GetIsAsio4All());

	memset(&m_WaveFormat, 0, sizeof(m_WaveFormat));
}

RSAsioAudioClient::~RSAsioAudioClient()
{
	rslog::info_ts() << m_AsioDevice.GetIdRef() << " " << __FUNCTION__ << std::endl;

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

	static bool isFirstTimeCalled = true;
	if (isFirstTimeCalled)
	{
		if (!useEventCallback)
		{
			MessageBox(GetGameWindow(), TEXT("Tried to initialize audio without using an event callback.\nDid you set Win32UltraLowLatencyMode=1 in Rocksmith.ini?"), TEXT("RS-ASIO Error"), MB_OK | MB_ICONERROR);
		}
		isFirstTimeCalled = false;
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

	const bool isFloat = pFormat->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
		reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(pFormat)->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
	if (!AsioSampleTypeFromFormat(&m_gameSampleType, pFormat->wBitsPerSample, isFloat))
		return AUDCLNT_E_UNSUPPORTED_FORMAT;
	m_gameSampleBytes = GetAsioSampleTypeNumBytes(m_gameSampleType);
	if (!m_gameSampleBytes || !pFormat->nChannels || pFormat->nBlockAlign != m_gameSampleBytes * pFormat->nChannels)
		return AUDCLNT_E_UNSUPPORTED_FORMAT;

	if (m_AsioSharedHost.SetSamplerate(pFormat->nSamplesPerSec) != ASE_OK)
		return E_FAIL;

	const DWORD asioSampleRate = m_AsioSharedHost.GetAsioSampleRate() ? m_AsioSharedHost.GetAsioSampleRate() : pFormat->nSamplesPerSec;

	rslog::info_ts() << std::dec << m_AsioDevice.GetIdRef() << " " << __FUNCTION__ << " - host requested buffer duration: " << RefTimeToMilisecs(hnsBufferDuration) << "ms (" << std::dec << DurationToAudioFrames(hnsBufferDuration, pFormat->nSamplesPerSec) << " frames)" << std::endl;
	rslog::info_ts() << m_AsioDevice.GetIdRef() << " " << (*pFormat);

	// calculate buffer duration (in ASIO frames)
	DWORD bufferDurationFrames = (DWORD)DurationToAudioFrames(hnsBufferDuration, asioSampleRate);
	switch (m_AsioDevice.GetConfig().bufferSizeMode)
	{
		case RSAsioDevice::BufferSizeMode_Host:
			break;
		case RSAsioDevice::BufferSizeMode_Driver:
			if (!m_AsioSharedHost.GetPreferredBufferSize(bufferDurationFrames))
			{
				rslog::error_ts() << m_AsioDevice.GetIdRef() << " " << __FUNCTION__ << " - Couldn't get driver preferred buffer size" << std::endl;
				return E_FAIL;
			}
			break;
		case RSAsioDevice::BufferSizeMode_Custom:
			bufferDurationFrames = m_AsioDevice.GetConfig().customBufferSize;
			break;
		default:
			rslog::error_ts() << m_AsioDevice.GetIdRef() << " " << __FUNCTION__ << " - unhandled buffer size mode" << std::endl;
			return E_INVALIDARG;
	}

	// clamp the buffer size to device limits if we're not using the preferred size from the driver
	if (m_AsioDevice.GetConfig().bufferSizeMode != RSAsioDevice::BufferSizeMode_Driver)
	{
		if (!m_AsioSharedHost.ClampBufferSizeToLimits(bufferDurationFrames))
		{
			rslog::error_ts() << m_AsioDevice.GetIdRef() << " " << __FUNCTION__ << " - Couldn't clamp buffer size to limits" << std::endl;
			return E_FAIL;
		}
	}

	const REFERENCE_TIME actualBufferDuration = AudioFramesToDuration(bufferDurationFrames, asioSampleRate);
	rslog::info_ts() << std::dec << m_AsioDevice.GetIdRef() << " " << __FUNCTION__ << " - actual buffer duration: " << RefTimeToMilisecs(actualBufferDuration) << "ms (" << std::dec << bufferDurationFrames << " ASIO frames)" << std::endl;
	if (!m_AsioDevice.GetConfig().isOutput && actualBufferDuration > MilisecsToRefTime(4))
	{
		DWORD recommendedFrames = 64;
		while (recommendedFrames * 2 <= (DWORD)std::lround((double)asioSampleRate * 0.0032))
		{
			recommendedFrames *= 2;
		}
		rslog::info_ts() << std::dec << m_AsioDevice.GetIdRef() << " " << __FUNCTION__
			<< " - WARNING: ASIO input buffer size (" << bufferDurationFrames << " frames / "
			<< RefTimeToMilisecs(actualBufferDuration) << "ms at " << asioSampleRate
			<< "Hz) exceeds Rocksmith's ~3ms capture window and may cause pitch/fret tracking errors on low strings. "
			<< "Recommended ASIO buffer size for " << asioSampleRate << "Hz is " << recommendedFrames << " samples." << std::endl;
	}

	// setup ASIO streaming
	if (m_AsioSharedHost.Setup(*pFormat, bufferDurationFrames) != ASE_OK)
		return E_FAIL;

	memset(&m_WaveFormat, 0, sizeof(m_WaveFormat));
	if (pFormat->wFormatTag == WAVE_FORMAT_EXTENSIBLE)
	{
		m_WaveFormat = *(WAVEFORMATEXTENSIBLE*)pFormat;
	}
	else
	{
		m_WaveFormat.Format = *pFormat;
	}

	UpdateChannelMap();

	if (m_AsioDevice.GetConfig().isOutput)
	{
		m_RenderClient = new RSAsioAudioRenderClient(*this);
	}
	else
	{
		m_CaptureClient = new RSAsioAudioCaptureClient(*this);
	}

	const UINT32 asioNumFrames = m_AsioSharedHost.GetBufferNumFrames();
	m_AsioSampleRate = m_AsioSharedHost.GetAsioSampleRate() ? m_AsioSharedHost.GetAsioSampleRate() : pFormat->nSamplesPerSec;
	m_ResamplingEnabled = (m_AsioSampleRate != pFormat->nSamplesPerSec);

	UINT32 numFrames = asioNumFrames;
	if (m_ResamplingEnabled)
	{
		if (m_AsioDevice.GetConfig().isOutput)
		{
			numFrames = (UINT32)(((std::uint64_t)asioNumFrames * pFormat->nSamplesPerSec + m_AsioSampleRate - 1) / m_AsioSampleRate);
		}
		else
		{
			numFrames = (UINT32)(((std::uint64_t)asioNumFrames * pFormat->nSamplesPerSec) / m_AsioSampleRate) + 1;
		}
		if (numFrames == 0)
			numFrames = 1;
		rslog::info_ts() << std::dec << m_AsioDevice.GetIdRef() << " " << __FUNCTION__
			<< " - real-time resampling active: ASIO " << m_AsioSampleRate << "Hz (" << asioNumFrames
			<< " frames) <-> Host " << pFormat->nSamplesPerSec << "Hz (up to " << numFrames << " frames)" << std::endl;
	}

	m_bufferNumFrames = numFrames;
	m_frontBufferFrames = numFrames;
	m_backBufferFrames = numFrames;
	const UINT32 allocFrames = numFrames + 4;
	m_frontBuffer.resize(pFormat->nBlockAlign * allocFrames);
	m_backBuffer.resize(pFormat->nBlockAlign * allocFrames);
	memset(m_frontBuffer.data(), 0, m_frontBuffer.size());
	memset(m_backBuffer.data(), 0, m_backBuffer.size());

	// Optional independent WASAPI stream output. It receives the processed mix
	// from the callback and never participates in the ASIO device's render path.
	if (m_AsioDevice.GetConfig().isOutput)
	{
		const DWORD maxCallbackFrames = asioNumFrames;
		const RSStreamOutputConfig& streamConfig = GetStreamOutputConfig();
		if (streamConfig.enabled && streamConfig.windowsAudio)
		{
			std::unique_ptr<WasapiStreamOutput> stream(new WasapiStreamOutput());
			if (stream->Initialize(streamConfig.device, m_AsioSampleRate, streamConfig.bufferMilliseconds,
				streamConfig.volumePercent, maxCallbackFrames, streamConfig.periodMilliseconds,
				streamConfig.adaptiveLatency, streamConfig.rawMode, streamConfig.statistics, streamConfig.autoReconnect))
				m_StreamOutput = std::move(stream);
		}
	}

	if (m_ResamplingEnabled)
	{
		const WORD nChannels = pFormat->nChannels;
		m_ResampleHistory.resize(nChannels);
		m_ResampleInputBuffer.resize((allocFrames * 3 + asioNumFrames) * nChannels, 0.0f);
		m_ResampleOutputBuffer.resize((std::max<DWORD>)(asioNumFrames, allocFrames) * nChannels, 0.0f);
		ResetResamplerState();
	}

	m_UsingEventHandle = useEventCallback;
	m_IsInitialized = true;
	m_BuffersWereSwapped = false;

	m_AsioSharedHost.AddBufferSwitchListener(this);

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
			isBufferWaiting = m_RenderClient->HasNewBufferWaiting();
		*pNumPaddingFrames = isBufferWaiting ? m_bufferNumFrames : 0;
	}
	else
	{
		if (m_CaptureClient)
			isBufferWaiting = m_CaptureClient->HasNewBufferWaiting();
		*pNumPaddingFrames = isBufferWaiting ? m_frontBufferFrames : 0;
	}

	return S_OK;
}

HRESULT RSAsioAudioClient::IsFormatSupported(AUDCLNT_SHAREMODE ShareMode, const WAVEFORMATEX *pFormat, WAVEFORMATEX **ppClosestMatch)
{
	if (!pFormat)
		return E_POINTER;

	if (!m_AsioSharedHost.IsValid())
		return AUDCLNT_E_DEVICE_INVALIDATED;

	static bool isFirstTimeCalled = true;
	if (isFirstTimeCalled)
	{
		if (ShareMode != AUDCLNT_SHAREMODE_EXCLUSIVE)
		{
			MessageBox(GetGameWindow(), TEXT("Tried to initialize audio without exclusivity.\nDid you set ExclusiveMode=1 in Rocksmith.ini?"), TEXT("RS-ASIO Error"), MB_OK | MB_ICONERROR);
		}
		isFirstTimeCalled = false;
	}

	// we only support exclusive mode
	if (ShareMode != AUDCLNT_SHAREMODE_EXCLUSIVE)
	{
		rslog::error_ts() << "  shared mode is not supported" << std::endl;
		return AUDCLNT_E_UNSUPPORTED_FORMAT;
	}

	// check channels
	if ((pFormat->wFormatTag == WAVE_FORMAT_EXTENSIBLE && pFormat->cbSize < sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) ||
		pFormat->nChannels > m_AsioDevice.GetNumWasapiChannels())
	{
		rslog::error_ts() << "  unsupported number of channels: " << pFormat->nChannels << std::endl;
		return AUDCLNT_E_UNSUPPORTED_FORMAT;
	}
	if (m_AsioDevice.GetConfig().numAsioChannels == 0)
	{
		rslog::error_ts() << "  endpoint has no configured channels" << std::endl;
		return AUDCLNT_E_UNSUPPORTED_FORMAT;
	}

	// check compatibility with asio host
	if (!m_AsioSharedHost.IsWaveFormatSupported(*pFormat, m_AsioDevice.GetConfig().isOutput, m_AsioDevice.GetConfig().baseAsioChannelNumber, m_AsioDevice.GetConfig().numAsioChannels))
	{
		rslog::info_ts() << "  requested format is not supported" << std::endl;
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

	ASIOSampleRate sampleRate = 0.0;
	if (m_AsioSharedHost.GetDriver()->getSampleRate(&sampleRate) != ASE_OK)
		return E_FAIL;

	DWORD reportedRate = (DWORD)std::lround(sampleRate);
	const DWORD targetGameRate = GetGameSampleRate();
	if (m_AsioSharedHost.GetResamplingMode() != AsioSharedHost::ResamplingMode_Disabled && reportedRate != targetGameRate)
		reportedRate = targetGameRate;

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

	if (phnsDefaultDevicePeriod)
	{
		*phnsDefaultDevicePeriod = MilisecsToRefTime(3);;
	}
	if (phnsMinimumDevicePeriod)
	{
		*phnsMinimumDevicePeriod = MilisecsToRefTime(3);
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

	if (m_StreamOutput)
		m_StreamOutput->Start();
	{
		std::lock_guard<std::mutex> lock(m_bufferMutex);
		if (m_ResamplingEnabled) ResetResamplerState();
		if (m_CaptureClient) m_CaptureClient->ResetPending(false);
		m_skippedBufferSwitches.store(0, std::memory_order_relaxed);
		m_IsStarted = true;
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
	const uint64_t skipped = m_skippedBufferSwitches.exchange(0, std::memory_order_relaxed);
	if (skipped > 0)
		rslog::info_ts() << m_AsioDevice.GetIdRef() << " skipped " << skipped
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
	m_BuffersWereSwapped = false;
	if (m_RenderClient) m_RenderClient->ResetPending(true);
	if (m_CaptureClient) m_CaptureClient->ResetPending(false);
	if (m_ResamplingEnabled) ResetResamplerState();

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

	m_EventHandle = eventHandle;

	return S_OK;
}

HRESULT RSAsioAudioClient::GetService(REFIID riid, void **ppv)
{
	if (riid == __uuidof(IAudioRenderClient))
	{
		if (m_RenderClient)
		{
			rslog::info_ts() << "  returning render client" << std::endl;
			m_RenderClient->AddRef();
			*ppv = m_RenderClient;
			return S_OK;
		}
	}
	else if (riid == __uuidof(IAudioCaptureClient))
	{
		if (m_CaptureClient)
		{
			rslog::info_ts() << "  returning capture client" << std::endl;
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

void RSAsioAudioClient::SubmitBuffer(bool silent)
{
	if (silent) memset(m_backBuffer.data(), 0, m_backBuffer.size());
	std::lock_guard<std::mutex> lock(m_bufferMutex);
	SwapBuffersLocked();
	m_BuffersWereSwapped = true;
}

void RSAsioAudioClient::SwapBuffersLocked()
{
	std::swap(m_frontBuffer, m_backBuffer);
	std::swap(m_frontBufferFrames, m_backBufferFrames);
}

static inline float CubicHermiteInterpolate(float y0, float y1, float y2, float y3, float t)
{
	const float c0 = y1;
	const float c1 = 0.5f * (y2 - y0);
	const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
	const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);

	// Keep floating-point headroom. Integer destinations are saturated by the
	// format converter at the final PCM boundary; clipping here would distort
	// interpolation overshoot and would also affect the independent stream copy.
	return ((c3 * t + c2) * t + c1) * t + c0;
}

void RSAsioAudioClient::OnAsioBufferSwitch(unsigned buffIdx)
{
	if (!m_bufferMutex.try_lock())
	{
		m_skippedBufferSwitches.fetch_add(1, std::memory_order_relaxed);
		return;
	}

	std::lock_guard<std::mutex> g(m_bufferMutex, std::adopt_lock);

	const bool isOutput = m_AsioDevice.GetConfig().isOutput;

	if (!m_IsStarted) return;

	// sanity check
	if (isOutput)
	{
		if (m_ChannelMap.size() != m_AsioSharedHost.GetNumOutputChannels())
			return;
	}
	else
	{
		if (m_ChannelMap.size() < m_WaveFormat.Format.nChannels)
			return;
	}

	const auto gameSampleType = m_gameSampleType;
	const WORD gameSampleTypeSize = m_gameSampleBytes;

	// check if and how we want to do software volume processing
	float fSoftwareVolumeScalar = 1.0f;
	const bool doSoftwareVolume = m_AsioDevice.GetSoftwareVolumeScalar(&fSoftwareVolumeScalar) && fSoftwareVolumeScalar != 1.0f;

	if (m_ResamplingEnabled)
	{
		const WORD nChannels = m_WaveFormat.Format.nChannels;
		const UINT32 asioNumFrames = m_AsioSharedHost.GetBufferNumFrames();

		auto getSrcSample = [&](int idx, WORD ch) -> float
		{
			if (idx < 0)
			{
				const int hIdx = idx + 4;
				return (hIdx >= 0 && hIdx < 4) ? m_ResampleHistory[ch][hIdx] : 0.0f;
			}
			return m_ResampleInputBuffer[(size_t)idx * nChannels + ch];
		};

		auto updateHistory = [&](DWORD srcFrames)
		{
			for (WORD ch = 0; ch < nChannels; ++ch)
			{
				const float s0 = getSrcSample((int)srcFrames - 4, ch);
				const float s1 = getSrcSample((int)srcFrames - 3, ch);
				const float s2 = getSrcSample((int)srcFrames - 2, ch);
				const float s3 = getSrcSample((int)srcFrames - 1, ch);
				m_ResampleHistory[ch][0] = s0;
				m_ResampleHistory[ch][1] = s1;
				m_ResampleHistory[ch][2] = s2;
				m_ResampleHistory[ch][3] = s3;
			}
		};

		if (isOutput)
		{
			const DWORD maxFifoFrames = (DWORD)(m_ResampleInputBuffer.size() / nChannels);
			if (m_BuffersWereSwapped)
			{
				if (doSoftwareVolume)
				{
					const DWORD totalSamples = m_bufferNumFrames * nChannels;
					AudioProcessing::DoSoftwareVolumeDsp(m_frontBuffer.data(), gameSampleType, totalSamples, fSoftwareVolumeScalar);
				}

				const DWORD framesToAppend = (m_OutputFifoFrames + m_bufferNumFrames <= maxFifoFrames)
					? m_bufferNumFrames
					: (maxFifoFrames > m_OutputFifoFrames ? maxFifoFrames - m_OutputFifoFrames : 0);
				if (framesToAppend > 0)
				{
					AudioProcessing::CopyConvertFormat(
						m_frontBuffer.data(), gameSampleType, gameSampleTypeSize,
						framesToAppend * nChannels,
						(BYTE*)(m_ResampleInputBuffer.data() + (size_t)m_OutputFifoFrames * nChannels), ASIOSTFloat32LSB, sizeof(float)
					);
					m_OutputFifoFrames += framesToAppend;
				}
				m_PendingRenderNotify = true;
			}

			const double step = (double)m_WaveFormat.Format.nSamplesPerSec / (double)m_AsioSampleRate;
			const DWORD requiredSrcFrames = (std::min<DWORD>)(maxFifoFrames, (DWORD)(m_ResamplePhase + (double)asioNumFrames * step) + 1);
			if (m_OutputFifoFrames < requiredSrcFrames)
			{
				memset(
					m_ResampleInputBuffer.data() + (size_t)m_OutputFifoFrames * nChannels,
					0,
					(size_t)(requiredSrcFrames - m_OutputFifoFrames) * nChannels * sizeof(float)
				);
				m_OutputFifoFrames = requiredSrcFrames;
			}

			for (DWORD j = 0; j < asioNumFrames; ++j)
			{
				int n = (int)m_ResamplePhase;
				if ((DWORD)n >= m_OutputFifoFrames)
					n = (int)m_OutputFifoFrames - 1;
				const float t = (float)(m_ResamplePhase - (double)n);

				float* dstFrame = &m_ResampleOutputBuffer[(size_t)j * nChannels];
				for (WORD ch = 0; ch < nChannels; ++ch)
				{
					const float y0 = getSrcSample(n - 3, ch);
					const float y1 = getSrcSample(n - 2, ch);
					const float y2 = getSrcSample(n - 1, ch);
					const float y3 = getSrcSample(n, ch);
					dstFrame[ch] = CubicHermiteInterpolate(y0, y1, y2, y3, t);
				}

				m_ResamplePhase += step;
			}

			// Capture the final host mix after software volume and ASIO-rate resampling.
			if (m_StreamOutput)
				m_StreamOutput->PushFloatInterleaved(m_ResampleOutputBuffer.data(), asioNumFrames, nChannels);

			const DWORD consumedFrames = (std::min<DWORD>)((DWORD)m_ResamplePhase, m_OutputFifoFrames);
			m_ResamplePhase -= (double)consumedFrames;
			if (m_ResamplePhase < 0.0)
				m_ResamplePhase = 0.0;

			updateHistory(consumedFrames);

			const DWORD remainingFrames = m_OutputFifoFrames - consumedFrames;
			if (remainingFrames > 0 && consumedFrames > 0)
			{
				memmove(
					m_ResampleInputBuffer.data(),
					m_ResampleInputBuffer.data() + (size_t)consumedFrames * nChannels,
					(size_t)remainingFrames * nChannels * sizeof(float)
				);
			}
			m_OutputFifoFrames = remainingFrames;

			for (DWORD asioCh = 0; asioCh < m_ChannelMap.size(); ++asioCh)
			{
				const ASIOChannelInfo* asioChannelInfo = m_AsioSharedHost.GetOutputChannelInfo(asioCh);
				ASIOBufferInfo* bufferInfo = m_AsioSharedHost.GetOutputBuffer(asioCh);
				if (bufferInfo && asioChannelInfo)
				{
					const WORD asioSampleTypeSize = GetAsioSampleTypeNumBytes(asioChannelInfo->type);
					const int srcCh = m_ChannelMap[asioCh];
					if (asioSampleTypeSize)
					{
						if (srcCh >= 0)
						{
							AudioProcessing::CopyConvertFormat(
								(const BYTE*)(m_ResampleOutputBuffer.data() + srcCh), ASIOSTFloat32LSB, nChannels * sizeof(float),
								asioNumFrames,
								(BYTE*)bufferInfo->buffers[buffIdx], asioChannelInfo->type, asioSampleTypeSize
							);
						}
						else
						{
							memset(bufferInfo->buffers[buffIdx], 0, asioSampleTypeSize * asioNumFrames);
						}
					}
				}
			}
		}
		else
		{
			memset(m_ResampleInputBuffer.data(), 0, (size_t)asioNumFrames * nChannels * sizeof(float));

			for (WORD ch = 0; ch < nChannels; ++ch)
			{
				const int asioCh = m_ChannelMap[ch];
				if (asioCh >= 0)
				{
					const ASIOChannelInfo* asioChannelInfo = m_AsioSharedHost.GetInputChannelInfo(asioCh);
					ASIOBufferInfo* bufferInfo = m_AsioSharedHost.GetInputBuffer(asioCh);
					if (bufferInfo && asioChannelInfo)
					{
						const WORD asioSampleTypeSize = GetAsioSampleTypeNumBytes(asioChannelInfo->type);
						if (asioSampleTypeSize)
						{
							AudioProcessing::CopyConvertFormat(
								(const BYTE*)bufferInfo->buffers[buffIdx], asioChannelInfo->type, asioSampleTypeSize,
								asioNumFrames,
								(BYTE*)(m_ResampleInputBuffer.data() + ch), ASIOSTFloat32LSB, nChannels * sizeof(float)
							);
						}
					}
				}
			}

			const double step = (double)m_AsioSampleRate / (double)m_WaveFormat.Format.nSamplesPerSec;
			const UINT32 maxDstFrames = (UINT32)(m_ResampleOutputBuffer.size() / nChannels);
			UINT32 producedFrames = 0;

			while (m_ResamplePhase < (double)asioNumFrames && producedFrames < maxDstFrames)
			{
				int n = (int)m_ResamplePhase;
				if ((UINT32)n >= asioNumFrames)
					n = (int)asioNumFrames - 1;
				const float t = (float)(m_ResamplePhase - (double)n);

				float* dstFrame = &m_ResampleOutputBuffer[(size_t)producedFrames * nChannels];
				for (WORD ch = 0; ch < nChannels; ++ch)
				{
					const float y0 = getSrcSample(n - 3, ch);
					const float y1 = getSrcSample(n - 2, ch);
					const float y2 = getSrcSample(n - 1, ch);
					const float y3 = getSrcSample(n, ch);
					float s = CubicHermiteInterpolate(y0, y1, y2, y3, t);
					if (doSoftwareVolume)
					{
						s *= fSoftwareVolumeScalar;
						if (s > 1.0f)
							s = 1.0f;
						else if (s < -1.0f)
							s = -1.0f;
					}
					dstFrame[ch] = s;
				}

				++producedFrames;
				m_ResamplePhase += step;
			}

			m_ResamplePhase -= (double)asioNumFrames;
			if (m_ResamplePhase < 0.0)
				m_ResamplePhase = 0.0;

			updateHistory(asioNumFrames);

			m_frontBufferFrames = producedFrames;

			AudioProcessing::CopyConvertFormat(
				(const BYTE*)m_ResampleOutputBuffer.data(), ASIOSTFloat32LSB, sizeof(float),
				producedFrames * nChannels,
				m_frontBuffer.data(), gameSampleType, gameSampleTypeSize
			);
		}
	}
	else if (isOutput)
	{
		if (!m_BuffersWereSwapped)
			memset(m_frontBuffer.data(), 0, m_frontBuffer.size());
		else if (doSoftwareVolume)
			AudioProcessing::DoSoftwareVolumeDsp(m_frontBuffer.data(), gameSampleType,
				m_bufferNumFrames * m_WaveFormat.Format.nChannels, fSoftwareVolumeScalar);

		// No resampling is active, so this is the final mix at the ASIO sample rate.
		if (m_StreamOutput)
			m_StreamOutput->PushFromAudio(m_frontBuffer.data(), gameSampleType, m_bufferNumFrames,
				m_WaveFormat.Format.nChannels, m_WaveFormat.Format.nBlockAlign);

		for (DWORD asioCh = 0; asioCh < m_ChannelMap.size(); ++asioCh)
		{
			const ASIOChannelInfo* asioChannelInfo = m_AsioSharedHost.GetOutputChannelInfo(asioCh);
			ASIOBufferInfo* bufferInfo = m_AsioSharedHost.GetOutputBuffer(asioCh);
			if (bufferInfo && asioChannelInfo)
			{
				const WORD asioSampleTypeSize = GetAsioSampleTypeNumBytes(asioChannelInfo->type);
				const int srcCh = m_ChannelMap[asioCh];
				if (asioSampleTypeSize)
				{
					if (srcCh >= 0)
					{
						AudioProcessing::CopyConvertFormat(
							m_frontBuffer.data() + srcCh * gameSampleTypeSize, gameSampleType, m_WaveFormat.Format.nBlockAlign,
							m_bufferNumFrames,
							(BYTE*)bufferInfo->buffers[buffIdx], asioChannelInfo->type, asioSampleTypeSize
						);
					}
				}
			}
		}
	}
	else
	{
		m_frontBufferFrames = m_bufferNumFrames;

		for (WORD ch = 0; ch < m_WaveFormat.Format.nChannels; ++ch)
		{
			const int asioCh = m_ChannelMap[ch];
			if (asioCh >= 0)
			{
				const ASIOChannelInfo* asioChannelInfo = m_AsioSharedHost.GetInputChannelInfo(asioCh);
				ASIOBufferInfo* bufferInfo = m_AsioSharedHost.GetInputBuffer(asioCh);
				if (bufferInfo && asioChannelInfo)
				{
					const WORD asioSampleTypeSize = GetAsioSampleTypeNumBytes(asioChannelInfo->type);

					if (asioSampleTypeSize)
					{
						AudioProcessing::CopyConvertFormat(
							(BYTE*)bufferInfo->buffers[buffIdx], asioChannelInfo->type, asioSampleTypeSize,
							m_bufferNumFrames,
							m_frontBuffer.data() + ch * gameSampleTypeSize, gameSampleType, m_WaveFormat.Format.nBlockAlign
						);
					}
				}
			}
		}

		if (doSoftwareVolume)
		{
			const DWORD totalSamples = m_bufferNumFrames * m_WaveFormat.Format.nChannels;
			AudioProcessing::DoSoftwareVolumeDsp(m_frontBuffer.data(), gameSampleType, totalSamples, fSoftwareVolumeScalar);
		}
	}

	// Publish once per pending buffer, with the timestamp and data under one lock.
	bool signal = m_CaptureClient && m_CaptureClient->NotifyNewBuffer();
	if (m_RenderClient && (m_ResamplingEnabled
		? m_PendingRenderNotify && m_OutputFifoFrames < m_bufferNumFrames + 2
		: m_BuffersWereSwapped))
	{
		signal = m_RenderClient->NotifyNewBuffer();
		m_PendingRenderNotify = false;
	}
	m_BuffersWereSwapped = false;
	if (signal && m_UsingEventHandle && m_EventHandle) SetEvent(m_EventHandle);
}

void RSAsioAudioClient::UpdateChannelMap()
{
	const bool isOutput = m_AsioDevice.GetConfig().isOutput;
	const WORD baseChannel = m_AsioDevice.GetConfig().baseAsioChannelNumber;
	const WORD altOutputBaseChannel = m_AsioDevice.GetConfig().altOutputBaseAsioChannelNumber.value_or((unsigned)baseChannel);
	const WORD maxAsioChannel = isOutput ? m_AsioSharedHost.GetNumOutputChannels() : m_AsioSharedHost.GetNumInputChannels();

	const WORD numRequestedChannels = m_AsioDevice.GetConfig().numAsioChannels;
	const WORD numBufferChannels = m_WaveFormat.Format.nChannels;

	m_ChannelMap.resize(isOutput ? maxAsioChannel : numBufferChannels);
	for (auto& c : m_ChannelMap)
		c = -1;

	if (isOutput)
	{
		WORD i = baseChannel;
		WORD srcChannel = 0;
		while (i < m_ChannelMap.size() && srcChannel < numRequestedChannels)
		{
			m_ChannelMap[i] = srcChannel % numBufferChannels;
			++srcChannel;
			++i;
		}

		if (altOutputBaseChannel != baseChannel)
		{
			i = altOutputBaseChannel;
			srcChannel = 0;
			while (i < m_ChannelMap.size() && srcChannel < numRequestedChannels)
			{
				// don't overwrite primary base channel
				if (m_ChannelMap[i] == -1)
					m_ChannelMap[i] = srcChannel % numBufferChannels;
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
				m_ChannelMap[i] = wantedAsioBuffer;
		}
	}
}

void RSAsioAudioClient::ResetResamplerState()
{
	m_ResamplePhase = 0.0;
	m_OutputFifoFrames = 0;
	m_PendingRenderNotify = false;
	for (auto& h : m_ResampleHistory)
	{
		h = { 0.0f, 0.0f, 0.0f, 0.0f };
	}
	if (!m_ResampleInputBuffer.empty())
	{
		std::fill(m_ResampleInputBuffer.begin(), m_ResampleInputBuffer.end(), 0.0f);
	}
	if (!m_ResampleOutputBuffer.empty())
	{
		std::fill(m_ResampleOutputBuffer.begin(), m_ResampleOutputBuffer.end(), 0.0f);
	}
}
