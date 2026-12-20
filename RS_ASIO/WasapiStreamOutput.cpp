#include "stdafx.h"

#include <cmath>
#include <cwctype>
#include <cstdint>
#include <limits>

#include <propsys.h>
#include <avrt.h>

#include "WasapiStreamOutput.h"
#include <new>
#include "ComBaseUnknown.h"
#include "Log.h"
#include "Utils.h"

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "propsys.lib")
#pragma comment(lib, "avrt.lib")

namespace
{
	// The callback owns only its wake event. All device work stays on the worker.
	class DefaultWatcher final : public ComBaseUnknown<IMMNotificationClient>
	{
	public:
		HANDLE changed = CreateEvent(nullptr, FALSE, FALSE, nullptr);
		~DefaultWatcher() { if (changed) CloseHandle(changed); }
		HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override
		{
			if (flow == eRender && role == eConsole) SetEvent(changed);
			return S_OK;
		}
		HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
		HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
		HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
		HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }
	};

	static std::wstring ToWide(const std::string& value)
	{
		if (value.empty())
			return std::wstring();

		const int required = MultiByteToWideChar(CP_ACP, 0, value.c_str(), -1, nullptr, 0);
		if (required <= 1)
			return std::wstring();

		std::wstring result((size_t)required, L'\0');
		if (MultiByteToWideChar(CP_ACP, 0, value.c_str(), -1, &result[0], required) == 0)
			return std::wstring();
		result.pop_back();
		return result;
	}

	static std::wstring ToLower(const std::wstring& value)
	{
		std::wstring result = value;
		std::transform(result.begin(), result.end(), result.begin(), [](wchar_t c) { return (wchar_t)std::towlower(c); });
		return result;
	}

	static bool GetFriendlyName(IMMDevice* device, std::wstring& name)
	{
		IPropertyStore* store = nullptr;
		HRESULT hr = device->OpenPropertyStore(STGM_READ, &store);
		if (FAILED(hr) || !store)
			return false;

		PROPVARIANT value;
		PropVariantInit(&value);
		hr = store->GetValue(PKEY_Device_FriendlyName, &value);
		if (SUCCEEDED(hr) && value.vt == VT_LPWSTR && value.pwszVal)
			name = value.pwszVal;

		PropVariantClear(&value);
		store->Release();
		return SUCCEEDED(hr) && !name.empty();
	}

	static IMMDevice* FindRenderDevice(IMMDeviceEnumerator* enumerator, const std::string& configuredName, const std::string& logLabel)
	{
		const std::wstring wanted = ToLower(ToWide(configuredName));
		if (wanted.empty() || wanted == L"default")
		{
			IMMDevice* device = nullptr;
			const HRESULT hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
			if (FAILED(hr))
				rslog::error_ts() << logLabel << ": could not get the default Windows render endpoint (0x" << std::hex << hr << ")" << std::endl;
			return device;
		}

		if (wanted.front() == L'{')
		{
			IMMDevice* exact = nullptr;
			if (SUCCEEDED(enumerator->GetDevice(ToWide(configuredName).c_str(), &exact))) return exact;
		}
		IMMDeviceCollection* collection = nullptr;
		HRESULT hr = enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &collection);
		if (FAILED(hr) || !collection)
		{
			rslog::error_ts() << logLabel << ": could not enumerate Windows render endpoints (0x" << std::hex << hr << ")" << std::endl;
			return nullptr;
		}

		UINT count = 0;
		collection->GetCount(&count);
		IMMDevice* result = nullptr;
		for (UINT i = 0; i < count; ++i)
		{
			IMMDevice* candidate = nullptr;
			if (SUCCEEDED(collection->Item(i, &candidate)) && candidate)
			{
				std::wstring friendlyName;
				if (GetFriendlyName(candidate, friendlyName))
				{
					const std::wstring lowered = ToLower(friendlyName);
					if (lowered == wanted || (!result && lowered.find(wanted) != std::wstring::npos))
					{
						if (result) result->Release();
						result = candidate;
						candidate = nullptr;
						if (lowered == wanted) break;
					}
				}
				if (candidate)
					candidate->Release();
			}
		}

		collection->Release();
		std::wstring selected;
		if (result && GetFriendlyName(result, selected))
			rslog::info_ts() << logLabel << ": selected Windows endpoint: " << ConvertWStrToStr(selected) << std::endl;
		if (!result)
			rslog::error_ts() << logLabel << ": no active render endpoint matched Device=" << configuredName << std::endl;
		return result;
	}

	static bool GetFormatProperties(const WAVEFORMATEX* format, bool& isFloat,
		WORD& containerBitsPerSample, WORD& validBitsPerSample)
	{
		if (!format || format->nChannels == 0 || format->nBlockAlign == 0 || format->nSamplesPerSec == 0)
			return false;

		isFloat = false;
		containerBitsPerSample = format->wBitsPerSample;
		validBitsPerSample = containerBitsPerSample;
		if (format->wFormatTag == WAVE_FORMAT_EXTENSIBLE)
		{
			if (format->cbSize < sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX))
				return false;
			const WAVEFORMATEXTENSIBLE* extensible = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(format);
			if (extensible->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT)
				isFloat = true;
			else if (extensible->SubFormat == KSDATAFORMAT_SUBTYPE_PCM)
			{
				validBitsPerSample = extensible->Samples.wValidBitsPerSample;
				if (validBitsPerSample == 0)
					validBitsPerSample = containerBitsPerSample;
			}
			else
				return false;
		}
		else if (format->wFormatTag == WAVE_FORMAT_IEEE_FLOAT)
		{
			isFloat = true;
		}
		else if (format->wFormatTag != WAVE_FORMAT_PCM)
		{
			return false;
		}

		if (isFloat)
			return (containerBitsPerSample == 32 || containerBitsPerSample == 64) &&
				validBitsPerSample == containerBitsPerSample;
		return (containerBitsPerSample == 8 || containerBitsPerSample == 16 ||
			containerBitsPerSample == 24 || containerBitsPerSample == 32) &&
			validBitsPerSample > 0 && validBitsPerSample <= containerBitsPerSample;
	}

	static bool EnableRawAudioMode(IAudioClient* audioClient, const std::string& logLabel)
	{
		IAudioClient2* audioClient2 = nullptr;
		HRESULT hr = audioClient->QueryInterface(__uuidof(IAudioClient2), (void**)&audioClient2);
		if (FAILED(hr) || !audioClient2)
		{
			rslog::info_ts() << logLabel << ": RAW audio mode is unavailable; using normal Windows audio processing" << std::endl;
			return false;
		}

		AudioClientProperties properties{};
		properties.cbSize = sizeof(properties);
		properties.bIsOffload = FALSE;
		properties.eCategory = AudioCategory_GameMedia;
		properties.Options = AUDCLNT_STREAMOPTIONS_RAW;
		hr = audioClient2->SetClientProperties(&properties);
		audioClient2->Release();
		if (FAILED(hr))
		{
			rslog::info_ts() << logLabel << ": endpoint rejected RAW audio mode (0x" << std::hex << hr
				<< "); using normal Windows audio processing" << std::endl;
			return false;
		}

		rslog::info_ts() << logLabel << ": RAW audio mode enabled; Windows audio effects may be bypassed" << std::endl;
		return true;
	}

	static uint32_t NextRandom(uint32_t& state)
	{
		// xorshift32; deterministic, allocation-free and used only on the WASAPI worker.
		state ^= state << 13;
		state ^= state >> 17;
		state ^= state << 5;
		return state;
	}

	static double TpdfDither(uint32_t& state)
	{
		const double a = (double)(NextRandom(state) >> 8) / 16777216.0;
		const double b = (double)(NextRandom(state) >> 8) / 16777216.0;
		return a - b;
	}

	static void WriteSample(BYTE* destination, float input, bool isFloat,
		WORD containerBitsPerSample, WORD validBitsPerSample,
		uint32_t& ditherState)
	{
		double sample = (double)input;
		if (!std::isfinite(sample))
		{
			sample = 0.0;
		}

		// Float endpoints retain headroom above +/-1.0. Integer PCM cannot, so
		// saturation is applied only at that boundary.
		if (isFloat)
		{
			if (containerBitsPerSample == 32)
			{
				const float value = (float)sample;
				memcpy(destination, &value, sizeof(value));
			}
			else
			{
				memcpy(destination, &sample, sizeof(sample));
			}
			return;
		}

		sample = (std::max)(-1.0, (std::min)(1.0, sample));
		const double dither = sample == 0.0 ? 0.0 : TpdfDither(ditherState);

		const int64_t negativeLimit = -(int64_t)(1ULL << (validBitsPerSample - 1));
		const int64_t positiveLimit = (int64_t)((1ULL << (validBitsPerSample - 1)) - 1);
		const double scale = (double)(-negativeLimit);
		const int64_t quantized = (int64_t)std::floor(sample * scale + dither + 0.5);
		const int64_t value = (std::max)(negativeLimit, (std::min)(positiveLimit, quantized));
		const unsigned alignment = containerBitsPerSample - validBitsPerSample;

		if (containerBitsPerSample == 8)
		{
			const uint64_t unsignedValue = (uint64_t)(value - negativeLimit) << alignment;
			destination[0] = (BYTE)unsignedValue;
			return;
		}

		const int64_t encoded = value * (int64_t)(1ULL << alignment);
		const uint64_t bits = (uint64_t)encoded;
		for (WORD byte = 0; byte < containerBitsPerSample / 8; ++byte)
			destination[byte] = (BYTE)(bits >> (byte * 8));
	}

}

WasapiStreamOutput::~WasapiStreamOutput()
{
	Stop();
}

bool WasapiStreamOutput::Initialize(const std::string& deviceName, DWORD sourceSampleRate,
	DWORD bufferMilliseconds, int volumePercent, DWORD maxCallbackFrames, DWORD periodMilliseconds,
	bool adaptiveLatency, bool rawMode, bool statistics, bool autoReconnect)
{
	if (sourceSampleRate == 0 || maxCallbackFrames == 0)
		return false;

	m_deviceName = deviceName;
	m_stats.reset(statistics && rslog::DebugEnabled() ? new (std::nothrow) Stats{} : nullptr);
	m_autoReconnect = autoReconnect;
	m_sourceSampleRate = sourceSampleRate;
	m_maxCallbackFrames = maxCallbackFrames;
	m_bufferMilliseconds = bufferMilliseconds == 0 ? 0 : (std::max<DWORD>)(5, (std::min<DWORD>)(500, bufferMilliseconds));
	m_periodMilliseconds = (std::min<DWORD>)(100, periodMilliseconds);
	m_volumePercent = (std::max)(0, (std::min)(200, volumePercent));
	m_adaptiveLatency = adaptiveLatency;
	m_rawMode = rawMode;

	// Size for the configured source prebuffer plus 50 ms of headroom, or
	// eight callback blocks, whichever is larger. This avoids retaining seconds
	// of stale audio after a render-thread stall.
	const uint64_t requestedCapacity = (uint64_t)sourceSampleRate *
		((m_bufferMilliseconds ? m_bufferMilliseconds : 20) + m_periodMilliseconds + 50) / 1000;
	const uint64_t callbackCapacity = (uint64_t)maxCallbackFrames * 8;
	const uint32_t capacity = (uint32_t)(std::min<uint64_t>((std::max)(requestedCapacity, callbackCapacity), 1u << 20));
	if (!m_ring.Initialize(capacity, !!m_stats))
	{
		rslog::error_ts() << m_logLabel << ": failed to allocate the audio queue" << std::endl;
		return false;
	}

	m_initialized = true;
	rslog::info_ts() << m_logLabel << ": initialized Windows Audio stream (source " << sourceSampleRate
		<< " Hz)" << std::endl;
	return true;
}

void WasapiStreamOutput::Start()
{
	if (!m_initialized || m_worker.joinable())
		return;

	m_ring.Reset();
	ResetResampler();
	m_queue = {};
	if (m_stats) *m_stats = {};
	m_inGap = false;
	m_ditherState = 0x9e3779b9u;
	m_stopEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	m_ready = CreateEvent(nullptr, FALSE, FALSE, nullptr);
	if (!m_stopEvent || !m_ready)
	{
		rslog::error_ts() << m_logLabel << ": failed to create stop event (" << GetLastError() << ")" << std::endl;
		Stop();
		return;
	}

	try
	{
		m_worker = std::thread(&WasapiStreamOutput::WorkerThread, this);
	}
	catch (...)
	{
		Stop();
		rslog::error_ts() << m_logLabel << ": failed to create WASAPI worker thread" << std::endl;
	}
}

void WasapiStreamOutput::Stop()
{
	if (m_stopEvent)
		SetEvent(m_stopEvent);
	if (m_worker.joinable())
		m_worker.join();
	m_prime.store(0);
	if (m_ready) CloseHandle(m_ready);
	m_ready = nullptr;
	if (m_stopEvent)
	{
		CloseHandle(m_stopEvent);
		m_stopEvent = nullptr;
	}
	m_ring.Reset();
	ResetResampler();
}

void WasapiStreamOutput::PushFloatInterleaved(const float* interleavedData, DWORD frames, WORD channels)
{
	if (!m_ready || !interleavedData || frames == 0 || channels == 0)
		return;
	m_ring.WriteStereo(interleavedData, frames, channels);
	const auto threshold = m_prime.load(std::memory_order_acquire);
	if (threshold && m_ring.GetAvailableFrames() >= threshold) SetEvent(m_ready);
}

void WasapiStreamOutput::ResetResampler(bool discontinuity)
{
	m_firWindow.fill(0.0f);
	m_firFramesLoaded = PolyphaseResampler::TapCount / 2;
	m_firWindowStart = 0;
	m_usingDirectPath = m_outputSampleRate != 0 && m_sourceSampleRate == m_outputSampleRate;
	m_resamplePhase = 0.0;
	m_resampleStep = m_nominalResampleStep;
	if (!discontinuity)
	{
		m_clock = {};
		m_lastOutput[0] = m_lastOutput[1] = 0.f;
	}
	else m_clock.filtered = 0;
	m_anchor[0] = m_lastOutput[0];
	m_anchor[1] = m_lastOutput[1];
	m_fadeGain = 0.f;
}

void WasapiStreamOutput::StoreResamplerFrame(size_t frameIndex, float left, float right)
{
	const size_t offset = frameIndex * 2;
	m_firWindow[offset] = m_firWindow[offset + PolyphaseResampler::TapCount * 2] = left;
	m_firWindow[offset + 1] = m_firWindow[offset + PolyphaseResampler::TapCount * 2 + 1] = right;
}

float WasapiStreamOutput::SanitizeSourceSample(float sample)
{
	if (!std::isfinite(sample))
	{
		return 0.0f;
	}
	return sample;
}

bool WasapiStreamOutput::EnsureResamplerWindow()
{
	while (m_firFramesLoaded < PolyphaseResampler::TapCount)
	{
		float left = 0.0f;
		float right = 0.0f;
		if (!m_ring.ReadNext(left, right))
			return false;
		const size_t frameIndex = (m_firWindowStart + m_firFramesLoaded) % PolyphaseResampler::TapCount;
		StoreResamplerFrame(frameIndex, SanitizeSourceSample(left), SanitizeSourceSample(right));
		++m_firFramesLoaded;
	}
	return true;
}

uint32_t WasapiStreamOutput::HeldFrames() const
{
	// Exclude history and the integer part of the next pending source advance.
	const uint32_t future = uint32_t(m_firFramesLoaded) - PolyphaseResampler::TapCount / 2;
	return future - (std::min)(future, uint32_t(m_resamplePhase));
}

void WasapiStreamOutput::UpdateResampleStep(UINT32 rendered)
{
	const double dt = (std::min)(0.1, double(rendered) / m_outputSampleRate);
	const uint32_t queued = m_ring.GetAvailableFrames() + HeldFrames();
	const DWORD now = GetTickCount();
	m_queue.Adjust(now, m_blockGap, m_newGap, m_low);
	if (m_stats) m_stats->active->Observe(queued, m_sourceSampleRate);
	const double error = (double(queued) - m_queue.reserve) / m_sourceSampleRate;
	if (!m_blockGap) m_clock.Update(error, dt, now - m_queue.lastChange >= 6000);
	m_resampleStep = m_nominalResampleStep * (1.0 + m_clock.correction);
}

bool WasapiStreamOutput::GetResampledFrame(float& left, float& right)
{
	left = 0.0f;
	right = 0.0f;

	// Exact-rate fast path: do not interpolate or wait for future samples when
	// nominal rates match and clock correction is below 5 ppm. Preserve the
	// recent source history so switching to FIR correction remains continuous.
	if (m_usingDirectPath && std::fabs(m_resampleStep - 1.0) <= 0.000005)
	{
		if (!m_ring.ReadNext(left, right))
			return false;
		left = SanitizeSourceSample(left);
		right = SanitizeSourceSample(right);
		const size_t frameIndex = (m_firWindowStart + m_firFramesLoaded) % PolyphaseResampler::TapCount;
		StoreResamplerFrame(frameIndex, left, right);
		m_firWindowStart = (m_firWindowStart + 1) % PolyphaseResampler::TapCount;
		return true;
	}

	m_usingDirectPath = false;
	if (!EnsureResamplerWindow())
		return false;

	// Advance the FIR window only when the next source frame is available. If an
	// underrun occurs, preserve phase/history and resume from the next valid frame.
	while (m_resamplePhase >= 1.0)
	{
		float nextLeft = 0.0f;
		float nextRight = 0.0f;
		if (!m_ring.ReadNext(nextLeft, nextRight))
			return false;

		m_firWindowStart = (m_firWindowStart + 1) % PolyphaseResampler::TapCount;
		const size_t frameIndex = (m_firWindowStart + PolyphaseResampler::TapCount - 1) % PolyphaseResampler::TapCount;
		StoreResamplerFrame(frameIndex, SanitizeSourceSample(nextLeft), SanitizeSourceSample(nextRight));
		m_resamplePhase -= 1.0;
	}

	m_resampler.Process(m_firWindow.data() + m_firWindowStart * 2, m_resamplePhase, left, right);
	m_resamplePhase += m_resampleStep;
	return true;
}

void WasapiStreamOutput::RenderFrames(BYTE* output, UINT32 frames, const WAVEFORMATEX* format)
{
	const bool isFloat = m_float;
	const WORD containerBitsPerSample = m_bits, validBitsPerSample = m_validBits;
	m_blockGap = m_newGap = false;
	if (m_stats) m_stats->active = GetTickCount() - m_queue.started < 45000 ? &m_stats->startup : &m_stats->play;
	const WORD channels = format->nChannels;
	const WORD bytesPerSample = containerBitsPerSample / 8;
	const float volume = (float)m_volumePercent / 100.0f;
	const float fadeStep = 1.0f / (float)(std::max<uint32_t>)(1, m_outputSampleRate * 2 / 1000); // 2 ms
	if (channels > 2 || format->nBlockAlign != channels * bytesPerSample)
		memset(output, containerBitsPerSample == 8 ? 128 : 0, (size_t)frames * format->nBlockAlign);
	m_ring.BeginRead();
	for (UINT32 frame = 0; frame < frames; ++frame)
	{
		float left = 0.0f;
		float right = 0.0f;
		const bool hasAudio = GetResampledFrame(left, right);
		if (!hasAudio)
		{
			m_blockGap = true;
			m_newGap |= !m_inGap;
			if (m_stats) { m_stats->active->gaps += !m_inGap; ++m_stats->active->missing; }
			if (!m_inGap)
			{
				m_anchor[0] = m_lastOutput[0];
				m_anchor[1] = m_lastOutput[1];
				m_fadeGain = 1.f;
			}
			m_inGap = true;
			m_fadeGain = (std::max)(0.f, m_fadeGain - fadeStep);
			left = m_anchor[0] * m_fadeGain;
			right = m_anchor[1] * m_fadeGain;
		}
		else
		{
			if (m_inGap)
			{
				m_anchor[0] = m_lastOutput[0];
				m_anchor[1] = m_lastOutput[1];
				m_fadeGain = 0.f;
				m_inGap = false;
			}
			left *= volume;
			right *= volume;
			if (m_fadeGain < 1.f)
			{
				m_fadeGain = (std::min)(1.f, m_fadeGain + fadeStep);
				left = m_anchor[0] + (left - m_anchor[0]) * m_fadeGain;
				right = m_anchor[1] + (right - m_anchor[1]) * m_fadeGain;
			}
		}
		m_lastOutput[0] = left;
		m_lastOutput[1] = right;

		BYTE* frameData = output + (size_t)frame * format->nBlockAlign;
		if (channels == 1)
		{
			WriteSample(frameData, (left + right) * 0.5f, isFloat,
				containerBitsPerSample, validBitsPerSample,
				m_ditherState);
		}
		else
		{
			WriteSample(frameData, left, isFloat, containerBitsPerSample, validBitsPerSample,
				m_ditherState);
			WriteSample(frameData + bytesPerSample, right, isFloat, containerBitsPerSample, validBitsPerSample,
				m_ditherState);
		}
	}
	m_ring.EndRead();
}

void WasapiStreamOutput::Stats::Segment::Observe(uint32_t frames, uint32_t rate)
{
	minimum = (std::min)(minimum, frames);
	maximum = (std::max)(maximum, frames);
	sum += frames;
	++blocks;
	++bins[(size_t)(std::min<uint64_t>)(bins.size() - 1, (uint64_t(frames) * 10000 + rate / 2) / rate)];
}

double WasapiStreamOutput::Stats::Segment::Percentile(unsigned percent) const
{
	uint64_t count = 0;
	for (size_t i = 0; i < bins.size(); ++i)
		if ((count += bins[i]) * 100 >= blocks * percent) return i / 10.0;
	return 0;
}

void WasapiStreamOutput::Discard(uint32_t frames)
{
	const auto count = m_ring.DiscardFrames(frames);
	if (m_stats) m_stats->discarded += count;
}

void WasapiStreamOutput::WorkerThread()
{
	DWORD delay = 250;
	do
	{
		const auto start = GetTickCount();
		RunEndpoint();
		if (!m_autoReconnect || WaitForSingleObject(m_stopEvent, delay) != WAIT_TIMEOUT)
			break;
		delay = GetTickCount() - start > 10000 ? 250 : (std::min<DWORD>)(4000, delay * 2);
		if (m_stats) ++m_stats->retries;
		Discard(m_ring.GetAvailableFrames());
		m_inGap = false;
	} while (true);

	if (!m_stats) return;
	const double ms = 1000.0 / m_sourceSampleRate;
	for (const auto* s : { &m_stats->startup, &m_stats->play })
	{
		if (!s->blocks) continue;
		rslog::info_ts() << std::dec << m_logLabel << (s == &m_stats->startup ? " startup" : " playback")
			<< ": reserve min/avg/max " << s->minimum * ms << "/" << s->sum * ms / s->blocks
			<< "/" << s->maximum * ms << " ms, p95/p99 (cap 50 ms) " << s->Percentile(95)
			<< "/" << s->Percentile(99) << " ms, underrun events/frames " << s->gaps << "/" << s->missing << std::endl;
	}
	rslog::info_ts() << std::dec << m_logLabel << ": target " << (m_queue.period + m_queue.reserve) * ms
		<< " ms, correction " << m_clock.correction * 1e6 << " ppm, dropped " << m_ring.GetDroppedFrames()
		<< ", discarded " << m_stats->discarded << ", retries " << m_stats->retries << std::endl;
}

void WasapiStreamOutput::RunEndpoint()
{
	const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	const bool mustUninitializeCom = SUCCEEDED(comHr);
	if (FAILED(comHr) && comHr != RPC_E_CHANGED_MODE)
	{
		rslog::error_ts() << m_logLabel << ": CoInitializeEx failed (0x" << std::hex << comHr << ")" << std::endl;
		return;
	}

	DWORD mmcssTaskIndex = 0;
	HANDLE mmcssHandle = AvSetMmThreadCharacteristicsW(L"Pro Audio", &mmcssTaskIndex);
	if (mmcssHandle)
	{
		if (AvSetMmThreadPriority(mmcssHandle, AVRT_PRIORITY_HIGH))
			rslog::info_ts() << m_logLabel << ": WASAPI worker registered with MMCSS Pro Audio" << std::endl;
		else
			rslog::info_ts() << m_logLabel << ": MMCSS Pro Audio registration succeeded; using default MMCSS task priority" << std::endl;
	}
	else
	{
		rslog::info_ts() << m_logLabel << ": MMCSS registration unavailable; continuing with normal thread scheduling" << std::endl;
	}

	DefaultWatcher* watcher = nullptr;
	IMMDeviceEnumerator* enumerator = nullptr;
	IMMDevice* device = nullptr;
	IAudioClient* audioClient = nullptr;
	IAudioClient3* audioClient3 = nullptr;
	IAudioRenderClient* renderClient = nullptr;
	WAVEFORMATEX* mixFormat = nullptr;
	HANDLE audioEvent = nullptr;
	UINT32 bufferFrames = 0;
	UINT32 defaultPeriodFrames = 0;
	UINT32 fundamentalPeriodFrames = 0;
	UINT32 minPeriodFrames = 0;
	UINT32 maxPeriodFrames = 0;
	UINT32 selectedPeriodFrames = 0;
	HRESULT periodHr = E_NOINTERFACE;

	HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
		__uuidof(IMMDeviceEnumerator), (void**)&enumerator);
	if (SUCCEEDED(hr) && enumerator)
	{
		if (m_autoReconnect && (m_deviceName.empty() || _stricmp(m_deviceName.c_str(), "default") == 0))
		{
			watcher = new (std::nothrow) DefaultWatcher();
			if (watcher && (!watcher->changed || FAILED(enumerator->RegisterEndpointNotificationCallback(watcher))))
			{
				watcher->Release();
				watcher = nullptr;
			}
		}
		device = FindRenderDevice(enumerator, m_deviceName, m_logLabel);
	}
	if (!device)
		goto cleanup;

	hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&audioClient);
	if (FAILED(hr) || !audioClient)
	{
		rslog::error_ts() << m_logLabel << ": failed to activate IAudioClient (0x" << std::hex << hr << ")" << std::endl;
		goto cleanup;
	}

	hr = audioClient->GetMixFormat(&mixFormat);
	if (FAILED(hr) || !mixFormat)
	{
		rslog::error_ts() << m_logLabel << ": GetMixFormat failed (0x" << std::hex << hr << ")" << std::endl;
		goto cleanup;
	}

	{
		if (!GetFormatProperties(mixFormat, m_float, m_bits, m_validBits) ||
			mixFormat->nBlockAlign < mixFormat->nChannels * (m_bits / 8))
		{
			rslog::error_ts() << m_logLabel << ": endpoint mix format is not supported by the stream renderer" << std::endl;
			goto cleanup;
		}
	}
	if (m_rawMode)
		EnableRawAudioMode(audioClient, m_logLabel);

	audioEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
	if (!audioEvent)
	{
		rslog::error_ts() << m_logLabel << ": failed to create render event (" << GetLastError() << ")" << std::endl;
		goto cleanup;
	}

	// In shared-mode event-driven buffering, both duration parameters must be zero.
	// Prefer IAudioClient3 so we can request a bounded low-latency period.
	// Fall back to legacy shared-mode initialization on older/limited endpoints.
	periodHr = audioClient->QueryInterface(__uuidof(IAudioClient3), (void**)&audioClient3);
	if (SUCCEEDED(periodHr) && audioClient3)
		periodHr = audioClient3->GetSharedModeEnginePeriod(mixFormat, &defaultPeriodFrames,
			&fundamentalPeriodFrames, &minPeriodFrames, &maxPeriodFrames);

	if (SUCCEEDED(periodHr) && audioClient3 && fundamentalPeriodFrames > 0 && minPeriodFrames > 0 &&
		maxPeriodFrames >= minPeriodFrames)
	{
		UINT32 requestedPeriodFrames = minPeriodFrames;
		if (m_periodMilliseconds > 0)
		{
			const uint64_t requested = ((uint64_t)mixFormat->nSamplesPerSec * m_periodMilliseconds + 999) / 1000;
			requestedPeriodFrames = (UINT32)(requested > (std::numeric_limits<UINT32>::max)()
				? (std::numeric_limits<UINT32>::max)() : requested);
		}
		requestedPeriodFrames = (std::max)(requestedPeriodFrames, minPeriodFrames);
		uint64_t alignedPeriod = ((uint64_t)requestedPeriodFrames + fundamentalPeriodFrames - 1) /
			fundamentalPeriodFrames * fundamentalPeriodFrames;
		if (alignedPeriod > maxPeriodFrames)
			alignedPeriod = ((uint64_t)maxPeriodFrames / fundamentalPeriodFrames) * fundamentalPeriodFrames;

		if (alignedPeriod < minPeriodFrames || alignedPeriod > maxPeriodFrames)
		{
			hr = E_INVALIDARG;
			rslog::info_ts() << m_logLabel << ": endpoint returned an unusable IAudioClient3 period range; retrying standard shared mode" << std::endl;
		}
		else
		{
			selectedPeriodFrames = (UINT32)alignedPeriod;
			hr = audioClient3->InitializeSharedAudioStream(AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
				selectedPeriodFrames, mixFormat, nullptr);
			if (SUCCEEDED(hr))
			{
				rslog::info_ts() << m_logLabel << ": IAudioClient3 period " << selectedPeriodFrames << " frames ("
					<< (1000.0 * selectedPeriodFrames / mixFormat->nSamplesPerSec) << " ms), min "
					<< minPeriodFrames << " frames, default " << defaultPeriodFrames << " frames" << std::endl;
			}
			else
			{
				rslog::info_ts() << m_logLabel << ": low-latency IAudioClient3 initialization failed (0x" << std::hex
					<< hr << "); retrying standard shared mode" << std::endl;
			}
		}
	}
	else
	{
		rslog::info_ts() << m_logLabel << ": IAudioClient3 period query unavailable; using standard shared mode" << std::endl;
		hr = E_NOINTERFACE;
	}

	if (FAILED(hr))
	{
		if (audioClient3)
		{
			audioClient3->Release();
			audioClient3 = nullptr;
		}
		audioClient->Release();
		audioClient = nullptr;
		hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&audioClient);
		if (FAILED(hr) || !audioClient)
		{
			rslog::error_ts() << m_logLabel << ": failed to reactivate IAudioClient for fallback (0x" << std::hex << hr << ")" << std::endl;
			goto cleanup;
		}
		REFERENCE_TIME period = 0;
		selectedPeriodFrames = SUCCEEDED(audioClient->GetDevicePeriod(&period, nullptr)) && period > 0 && period < 10000000
			? (UINT32)((period * mixFormat->nSamplesPerSec + 5000000) / 10000000) : 0;
		hr = audioClient->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
			0, 0, mixFormat, nullptr);
		if (FAILED(hr))
		{
			rslog::error_ts() << m_logLabel << ": standard WASAPI Initialize failed (0x" << std::hex << hr << ")" << std::endl;
			goto cleanup;
		}
	}

	hr = audioClient->SetEventHandle(audioEvent);
	if (FAILED(hr))
	{
		rslog::error_ts() << m_logLabel << ": SetEventHandle failed (0x" << std::hex << hr << ")" << std::endl;
		goto cleanup;
	}

	hr = audioClient->GetBufferSize(&bufferFrames);
	if (FAILED(hr) || bufferFrames == 0)
	{
		rslog::error_ts() << m_logLabel << ": GetBufferSize failed (0x" << std::hex << hr << ")" << std::endl;
		goto cleanup;
	}

	hr = audioClient->GetService(__uuidof(IAudioRenderClient), (void**)&renderClient);
	if (FAILED(hr) || !renderClient)
	{
		rslog::error_ts() << m_logLabel << ": GetService(IAudioRenderClient) failed (0x" << std::hex << hr << ")" << std::endl;
		goto cleanup;
	}

	m_outputSampleRate = mixFormat->nSamplesPerSec;
	m_nominalResampleStep = (double)m_sourceSampleRate / (double)m_outputSampleRate;
	m_resampler.Initialize(m_nominalResampleStep);
	ResetResampler();

	// Prime the full endpoint once. Only the post-render reserve remains in software.
	{
		const auto toSource = [&](UINT32 n) { return (uint32_t)std::ceil(n * m_nominalResampleStep); };
		const uint32_t configured = (uint32_t)(((uint64_t)m_sourceSampleRate * m_bufferMilliseconds + 999) / 1000);
		const auto capacity = m_ring.GetCapacityFrames();
		m_queue.Configure(m_sourceSampleRate, m_maxCallbackFrames,
			toSource(selectedPeriodFrames ? selectedPeriodFrames : bufferFrames), configured,
			PolyphaseResampler::TapCount / 2 + 1, capacity, m_adaptiveLatency, GetTickCount());
		rslog::info_ts() << std::dec << m_logLabel << ": " << (m_adaptiveLatency ? "adaptive" : "fixed")
			<< " target " << 1000.0 * (m_queue.period + m_queue.reserve) / m_sourceSampleRate
			<< " ms, reserve " << 1000.0 * m_queue.reserve / m_sourceSampleRate
			<< " ms, " << (configured ? "manual" : "auto") << " range "
			<< 1000.0 * (m_queue.period + (m_adaptiveLatency ? m_queue.floor : m_queue.reserve)) / m_sourceSampleRate
			<< ".." << 1000.0 * (m_queue.period + m_queue.ceiling) / m_sourceSampleRate << " ms" << std::endl;
		const auto startupQueueFrames = (std::min)(capacity, toSource(bufferFrames) + m_queue.reserve);
		HANDLE events[] = { m_stopEvent, m_ready };
		ResetEvent(m_ready);
		m_prime.store(startupQueueFrames, std::memory_order_release);
		if (m_ring.GetAvailableFrames() < startupQueueFrames)
		{
			const DWORD result = WaitForMultipleObjects(2, events, FALSE, (std::max<DWORD>)(500, m_bufferMilliseconds + 250));
			if (result == WAIT_OBJECT_0 || result == WAIT_FAILED) goto cleanup;
		}
		m_prime.store(0);
	}

	// Fill the initial WASAPI buffer before Start. This avoids an initial silent
	// engine period and moves the first render operation out of the start path.
	{
		BYTE* initialData = nullptr;
		hr = renderClient->GetBuffer(bufferFrames, &initialData);
		if (FAILED(hr) || !initialData)
		{
			rslog::error_ts() << m_logLabel << ": initial render GetBuffer failed (0x" << std::hex << hr << ")" << std::endl;
			goto cleanup;
		}
		const auto queued = m_ring.GetAvailableFrames();
		const uint32_t startup = (uint32_t)std::ceil(bufferFrames * m_nominalResampleStep) + m_queue.reserve;
		if (queued > startup)
			Discard(queued - startup);
		// Prime the endpoint at the nominal rate. Do not feed the startup queue
		// transient into the drift controller before steady-state playback.
		RenderFrames(initialData, bufferFrames, mixFormat);
		hr = renderClient->ReleaseBuffer(bufferFrames, 0);
		if (FAILED(hr))
		{
			rslog::error_ts() << m_logLabel << ": initial render ReleaseBuffer failed (0x" << std::hex << hr << ")" << std::endl;
			goto cleanup;
		}
	}

	hr = audioClient->Start();
	if (FAILED(hr))
	{
		rslog::error_ts() << m_logLabel << ": IAudioClient::Start failed (0x" << std::hex << hr << ")" << std::endl;
		goto cleanup;
	}

	rslog::info_ts() << m_logLabel << ": WASAPI output started at " << mixFormat->nSamplesPerSec
		<< " Hz, " << mixFormat->nChannels << " channels" << std::endl;

	{
		HANDLE waitHandles[] = { m_stopEvent, audioEvent, watcher ? watcher->changed : nullptr };
		while (true)
		{
			const DWORD waitResult = WaitForMultipleObjects(watcher ? 3 : 2, waitHandles, FALSE, 2000);
			if (waitResult == WAIT_OBJECT_0 + 2) break;
			if (waitResult == WAIT_OBJECT_0)
				break;
			if (waitResult == WAIT_TIMEOUT)
			{
				if (!m_autoReconnect) continue;
				break;
			}
			if (waitResult != WAIT_OBJECT_0 + 1)
			{
				rslog::error_ts() << m_logLabel << ": render wait failed (" << GetLastError() << ")" << std::endl;
				break;
			}

			UINT32 paddingFrames = 0;
			hr = audioClient->GetCurrentPadding(&paddingFrames);
			if (FAILED(hr))
			{
				rslog::error_ts() << m_logLabel << ": GetCurrentPadding failed (0x" << std::hex << hr << ")" << std::endl;
				break;
			}

			if (paddingFrames >= bufferFrames) continue;
			const UINT32 availableFrames = bufferFrames - paddingFrames;
			const auto demand = (uint32_t)std::ceil(availableFrames * m_nominalResampleStep);
			const auto ready = m_ring.GetAvailableFrames();
			m_low = ready + HeldFrames() <= demand + PolyphaseResampler::TapCount / 2;
			const auto excess = m_queue.Excess(ready, demand);
			if (excess)
			{
				Discard(excess);
				ResetResampler(true);
			}

			BYTE* outputData = nullptr;
			hr = renderClient->GetBuffer(availableFrames, &outputData);
			if (FAILED(hr) || !outputData)
			{
				rslog::error_ts() << m_logLabel << ": render GetBuffer failed (0x" << std::hex << hr << ")" << std::endl;
				break;
			}

			RenderFrames(outputData, availableFrames, mixFormat);
			hr = renderClient->ReleaseBuffer(availableFrames, 0);
			if (FAILED(hr))
			{
				rslog::error_ts() << m_logLabel << ": render ReleaseBuffer failed (0x" << std::hex << hr << ")" << std::endl;
				break;
			}

			UpdateResampleStep(availableFrames);
		}
	}

cleanup:
	m_prime.store(0);
	if (audioClient)
		audioClient->Stop();
	if (renderClient)
		renderClient->Release();
	if (audioClient3)
		audioClient3->Release();
	if (audioEvent)
		CloseHandle(audioEvent);
	if (mixFormat)
		CoTaskMemFree(mixFormat);
	if (audioClient)
		audioClient->Release();
	if (device)
		device->Release();
	if (watcher)
	{
		enumerator->UnregisterEndpointNotificationCallback(watcher);
		watcher->Release();
	}
	if (enumerator)
		enumerator->Release();
	if (mmcssHandle)
		AvRevertMmThreadCharacteristics(mmcssHandle);
	if (mustUninitializeCom)
		CoUninitialize();
}
