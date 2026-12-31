#include "stdafx.h"
#include "RSAsioAudioClientServiceBase.h"
#include "RSAsioAudioClient.h"
#include "RSAsioDevice.h"

template<typename TBaseClientService>
RSAsioAudioClientServiceBase<TBaseClientService>::RSAsioAudioClientServiceBase(RSAsioAudioClient& asioAudioClient, bool isOutput)
	: m_AsioAudioClient(asioAudioClient)
	, m_pending(isOutput ? 4u : 2u)
{

}

template<typename TBaseClientService>
RSAsioAudioClientServiceBase<TBaseClientService>::~RSAsioAudioClientServiceBase()
{

}

// Each external service reference pins the parent. The initial reference
// belongs to the parent itself and is released only at teardown.
template<typename T>
ULONG STDMETHODCALLTYPE RSAsioAudioClientServiceBase<T>::AddRef()
{
	m_AsioAudioClient.AddRef();
	return ComBaseUnknown<T>::AddRef();
}

template<typename T>
ULONG STDMETHODCALLTYPE RSAsioAudioClientServiceBase<T>::Release()
{
	auto* parent = &m_AsioAudioClient;
	const ULONG refs = ComBaseUnknown<T>::Release();
	if (refs) parent->Release();
	return refs;
}

template<typename TBaseClientService>
bool RSAsioAudioClientServiceBase<TBaseClientService>::NotifyNewBuffer()
{
	if constexpr (std::is_same_v<TBaseClientService, IAudioCaptureClient>) {
		auto& client = m_AsioAudioClient;
		const UINT32 n = client.m_frontBufferFrames;
		m_stamp[client.m_front] = {m_NextPosition, client.m_firstFrameQpc, m_DataDiscontinuityFlag};
		m_NextPosition += n;
		m_DataDiscontinuityFlag = false;
		const auto previous = m_pending.exchange((n << 2) | client.m_front, std::memory_order_acq_rel);
		client.m_front = previous & 3u;
		return (previous >> 2) == 0;
	} else {
		// Publish free space only after the callback finishes reading the block.
		m_pending.store(4u, std::memory_order_release);
		return true;
	}
}

template<typename TBaseClientService>
BYTE* RSAsioAudioClientServiceBase<TBaseClientService>::GetBackbufferIfPending(
	UINT64* timestamp, bool* discontinuity, UINT64* position)
{
	auto& client = m_AsioAudioClient;
	// Serialize game-side calls with Start/Reset. The driver never takes this lock.
	std::lock_guard<std::mutex> control(client.m_controlMutex);
	if constexpr (std::is_same_v<TBaseClientService, IAudioCaptureClient>) {
		if (ReplaySize()) {
			m_replayFrames.store(0, std::memory_order_relaxed);
			// The auto-reset event for a newer packet can coalesce with
			// ReleaseBuffer(0)'s replay event. Restore the pending wakeup.
			if (HasNewBufferWaiting() && client.m_IsStarted && client.m_EventHandle)
				SetEvent(client.m_EventHandle);
		} else {
			if (!HasNewBufferWaiting()) {
				if (timestamp) *timestamp=0;
				if (position) *position=0;
				if (discontinuity) *discontinuity=true;
				return nullptr;
			}
			// A new callback can replace the pending packet, but it cannot
			// reclaim the reader's packet until the reader makes this exchange.
			const auto packet = m_pending.exchange(client.m_back, std::memory_order_acq_rel);
			client.m_back = packet & 3u;
			client.m_backBufferFrames = packet >> 2;
			auto& stamp = m_stamp[client.m_back];
			stamp.gap |= stamp.position != m_expected;
			m_expected = stamp.position + client.m_backBufferFrames;
		}
		const auto& stamp = m_stamp[client.m_back];
		if (timestamp) *timestamp=stamp.time;
		if (position) *position=stamp.position;
		if (discontinuity) *discontinuity=stamp.gap;
	} else {
		if (!HasNewBufferWaiting()) return nullptr;
		m_pending.store(0,std::memory_order_relaxed);
	}
	m_WaitingForBufferRelease = true;
	return client.GetBackBuffer().data();
}

template class RSAsioAudioClientServiceBase<IAudioCaptureClient>;
template class RSAsioAudioClientServiceBase<IAudioRenderClient>;
