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

#include "StreamEndpoint.h"
#include "StreamFormat.h"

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
		RS_ERROR << m_logLabel << ": failed to allocate the audio queue" << std::endl;
		return false;
	}

	m_initialized = true;
	RS_INFO << m_logLabel << ": initialized Windows Audio stream (source " << sourceSampleRate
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
	m_sessionStart=GetTickCount();
    m_overflow.store(false);
    if (m_stats) { *m_stats = {}; m_stats->render.Init(); m_stats->wake.Init(); }
	m_inGap = false;
	m_ditherState = 0x9e3779b9u;
	m_stopEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	m_ready = CreateEvent(nullptr, FALSE, FALSE, nullptr);
	if (!m_stopEvent || !m_ready)
	{
		RS_ERROR << m_logLabel << ": failed to create stop event (" << GetLastError() << ")" << std::endl;
		Stop();
		return;
	}

	try
	{
		m_accept.store(true);
		m_worker = std::thread(&WasapiStreamOutput::WorkerThread, this);
	}
	catch (...)
	{
		Stop();
		RS_ERROR << m_logLabel << ": failed to create WASAPI worker thread" << std::endl;
	}
}

void WasapiStreamOutput::Stop()
{
	m_accept.store(false);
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
	if (!m_accept.load(std::memory_order_relaxed) || !m_ready || !interleavedData || frames == 0 || channels == 0)
		return;
	if (!m_ring.WriteStereo(interleavedData,frames,channels)) {
        m_overflow.store(true, std::memory_order_release);
        return;
    }
	const auto threshold = m_prime.load(std::memory_order_acquire);
	if (threshold && m_ring.GetAvailableFrames() >= threshold) SetEvent(m_ready);
}

void WasapiStreamOutput::ResetResampler(bool discontinuity)
{
	if (m_resampler.IsInitialized()) m_taps = m_resampler.Taps();
    m_firWindow.fill(0.0f);
	m_firFramesLoaded = m_taps / 2;
	m_firWindowStart = m_lockedBlocks = 0;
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
	m_firWindow[offset] = m_firWindow[offset + m_taps * 2] = left;
	m_firWindow[offset + 1] = m_firWindow[offset + m_taps * 2 + 1] = right;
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
	while (m_firFramesLoaded < m_taps)
	{
		float left = 0.0f;
		float right = 0.0f;
		if (!m_ring.ReadNext(left, right))
			return false;
		const size_t frameIndex = (m_firWindowStart + m_firFramesLoaded) % m_taps;
		StoreResamplerFrame(frameIndex, SanitizeSourceSample(left), SanitizeSourceSample(right));
		++m_firFramesLoaded;
	}
	return true;
}

uint32_t WasapiStreamOutput::HeldFrames() const
{
	// Exclude history and the integer part of the next pending source advance.
	const uint32_t future = uint32_t(m_firFramesLoaded) - m_taps / 2;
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
	if (!m_blockGap && !m_trimmed) m_clock.Update(error, dt, now - m_queue.lastChange >= 6000);
	m_trimmed = false;
    m_resampleStep = m_nominalResampleStep * (1.0 + m_clock.correction);
    // Re-enter direct mode only at an integer phase, after a sustained lock.
    if (m_usingDirectPath || m_blockGap || m_nominalResampleStep!=1 ||
        std::fabs(m_clock.correction)>1e-6) m_lockedBlocks=0;
    else if (++m_lockedBlocks>=32 && std::fabs(m_resamplePhase-1)<1e-6 && m_firFramesLoaded==m_taps) {
        m_usingDirectPath=true;
        m_resamplePhase=0;
        if (++m_firWindowStart==m_taps) m_firWindowStart=0;
        --m_firFramesLoaded;
    }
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
		if (m_firFramesLoaded > m_taps/2) {
            const size_t p=2*(m_firWindowStart + m_taps/2);
            left=m_firWindow[p]; right=m_firWindow[p+1];
            --m_firFramesLoaded;
            if (++m_firWindowStart==m_taps) m_firWindowStart=0;
            return true;
        }
        if (!m_ring.ReadNext(left, right)) return false;
        left = SanitizeSourceSample(left);
		right = SanitizeSourceSample(right);
		const size_t frameIndex = (m_firWindowStart + m_firFramesLoaded) % m_taps;
		StoreResamplerFrame(frameIndex, left, right);
		if (++m_firWindowStart==m_taps) m_firWindowStart=0;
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

		if (++m_firWindowStart==m_taps) m_firWindowStart=0;
		const size_t frameIndex = m_firWindowStart ? m_firWindowStart-1 : m_taps-1;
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
	if (m_stats) m_stats->active = GetTickCount() - m_sessionStart < 45000 ? &m_stats->startup : &m_stats->play;
	const WORD channels = format->nChannels;
	const WORD bytesPerSample = containerBitsPerSample / 8;
	const float volume = (float)m_volumePercent / 100.0f;
	const float fadeStep = 1.0f / (float)(std::max<uint32_t>)(1, m_outputSampleRate * 2 / 1000); // 2 ms
	if (channels > 2 || format->nBlockAlign != channels * bytesPerSample)
		memset(output, containerBitsPerSample == 8 ? 128 : 0, (size_t)frames * format->nBlockAlign);
	m_ring.BeginRead();
	UINT32 frame = 0;
    const bool stereo32 = channels==2 && isFloat && containerBitsPerSample==32 && format->nBlockAlign==8;
    // Batch copies keep just the most recent half-window for a future FIR transition.
    if (stereo32 && volume==1 && m_fadeGain==1 && !m_inGap && m_usingDirectPath &&
        m_firFramesLoaded==m_taps/2 && std::fabs(m_resampleStep-1)<=.000005) {
        auto dst = reinterpret_cast<float*>(output);
        while (frame < frames) {
            uint32_t n=frames-frame;
            const float* in=m_ring.ReadSpan(n);
            if (!n) break;
            uint32_t i=0;
            for (;i+4<=2*n;i+=4) {
                const auto x=_mm_loadu_si128((const __m128i*)(in+i));
                const auto ok=_mm_cmpgt_epi32(_mm_set1_epi32(0x7f800000), _mm_and_si128(x,_mm_set1_epi32(0x7fffffff)));
                _mm_storeu_si128((__m128i*)(dst+2*frame+i),_mm_and_si128(x,ok));
            }
            for (;i<2*n;++i) dst[2*frame+i]=SanitizeSourceSample(in[i]);
            frame+=n;
        }
        if (frame) {
            for (UINT32 i=frame-(std::min)(frame,m_taps/2);i<frame;++i) {
                StoreResamplerFrame((m_firWindowStart+m_taps/2)%m_taps, dst[2*i],dst[2*i+1]);
                if (++m_firWindowStart==m_taps) m_firWindowStart=0;
            }
            m_lastOutput[0]=dst[2*frame-2]; m_lastOutput[1]=dst[2*frame-1];
        }
    }
    for (; frame < frames; ++frame)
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
		if (stereo32) {
            const float samples[2]={SanitizeSourceSample(left),SanitizeSourceSample(right)};
            memcpy(frameData,samples,sizeof(samples));
        }
        else if (channels == 1)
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
    if (m_stats) (m_usingDirectPath ? m_stats->direct : m_stats->filtered) += frames;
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
		m_changed=false;
        RunEndpoint();
        if (!m_autoReconnect || WaitForSingleObject(m_stopEvent, m_changed ? 0 : delay) != WAIT_TIMEOUT)
			break;
		delay = m_changed || GetTickCount() - start > 10000 ? 250 : (std::min<DWORD>)(4000, delay * 2);
		const auto backlog=m_ring.GetAvailableFrames();
        if (m_stats) {
            ++m_stats->retries;
            m_stats->reconnectLoss += backlog+HeldFrames();
            m_stats->discarded += HeldFrames();
            m_stats->lastWake=0;
        }
        Discard(backlog);
        ResetResampler();
        m_inGap = false;
	} while (true);

	m_accept.store(false);
    if (!m_stats) return;
    auto& stats = *m_stats;
    if (stats.paddingCount)
        RS_INFO << m_logLabel << ": padding before min / after average,max (frames) "
            << stats.minPadding << "/" << double(stats.paddingSum)/stats.paddingCount << "/" << stats.maxPadding
            << ", direct/FIR frames " << stats.direct << "/" << stats.filtered
            << ", render avg/max us " << stats.render.ticks*stats.render.us/stats.paddingCount << "/"
            << stats.render.longest*stats.render.us << ", longest wake interval us " << stats.wake.longest*stats.wake.us
            << ", discarded prime/reconnect " << stats.primeLoss << "/" << stats.reconnectLoss << std::endl;
    const double ms = 1000.0 / m_sourceSampleRate;
	for (const auto* s : { &m_stats->startup, &m_stats->play })
	{
		if (!s->blocks) continue;
		RS_INFO << std::dec << m_logLabel << (s == &m_stats->startup ? " startup" : " playback")
			<< ": reserve min/avg/max " << s->minimum * ms << "/" << s->sum * ms / s->blocks
			<< "/" << s->maximum * ms << " ms, p95/p99 (cap 50 ms) " << s->Percentile(95)
			<< "/" << s->Percentile(99) << " ms, underrun events/frames " << s->gaps << "/" << s->missing << std::endl;
	}
	RS_INFO << std::dec << m_logLabel << ": target " << (m_queue.period + m_queue.reserve) * ms
		<< " ms, correction " << m_clock.correction * 1e6 << " ppm, dropped " << m_ring.GetDroppedFrames()
		<< ", discarded " << m_stats->discarded << ", retries " << m_stats->retries << std::endl;
}

void WasapiStreamOutput::RunEndpoint()
{
	const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	const bool mustUninitializeCom = SUCCEEDED(comHr);
	if (FAILED(comHr) && comHr != RPC_E_CHANGED_MODE)
	{
		RS_ERROR << m_logLabel << ": CoInitializeEx failed (0x" << std::hex << comHr << ")" << std::endl;
		return;
	}

	DWORD mmcssTaskIndex = 0;
	HANDLE mmcssHandle = AvSetMmThreadCharacteristicsW(L"Pro Audio", &mmcssTaskIndex);
	if (mmcssHandle)
	{
		if (AvSetMmThreadPriority(mmcssHandle, AVRT_PRIORITY_HIGH))
			RS_INFO << m_logLabel << ": WASAPI worker registered with MMCSS Pro Audio" << std::endl;
		else
			RS_INFO << m_logLabel << ": MMCSS Pro Audio registration succeeded; using default MMCSS task priority" << std::endl;
	}
	else
	{
		RS_INFO << m_logLabel << ": MMCSS registration unavailable; continuing with normal thread scheduling" << std::endl;
	}

	DefaultWatcher* watcher = nullptr;
	IMMDeviceEnumerator* enumerator = nullptr;
	IMMDevice* device = nullptr;
	IAudioClient* audioClient = nullptr;
	IAudioRenderClient* renderClient = nullptr;
	WAVEFORMATEX* mixFormat = nullptr;
	HANDLE audioEvent = nullptr;
	UINT32 bufferFrames = 0, fillFrames=0;
	UINT32 selectedPeriodFrames = 0;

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
		try { device = FindRenderDevice(enumerator, m_deviceName, m_logLabel); }
        catch (const std::bad_alloc&) { goto cleanup; }
	}
	if (!device)
		goto cleanup;

    hr = OpenShared(device, m_rawMode, m_periodMilliseconds, m_logLabel, audioClient,
                    mixFormat, selectedPeriodFrames, m_float, m_bits, m_validBits);
    if (FAILED(hr)) {
        RS_ERROR << m_logLabel << ": shared mode failed (0x" << std::hex << hr << ")" << std::endl;
        goto cleanup;
    }
    audioEvent = CreateEvent(nullptr,FALSE,FALSE,nullptr);
    if (!audioEvent) goto cleanup;
	hr = audioClient->SetEventHandle(audioEvent);
	if (FAILED(hr))
	{
		RS_ERROR << m_logLabel << ": SetEventHandle failed (0x" << std::hex << hr << ")" << std::endl;
		goto cleanup;
	}

	hr = audioClient->GetBufferSize(&bufferFrames);
	if (FAILED(hr) || bufferFrames == 0)
	{
		RS_ERROR << m_logLabel << ": GetBufferSize failed (0x" << std::hex << hr << ")" << std::endl;
		goto cleanup;
	}

	hr = audioClient->GetService(__uuidof(IAudioRenderClient), (void**)&renderClient);
	if (FAILED(hr) || !renderClient)
	{
		RS_ERROR << m_logLabel << ": GetService(IAudioRenderClient) failed (0x" << std::hex << hr << ")" << std::endl;
		goto cleanup;
	}

	m_outputSampleRate = mixFormat->nSamplesPerSec;
	m_nominalResampleStep = (double)m_sourceSampleRate / (double)m_outputSampleRate;
	try { m_resampler.Initialize(m_nominalResampleStep,true,0,m_outputSampleRate); }
    catch (const std::bad_alloc&) { goto cleanup; }
    fillFrames = StreamQueue::FillTarget(bufferFrames,selectedPeriodFrames,m_adaptiveLatency);
    if (m_stats) RS_INFO << m_logLabel << ": WASAPI capacity " << bufferFrames
        << ", fill " << fillFrames << ", Kaiser " << m_resampler.Taps()
        << " taps, FIR delay " << 1000.*m_resampler.Delay()/m_sourceSampleRate << " ms" << std::endl;
	ResetResampler();

	// Prime the target depth once. Only the post-render reserve remains in software.
	{
		const auto toSource = [&](UINT32 n) { return (uint32_t)std::ceil(n * m_nominalResampleStep); };
		const uint32_t configured = (uint32_t)(((uint64_t)m_sourceSampleRate * m_bufferMilliseconds + 999) / 1000);
		const auto capacity = m_ring.GetCapacityFrames();
		m_queue.Configure(m_sourceSampleRate, m_maxCallbackFrames,
			toSource(selectedPeriodFrames ? selectedPeriodFrames : bufferFrames), configured,
			m_taps / 2 + 1, capacity, m_adaptiveLatency, GetTickCount());
		RS_INFO << std::dec << m_logLabel << ": " << (m_adaptiveLatency ? "adaptive" : "fixed")
			<< " target " << 1000.0 * (m_queue.period + m_queue.reserve) / m_sourceSampleRate
			<< " ms, reserve " << 1000.0 * m_queue.reserve / m_sourceSampleRate
			<< " ms, " << (configured ? "manual" : "auto") << " range "
			<< 1000.0 * (m_queue.period + (m_adaptiveLatency ? m_queue.floor : m_queue.reserve)) / m_sourceSampleRate
			<< ".." << 1000.0 * (m_queue.period + m_queue.ceiling) / m_sourceSampleRate << " ms" << std::endl;
		const auto startupQueueFrames = toSource(fillFrames) + m_queue.reserve;
        if (startupQueueFrames>capacity) goto cleanup;
		HANDLE events[] = { m_stopEvent, m_ready, watcher ? watcher->changed : nullptr };
		ResetEvent(m_ready);
		m_prime.store(startupQueueFrames, std::memory_order_release);
		while (m_ring.GetAvailableFrames() < startupQueueFrames)
		{
			const DWORD result=WaitForMultipleObjects(watcher?3:2,events,FALSE,INFINITE);
            if (result==WAIT_OBJECT_0+2) m_changed=true;
            if (result!=WAIT_OBJECT_0+1) goto cleanup;
		}
		m_prime.store(0);
	}

	// Fill the initial WASAPI buffer before Start. This avoids an initial silent
	// engine period and moves the first render operation out of the start path.
	{
		BYTE* initialData = nullptr;
		hr = renderClient->GetBuffer(fillFrames, &initialData);
		if (FAILED(hr) || !initialData)
		{
			RS_ERROR << m_logLabel << ": initial render GetBuffer failed (0x" << std::hex << hr << ")" << std::endl;
			goto cleanup;
		}
		const auto queued = m_ring.GetAvailableFrames();
		const uint32_t startup = (uint32_t)std::ceil(fillFrames * m_nominalResampleStep) + m_queue.reserve;
		if (queued > startup)
			{ Discard(queued-startup); if (m_stats) m_stats->primeLoss+=queued-startup; }
        m_overflow.store(false);
		// Prime the endpoint at the nominal rate. Do not feed the startup queue
		// transient into the drift controller before steady-state playback.
		RenderFrames(initialData, fillFrames, mixFormat);
		hr = renderClient->ReleaseBuffer(fillFrames, 0);
		if (FAILED(hr))
		{
			RS_ERROR << m_logLabel << ": initial render ReleaseBuffer failed (0x" << std::hex << hr << ")" << std::endl;
			goto cleanup;
		}
	}

	hr = audioClient->Start();
	if (FAILED(hr))
	{
		RS_ERROR << m_logLabel << ": IAudioClient::Start failed (0x" << std::hex << hr << ")" << std::endl;
		goto cleanup;
	}

	RS_INFO << m_logLabel << ": WASAPI output started at " << mixFormat->nSamplesPerSec
		<< " Hz, " << mixFormat->nChannels << " channels" << std::endl;

	{
		HANDLE waitHandles[] = { m_stopEvent, audioEvent, watcher ? watcher->changed : nullptr };
		while (true)
		{
			const DWORD waitResult = WaitForMultipleObjects(watcher ? 3 : 2, waitHandles, FALSE, 2000);
			if (waitResult == WAIT_OBJECT_0 + 2) { m_changed=true; break; }
			if (waitResult == WAIT_OBJECT_0)
				break;
			if (waitResult == WAIT_TIMEOUT)
			{
				// A stopped endpoint must stop consuming producer time too.
				break;
			}
			if (waitResult != WAIT_OBJECT_0 + 1)
			{
				RS_ERROR << m_logLabel << ": render wait failed (" << GetLastError() << ")" << std::endl;
				break;
			}

			const auto wake=m_stats ? AudioTiming::Now() : 0;
            UINT32 paddingFrames = 0;
			hr = audioClient->GetCurrentPadding(&paddingFrames);
			if (FAILED(hr))
			{
				RS_ERROR << m_logLabel << ": GetCurrentPadding failed (0x" << std::hex << hr << ")" << std::endl;
				break;
			}

			if (paddingFrames>=fillFrames) continue;
            // An empty endpoint with spare capacity signals a late wake. Restore
            // full depth gradually rather than draining the software queue.
            if (!paddingFrames && fillFrames<bufferFrames &&
                m_ring.GetAvailableFrames()>m_queue.period + m_queue.reserve + m_queue.step)
                fillFrames+=(std::min)(bufferFrames-fillFrames,(std::max)(1u,selectedPeriodFrames/16));
            const UINT32 availableFrames=fillFrames-paddingFrames;
			const auto demand = (uint32_t)std::ceil(availableFrames * m_nominalResampleStep);
			const auto held=HeldFrames();
            const auto ready=m_ring.GetAvailableFrames()+held;
            m_low = ready <= demand + m_taps/2;
            const auto excess=m_queue.Excess(ready,demand);
            const bool overflow=m_overflow.exchange(false);
            if (excess || overflow) {
                const auto trim=excess ? excess : ready > demand+m_queue.reserve ? ready-demand-m_queue.reserve : 0;
                if (trim>=held) {
                    Discard(trim-held);
                    if (m_stats) m_stats->discarded+=held;
                    ResetResampler(true);
                    m_trimmed=true;
                }
            }

			BYTE* outputData = nullptr;
			hr = renderClient->GetBuffer(availableFrames, &outputData);
			if (FAILED(hr) || !outputData)
			{
				RS_ERROR << m_logLabel << ": render GetBuffer failed (0x" << std::hex << hr << ")" << std::endl;
				break;
			}

			RenderFrames(outputData, availableFrames, mixFormat);
			hr = renderClient->ReleaseBuffer(availableFrames, 0);
			if (FAILED(hr))
			{
				RS_ERROR << m_logLabel << ": render ReleaseBuffer failed (0x" << std::hex << hr << ")" << std::endl;
				break;
			}

			if (m_stats) {
                auto& s=*m_stats;
                s.render.Observe(AudioTiming::Now()-wake);
                if (s.lastWake) s.wake.Observe(wake-s.lastWake);
                s.lastWake=wake;
                s.minPadding=(std::min)(s.minPadding,paddingFrames);
                s.maxPadding=(std::max)(s.maxPadding,paddingFrames+availableFrames);
                s.paddingSum+=paddingFrames+availableFrames;
                ++s.paddingCount;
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
