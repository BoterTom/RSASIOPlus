#include "stdafx.h"

#include <cmath>
#include <cwctype>
#include <cstdint>
#include <limits>

#include <propsys.h>
#include <avrt.h>

#include "WasapiStreamOutput.h"
#include "AudioProcessing.h"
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
	if (sourceSampleRate == 0 || maxCallbackFrames == 0 || maxCallbackFrames > (1u << 20))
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
	if (m_adaptiveLatency) m_volumeHint.Begin();
	m_lastSubmit.store(0, std::memory_order_relaxed);
	m_longestSubmit=0;
    m_overflow.store(false);
    if (m_stats) { *m_stats = {}; m_stats->render.Init(); }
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
	if (m_worker.joinable()) {
		m_worker.join();
		if (m_stats && m_longestSubmit)
			RS_INFO << m_logLabel << ": longest game submit interval "
				<< m_longestSubmit * m_stats->render.us / 1000. << " ms" << std::endl;
	}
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
	if (m_stats) {
		const auto now=AudioTiming::Now();
		const auto prior=m_lastSubmit.exchange(now,std::memory_order_relaxed);
		if (prior) m_longestSubmit=(std::max)(m_longestSubmit,now-prior);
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
	m_deferredFrames = 0;
	m_usingDirectPath = m_outputSampleRate != 0 && m_sourceSampleRate == m_outputSampleRate;
	m_resamplePhase = 0.0;
	m_resampleStep = m_nominalResampleStep;
	if (!discontinuity)
	{
		m_clock = {};
		m_trimmed = false;
		m_lastOutput[0] = m_lastOutput[1] = 0.f;
	}
	else {
		m_clock.filtered = 0;
		m_clock.ResetEstimate();
	}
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

bool WasapiStreamOutput::Direct() const
{
	return m_usingDirectPath && std::fabs(m_resampleStep - 1.) <= .000005;
}

// Only the last output position matters. The next advance is deferred
// until an output is actually requested, including across block boundaries.
UINT32 WasapiStreamOutput::InputNeeded(UINT32 frames) const
{
	if (!frames) return 0;
	if (Direct()) {
		const auto held=HeldFrames();
		return frames > held ? frames-held : 0;
	}
	return UINT32(m_taps-m_firFramesLoaded) +
		UINT32(m_resamplePhase + (frames-1)*m_resampleStep);
}

// In shared mode the endpoint may accept a smaller packet. Never starve the
// next engine pass to do so. A short write leaves the original PCM in order,
// and GetCurrentPadding automatically includes the deficit on the next wake.
UINT32 WasapiStreamOutput::PlanRender(UINT32 requested, UINT32 padding, UINT32 period, UINT32 available) const
{
	if (!m_adaptiveLatency || !period || !padding || m_inGap || !requested ||
		available >= InputNeeded(requested)) return requested;
	// Keep at least a period plus guard and enough for recent write demand.
	const UINT32 maxTail = (period + 7) / 8;
	const UINT32 minimum = m_queue.fill.ShortMinimum(period);
	if (requested + padding <= minimum) return requested;
	UINT32 lo = (std::max)(requested - (std::min)(requested-1, maxTail),
		padding < minimum ? minimum-padding : 1u);
	if (available < InputNeeded(lo)) return requested;
	UINT32 hi = requested;
	while (hi-lo>1) {
		const UINT32 mid=lo+(hi-lo)/2;
		if (InputNeeded(mid)<=available) lo=mid;
		else hi=mid;
	}
	return lo;
}

UINT32 WasapiStreamOutput::SelectPacket(UINT32 requested, UINT32 padding, UINT32 period, UINT32 available, UINT32 needed)
{
	if (needed==UINT32_MAX) needed=InputNeeded(requested);
	m_low=available<=needed+m_queue.RefillGuard();
	if (available>=needed) return requested;
	const auto frames=PlanRender(requested,padding,period,available);
	// A first drift adjustment needs half a filter of future input. Stay
	// sample-aligned for this packet if switching would create a gap.
	if (m_usingDirectPath && !Direct() && available<InputNeeded(frames)) {
		m_resampleStep=1.;
		m_low=available<=InputNeeded(requested)+m_queue.RefillGuard();
		return PlanRender(requested,padding,period,available);
	}
	return frames;
}

void WasapiStreamOutput::UpdateResampleStep(UINT32 rendered, UINT32 deferredFrames, DWORD now, bool overflow, UINT32 queued)
{
	const double dt = (std::min)(0.1, double(rendered) / m_outputSampleRate);
	if (queued==UINT32_MAX) queued=m_ring.GetAvailableFrames()+HeldFrames();
	const bool catchingUp = deferredFrames || m_deferredFrames;
	if (m_queue.startup && !m_queue.volumeHint && m_volumeHint.Ready()) {
		m_queue.InputReady(now);
		if (m_stats && m_stats->firstReductionMs == UINT32_MAX && m_stats->volumeHintMs == UINT32_MAX)
			m_stats->volumeHintMs = now - m_sessionStart;
	}
	const auto decision = m_queue.Adjust(now, m_blockGap, m_newGap, m_low && !catchingUp,
		deferredFrames && !m_deferredFrames, m_trimmed || overflow);
	if (m_stats) {
		if ((decision==StreamDecision::ReserveDown || decision==StreamDecision::FillDown)
			&& m_stats->firstReductionMs == UINT32_MAX)
			m_stats->firstReductionMs = now - m_sessionStart;
		auto& s=*m_stats->active;
		if (decision==StreamDecision::Rollback) ++m_stats->endpoint.failed;
		++s.blocks;
		++s.decisions[static_cast<size_t>(decision)];
		const double reserveMs = 1000. * queued / m_sourceSampleRate;
		s.reserve.Observe(reserveMs);
		s.deferred += deferredFrames != 0;
		if (deferredFrames > m_deferredFrames) s.withheld += deferredFrames - m_deferredFrames;
		s.maxDeferred = (std::max)(s.maxDeferred, deferredFrames);
		m_stats->combinedMs = m_stats->lastFillMs + reserveMs;
		s.combined.Observe(m_stats->combinedMs);
		const UINT32 required=Direct()?0:m_taps/2;
		s.minFree=(std::min)(s.minFree,queued-(std::min)(queued,required));
		if (m_stats->firstFloorMs==UINT32_MAX && m_queue.reserve==m_queue.floor)
			m_stats->firstFloorMs=now-m_sessionStart;
	}
	// GetCurrentPadding includes the previous shortfall in the next request.
	// Track the outstanding tail once. Keep fast feedback active even if the
	// producer supplies exactly one period per wake and never catches up alone.
	m_deferredFrames = deferredFrames;
	const double error = (double(queued) - m_queue.ControlReserve(catchingUp)) / m_sourceSampleRate
		- double(deferredFrames) / m_outputSampleRate;
	if (m_blockGap || m_trimmed || overflow) m_clock.ResetEstimate();
	else m_clock.Update(error, dt, !catchingUp && !m_queue.fill.Growing() && now - m_queue.lastChange >= 6000, !catchingUp);
	m_trimmed = false;
    m_resampleStep = m_nominalResampleStep * (1.0 + m_clock.correction);
    // Re-enter direct mode only at an integer phase, after a sustained lock.
    if (m_usingDirectPath || m_blockGap || catchingUp || m_nominalResampleStep!=1 ||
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
	if (Direct())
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

// All input must be available before moving a cursor. A gap or an unusually
// large packet falls through to the scalar state machine with its fades intact.
bool WasapiStreamOutput::RenderFirBlock(float* output, UINT32 frames)
{
	if (!frames) return false;
	const auto need=InputNeeded(frames);
	const auto total=m_firFramesLoaded+need;
	if (need>m_ring.ReadRemaining() || total>m_firWindow.size()/2) return false;

	float* const data=m_firWindow.data();
	if (m_firWindowStart)
		std::memmove(data,data+2*m_firWindowStart,2*m_firFramesLoaded*sizeof(float));
	for (size_t at=m_firFramesLoaded; at<total;) {
		UINT32 n=UINT32(total-at);
		const auto src=m_ring.ReadSpan(n);
		AudioProcessing::CopyFinite(data+at*2,src,2*n);
		at+=n;
	}
	m_usingDirectPath=false;
	m_resampler.ProcessBlock(data,m_resamplePhase,m_resampleStep,output,frames);
	AudioProcessing::CopyFinite(output,output,2*frames);
	const auto shift=total-m_taps;
	m_resamplePhase=(m_resamplePhase+(frames-1)*m_resampleStep-double(shift))+m_resampleStep;
	std::memmove(data,data+shift*2,2*m_taps*sizeof(float));
	std::memcpy(data+m_taps*2,data,2*m_taps*sizeof(float));
	m_firWindowStart=0;
	m_firFramesLoaded=m_taps;
	m_lastOutput[0]=output[2*frames-2];
	m_lastOutput[1]=output[2*frames-1];
	return true;
}

void WasapiStreamOutput::RenderFrames(BYTE* output, UINT32 frames, const WAVEFORMATEX* format)
{
	const bool isFloat = m_float;
	const WORD containerBitsPerSample = m_bits, validBitsPerSample = m_validBits;
	m_blockGap = m_newGap = false;
	if (m_stats) m_stats->active = m_queue.startup ? &m_stats->startup : &m_stats->play;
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
    const bool fast=stereo32 && volume==1 && m_fadeGain==1 && !m_inGap;
    if (fast && !Direct() && RenderFirBlock(reinterpret_cast<float*>(output),frames)) {
        frame=frames;
    } else if (fast && Direct() && m_firFramesLoaded==m_taps/2) {
        auto dst = reinterpret_cast<float*>(output);
        while (frame < frames) {
            uint32_t n=frames-frame;
            const float* in=m_ring.ReadSpan(n);
            if (!n) break;
            AudioProcessing::CopyFinite(dst+2*frame,in,2*n);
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

void WasapiStreamOutput::Stats::Depth::Observe(double ms)
{
	minimum = (std::min)(minimum, ms);
	maximum = (std::max)(maximum, ms);
	sum += ms;
	const double bucket = ms <= 50. ? ms * 10. : ms + 450.;
	++bins[(std::min)(bins.size() - 1, size_t(bucket + .5))];
}

double WasapiStreamOutput::Stats::Depth::Percentile(unsigned percent, uint64_t blocks) const
{
	uint64_t count = 0;
	for (size_t i = 0; i < bins.size(); ++i)
		if ((count += bins[i]) * 100 >= blocks * percent)
			return i <= 500 ? i / 10. : double(i - 450);
	return 0;
}

void WasapiStreamOutput::Stats::Depth::Merge(const Depth& other)
{
	minimum = (std::min)(minimum, other.minimum);
	maximum = (std::max)(maximum, other.maximum);
	sum += other.sum;
	for (size_t i = 0; i < bins.size(); ++i) bins[i] += other.bins[i];
}

void WasapiStreamOutput::Discard(uint32_t frames)
{
	const auto count = m_ring.DiscardFrames(frames);
	if (m_stats) m_stats->discarded += count;
}

void WasapiStreamOutput::Stats::Endpoint::Record(uint32_t target, uint32_t elapsed, double seconds,
	bool ramping, bool atFloor, bool settled)
{
	// Charge the elapsed interval to the target used for the previous write.
	total += seconds;
	if (current) current->seconds += seconds;
	else other += seconds;
	if (atFloor && firstFloor == UINT32_MAX) firstFloor = elapsed;
	if (ramping) { current = nullptr; return; }
	if (!current || current->target != target) {
		current = nullptr;
		for (auto& level : levels)
			if (!level.target || level.target == target) {
				level.target = target;
				current = &level;
				break;
			}
	}
	if (current && settled && current->firstStable == UINT32_MAX) current->firstStable = elapsed;
}

void WasapiStreamOutput::Stats::Endpoint::Report(const std::string& label, uint32_t rate) const
{
	if (!total || !rate) return;
	const auto timeMs = [](uint32_t ms) { return ms == UINT32_MAX ? -1LL : static_cast<long long>(ms); };
	RS_INFO << std::dec << label << ": first Windows fill floor (ms, -1 if never) " << timeMs(firstFloor)
		<< ", mean consumption " << (reads ? consumed / reads : 0.) << " frames/write, rate " << rate << " Hz"
		<< ", failed steps/rollbacks completed " << failed << "/" << restored << std::endl;
	for (const auto& level : levels) {
		if (!level.target) break;
		RS_INFO << label << ": Windows target " << 1000. * level.target / rate << " ms, time "
			<< 100. * level.seconds / total << "%, first stable at (ms, -1 if never) "
			<< timeMs(level.firstStable) << std::endl;
	}
	if (other > 0) RS_INFO << label << ": refilling/other targets " << 100. * other / total << "%" << std::endl;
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
        }
        Discard(backlog);
        ResetResampler();
        if (m_adaptiveLatency) m_volumeHint.Begin();
        m_inGap = false;
	} while (true);

	m_accept.store(false);
    if (!m_stats) return;
    auto& stats = *m_stats;
	// Report transitions after playback so no file I/O runs on a render wake.
	if (m_adaptiveLatency && stats.paddingCount) {
		if (stats.volumeHintMs != UINT32_MAX)
			RS_INFO << m_logLabel << ": ASIO input volume hint at " << stats.volumeHintMs << " ms" << std::endl;
		if (stats.firstReductionMs != UINT32_MAX) {
			RS_INFO << m_logLabel << ": first adaptive reduction at " << stats.firstReductionMs
				<< (stats.volumeHintMs == UINT32_MAX ? " ms (stable audio fallback)" : " ms (input volume + stable audio)") << std::endl;
		} else {
			RS_INFO << m_logLabel << ": no adaptive reduction during this session" << std::endl;
		}
	}
    if (stats.paddingCount)
        RS_INFO << m_logLabel << ": padding before min / after average,max (ms) "
            << stats.minPaddingMs << "/" << stats.fillSumMs/stats.paddingCount << "/" << stats.maxFillMs
            << ", direct/FIR frames " << stats.direct << "/" << stats.filtered
            << ", render avg/max us " << stats.render.ticks*stats.render.us/stats.paddingCount << "/"
            << stats.render.longest*stats.render.us
            << ", discarded prime/reconnect " << stats.primeLoss << "/" << stats.reconnectLoss << std::endl;
	if (stats.intervals)
		RS_INFO << m_logLabel << ": write intervals p95/p99/max (ms) "
			<< stats.intervalsMs.Percentile(95,stats.intervals) << "/" << stats.intervalsMs.Percentile(99,stats.intervals)
			<< "/" << stats.intervalsMs.maximum << std::endl;
    const double ms = 1000.0 / m_sourceSampleRate;
	const auto logDepth = [&](const char* phase, const Stats::Depth& depth, uint64_t blocks) {
		if (!blocks) return;
		RS_INFO << std::dec << m_logLabel << " " << phase
			<< ": endpoint + source queue min/avg/max " << depth.minimum << "/" << depth.sum / blocks
			<< "/" << depth.maximum << " ms, p95/p99 " << depth.Percentile(95, blocks)
			<< "/" << depth.Percentile(99, blocks) << " ms, writes " << blocks << std::endl;
	};
	for (const auto* s : { &stats.startup, &stats.play })
	{
		if (!s->blocks) continue;
		const auto phase = s == &stats.startup ? "startup" : "playback";
		logDepth(phase, s->combined, s->blocks);
		RS_INFO << std::dec << m_logLabel << " " << phase
			<< ": reserve min/avg/max " << s->reserve.minimum << "/" << s->reserve.sum / s->blocks
			<< "/" << s->reserve.maximum << " ms, p95/p99 " << s->reserve.Percentile(95, s->blocks)
			<< "/" << s->reserve.Percentile(99, s->blocks) << " ms, underrun events/frames " << s->gaps << "/" << s->missing
			<< ", deferred packets/frames (new)/max tail " << s->deferred << "/" << s->withheld << "/" << s->maxDeferred
			<< ", empty padding reads " << s->empty << ", free reserve min " << s->minFree*ms << " ms" << std::endl;
		if (m_adaptiveLatency) {
			using D = StreamDecision;
			const auto count = [&](D d) { return s->decisions[static_cast<size_t>(d)]; };
			RS_INFO << m_logLabel << " " << phase << ": reductions reserve/fill "
				<< count(D::ReserveDown) << "/" << count(D::FillDown) << ", at floor " << count(D::Floor)
				<< ", holds (writes) timer " << count(D::Wait) << ", settling " << count(D::Settling)
				<< ", timing unavailable " << count(D::Timing) << ", insufficient margin " << count(D::Jitter)
				<< ", endpoint pressure " << count(D::Pressure) << ", retry hold " << count(D::Backoff)
				<< ", rollbacks requested " << count(D::Rollback)
				<< ", refilling " << count(D::Refill) << ", low source " << count(D::Low)
				<< ", short write/catch-up " << count(D::Partial) << ", underrun " << count(D::Gap)
				<< ", overflow/trim " << count(D::Reset) << std::endl;
		}
	}
	// Combine sample counts after the worker stops. Averaging phase percentiles is invalid.
	stats.startup.combined.Merge(stats.play.combined);
	logDepth("session", stats.startup.combined, stats.startup.blocks + stats.play.blocks);
	logDepth("steady", stats.steady, stats.steadyWrites);
	if (stats.paddingCount)
		RS_INFO << m_logLabel << ": endpoint fill min/final " << stats.minFillMs << "/" << stats.lastFillMs
			<< " ms, final endpoint + source queue " << stats.combinedMs
			<< " ms, first reserve floor (ms, -1 if never) "
			<< (stats.firstFloorMs==UINT32_MAX ? -1LL : static_cast<long long>(stats.firstFloorMs))
			<< ", hardware clock estimate valid " << m_clock.estimated << ", drift " << m_clock.drift*1e6 << " ppm" << std::endl;
	for (unsigned i=0; i<stats.recorded; ++i) {
		const auto& e=stats.incidents[i];
		RS_INFO << m_logLabel << ": incident at " << e.elapsed << " ms, padding/source "
			<< e.padding << "/" << e.ready << ", requested/written " << e.requested << "/" << e.written
			<< ", rate step " << e.step << ", last game submit " << e.arrivalMs << " ms ago" << std::endl;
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
	IAudioClock* deviceClock = nullptr;
	UINT64 clockFrequency = 0;
	UINT32 startExtra = 0, startupQueueFrames = 0;
	WAVEFORMATEX* mixFormat = nullptr;
	HANDLE audioEvent = nullptr;
	UINT32 bufferFrames = 0;
	const auto& fillFrames = m_queue.fill.target;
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
	if (m_adaptiveLatency && SUCCEEDED(audioClient->GetService(IID_PPV_ARGS(&deviceClock))) && deviceClock) {
		if (deviceClock->GetFrequency(&clockFrequency)!=S_OK) clockFrequency=0;
	}
	ResetResampler();

	// Prime the target depth once. Only the post-render reserve remains in software.
	{
		const auto toSource = [&](UINT32 n) { return (uint32_t)std::ceil(n * m_nominalResampleStep); };
		const uint32_t configured = (uint32_t)(((uint64_t)m_sourceSampleRate * m_bufferMilliseconds + 999) / 1000);
		const auto capacity = m_ring.GetCapacityFrames();
		m_queue.Configure(m_sourceSampleRate, m_maxCallbackFrames,
			toSource(selectedPeriodFrames ? selectedPeriodFrames : bufferFrames), configured,
			m_taps / 2 + 1, capacity, m_adaptiveLatency, GetTickCount());
		m_queue.fill.Configure(bufferFrames, selectedPeriodFrames, m_outputSampleRate, m_adaptiveLatency, m_queue.started);
		if (m_stats) RS_INFO << m_logLabel << ": WASAPI capacity " << bufferFrames
			<< ", fill " << fillFrames << ", Kaiser " << m_resampler.Taps()
			<< " taps, FIR delay " << 1000.*m_resampler.Delay()/m_sourceSampleRate << " ms" << std::endl;
		RS_INFO << std::dec << m_logLabel << ": " << (m_adaptiveLatency ? "adaptive" : "fixed")
			<< " target " << 1000.0 * (m_queue.period + m_queue.reserve) / m_sourceSampleRate
			<< " ms, reserve " << 1000.0 * m_queue.reserve / m_sourceSampleRate
			<< " ms, " << (configured ? "manual" : "auto") << " range "
			<< 1000.0 * (m_queue.period + (m_adaptiveLatency ? m_queue.floor : m_queue.reserve)) / m_sourceSampleRate
			<< ".." << 1000.0 * (m_queue.period + m_queue.ceiling) / m_sourceSampleRate << " ms" << std::endl;
		// Some endpoints immediately request one full engine period after Start.
		// Hold it only at startup. The clock drains any unused headroom gradually.
		const auto normal=toSource(fillFrames)+m_queue.reserve;
		const auto extra=m_adaptiveLatency ? (std::min)(m_queue.period,UINT32(m_sourceSampleRate/100)) : 0u;
		startupQueueFrames=StreamQueue::PrimeTarget(capacity,m_maxCallbackFrames,normal,extra);
		if (!startupQueueFrames) {
			RS_ERROR << m_logLabel << ": insufficient queue space for endpoint startup" << std::endl;
			goto cleanup;
		}
		startExtra=startupQueueFrames-normal;
		HANDLE events[] = { m_stopEvent, m_ready, watcher ? watcher->changed : nullptr };
		ResetEvent(m_ready);
		m_prime.store(startupQueueFrames);
		while (m_ring.GetAvailableFrames() < startupQueueFrames)
		{
			const DWORD result=WaitForMultipleObjects(watcher?3:2,events,FALSE,500);
			if (result==WAIT_TIMEOUT) continue; // Recheck a missed notification during startup.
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
		// Keep the final block intact. Trim only an actual startup backlog.
		const auto excess = queued - startupQueueFrames;
		if (excess >= m_maxCallbackFrames) {
			Discard(excess);
			if (m_stats) m_stats->primeLoss += excess;
		} else startExtra += excess;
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
		LARGE_INTEGER timer{};
		QueryPerformanceFrequency(&timer);
		uint64_t lastRelease=0, produced=0, lastClockTime=0;
		UINT32 previousFill=0;
		UINT32 writePos=m_ring.WritePosition();
		DWORD lastClock=GetTickCount();
		m_queue.quietSince = lastClock; // Priming time is not stable playback.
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

			const auto wake=(m_stats || m_adaptiveLatency) ? AudioTiming::Now() : 0;
            UINT32 paddingFrames = 0;
			hr = audioClient->GetCurrentPadding(&paddingFrames);
			if (FAILED(hr))
			{
				RS_ERROR << m_logLabel << ": GetCurrentPadding failed (0x" << std::hex << hr << ")" << std::endl;
				break;
			}

			if (paddingFrames>=fillFrames) continue;
			const DWORD now=GetTickCount();
			const UINT32 requested=fillFrames-paddingFrames;
			const auto held=HeldFrames();
			const auto ready=m_ring.GetAvailableFrames()+held;
			auto needed=InputNeeded(requested);
			const auto demand=Direct() ? requested : needed+held-m_taps/2;
			if (ready<=demand+m_queue.reserve+m_queue.step || now-m_queue.started>15000)
				startExtra=0;
			const auto excess=m_queue.Excess(ready-(std::min)(ready,startExtra),demand);
            const bool overflow=m_overflow.exchange(false);
            if (excess || overflow) {
                const auto trim=excess ? excess : ready > demand+m_queue.reserve ? ready-demand-m_queue.reserve : 0;
                if (trim && trim>=held) {
                    Discard(trim-held);
                    if (m_stats) m_stats->discarded+=held;
                    ResetResampler(true);
                    needed=InputNeeded(requested);
                    m_trimmed=true;
                }
            }

			const auto available=m_ring.GetAvailableFrames();
			const UINT32 availableFrames=SelectPacket(requested,paddingFrames,selectedPeriodFrames,available,needed);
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

			// Compare successful writes. Event notifications without a packet
			// must not hide a long interval or change the consumption baseline.
			const auto finished=(m_stats || m_adaptiveLatency) ? AudioTiming::Now() : 0;
			const double interval=lastRelease ? double(finished-lastRelease)/timer.QuadPart : 0;
			const double work=double(finished-wake)/timer.QuadPart;
			const bool validInterval=lastRelease && previousFill>=paddingFrames;
			const UINT32 consumed=validInterval ? previousFill-paddingFrames : 0;
			previousFill=paddingFrames+availableFrames;
			lastRelease=finished;
			const UINT32 queued=m_ring.GetAvailableFrames()+HeldFrames();
			if (m_stats) {
				auto& seg=*m_stats->active;
				seg.empty+=paddingFrames==0;
				auto& s=*m_stats;
				const double fillMs=1000.*previousFill/m_outputSampleRate;
				s.lastFillMs=fillMs;
				s.minFillMs=(std::min)(s.minFillMs,fillMs);
				s.minPaddingMs=(std::min)(s.minPaddingMs,1000.*paddingFrames/m_outputSampleRate);
				s.maxFillMs=(std::max)(s.maxFillMs,fillMs);
				s.fillSumMs+=fillMs;
				++s.paddingCount;
				s.render.Observe(finished-wake);
				if (interval>0) {
					s.intervalsMs.Observe(1000.*interval);
					++s.intervals;
				}
				if (m_adaptiveLatency) {
					const bool settled=!m_queue.startup && !m_queue.fill.Growing() && now-m_queue.lastChange>=10000;
					s.endpoint.Record(fillFrames,now-m_sessionStart,interval,m_queue.fill.Growing(),
						m_queue.fill.AtMinimum() && availableFrames==requested,settled);
					// A ramp is complete only after a full packet at the restored
					// target actually made it into Windows.
					if (s.endpoint.failed!=s.endpoint.restored && !m_queue.fill.Growing() &&
						availableFrames==requested && !m_blockGap)
						++s.endpoint.restored;
					if (settled) {
						s.steady.Observe(fillMs+1000.*queued/m_sourceSampleRate);
						++s.steadyWrites;
					}
					if (consumed && paddingFrames) {
						s.endpoint.consumed+=consumed;
						++s.endpoint.reads;
					}
				}
				const bool newTail=availableFrames<requested && !m_deferredFrames;
				if ((newTail || m_newGap || !paddingFrames) && m_stats->recorded<m_stats->incidents.size()) {
					const auto arrival=m_lastSubmit.load(std::memory_order_relaxed);
					m_stats->incidents[m_stats->recorded++]={now-m_sessionStart,paddingFrames,ready,
						requested,availableFrames,m_resampleStep,
						arrival && arrival<=wake ? double(wake-arrival)*1000./timer.QuadPart : 0.};
				}
            }
			// Device position is advisory. Never stall the producer or hold a
			// WASAPI packet while sampling the clock.
			if (clockFrequency && now-lastClock>=250) {
				lastClock=now;
				UINT64 pos=0,stamp=0;
				const auto status=deviceClock->GetPosition(&pos,&stamp);
				const auto cursor=m_ring.WritePosition();
				produced+=UINT32(cursor-writePos);
				writePos=cursor;
				const bool valid=status==S_OK && stamp>lastClockTime &&
					(!lastClockTime || stamp-lastClockTime<=15000000);
				m_clock.ObserveClocks(produced,pos,clockFrequency,m_sourceSampleRate,valid);
				lastClockTime=stamp;
			}
			if (m_adaptiveLatency) {
				m_queue.ObserveEndpoint(now, paddingFrames, requested, availableFrames, validInterval ? interval : 0,
					m_blockGap, m_queue.Spare(queued), consumed, work);
			}
			UpdateResampleStep(availableFrames,requested-availableFrames,now,overflow,queued);
		}
	}

cleanup:
	m_prime.store(0);
	if (audioClient)
		audioClient->Stop();
	if (renderClient)
		renderClient->Release();
	if (deviceClock)
		deviceClock->Release();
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
	if (m_stats && m_adaptiveLatency) {
		m_stats->endpoint.Report(m_logLabel,m_outputSampleRate);
		m_stats->endpoint={};
	}
}
