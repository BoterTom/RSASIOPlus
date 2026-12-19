#include "stdafx.h"
#include "RSAsioAudioClientServiceBase.h"
#include "RSAsioAudioClient.h"
#include "RSAsioDevice.h"

template<typename TBaseClientService>
RSAsioAudioClientServiceBase<TBaseClientService>::RSAsioAudioClientServiceBase(RSAsioAudioClient& asioAudioClient, bool isOutput)
	: m_AsioAudioClient(asioAudioClient)
	, m_NewBufferWaiting(isOutput) // output can immediately fill the backbuffer, input needs to wait for new buffer
{

}

template<typename TBaseClientService>
RSAsioAudioClientServiceBase<TBaseClientService>::~RSAsioAudioClientServiceBase()
{

}

template<typename TBaseClientService>
bool RSAsioAudioClientServiceBase<TBaseClientService>::NotifyNewBuffer()
{
	const bool hadPendingBuffer = m_NewBufferWaiting;
	if constexpr (std::is_same_v<TBaseClientService, IAudioCaptureClient>)
	{
		LARGE_INTEGER counter{};
		m_NewBufferPerfCounter = QueryPerformanceCounter(&counter) ? counter.QuadPart : 0;
		m_DataDiscontinuityFlag |= hadPendingBuffer;
	}
	m_NewBufferWaiting = true;
	return !hadPendingBuffer;
}

template<typename TBaseClientService>
bool RSAsioAudioClientServiceBase<TBaseClientService>::HasNewBufferWaiting() const
{
	return m_NewBufferWaiting;
}

template<typename TBaseClientService>
BYTE* RSAsioAudioClientServiceBase<TBaseClientService>::GetBackbufferIfPending(UINT64* outOptionalPerfCounter, bool* outOptionalIsDiscontinuity)
{
	std::lock_guard<std::mutex> g(m_AsioAudioClient.m_bufferMutex);
	if (!m_NewBufferWaiting)
	{
		if (outOptionalPerfCounter)
		{
			*outOptionalPerfCounter = 0;
		}
		if (outOptionalIsDiscontinuity)
		{
			*outOptionalIsDiscontinuity = true;
		}

		return nullptr;
	}

	if constexpr (std::is_same_v<TBaseClientService, IAudioCaptureClient>)
		m_AsioAudioClient.SwapBuffersLocked();
	std::vector<BYTE>& buffer = m_AsioAudioClient.GetBackBuffer();
	if (outOptionalPerfCounter)
	{
		*outOptionalPerfCounter = m_NewBufferPerfCounter;
	}
	if (outOptionalIsDiscontinuity)
	{
		*outOptionalIsDiscontinuity = m_DataDiscontinuityFlag;
	}
	m_NewBufferWaiting = false;
	m_DataDiscontinuityFlag = false;
	return buffer.data();
}



template class RSAsioAudioClientServiceBase<IAudioCaptureClient>;
template class RSAsioAudioClientServiceBase<IAudioRenderClient>;
