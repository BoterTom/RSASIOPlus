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
	const bool hadPendingBuffer = m_NewBufferWaiting;
	if constexpr (std::is_same_v<TBaseClientService, IAudioCaptureClient>)
	{
		m_Position = m_NextPosition;
		m_NextPosition += m_AsioAudioClient.m_frontBufferFrames;
        m_NewBufferPerfCounter=m_AsioAudioClient.m_firstFrameQpc;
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
BYTE* RSAsioAudioClientServiceBase<TBaseClientService>::GetBackbufferIfPending(UINT64* outOptionalPerfCounter, bool* outOptionalIsDiscontinuity, UINT64* position)
{
	std::lock_guard<std::mutex> g(m_AsioAudioClient.m_bufferMutex);
	if constexpr (std::is_same_v<TBaseClientService, IAudioCaptureClient>) {
        if (m_repeat) {
            m_repeat=false;
            m_WaitingForBufferRelease=true;
            if (position) *position=m_packetPosition;
            if (outOptionalPerfCounter) *outOptionalPerfCounter=m_packetTimestamp;
            if (outOptionalIsDiscontinuity) *outOptionalIsDiscontinuity=m_packetGap;
            return m_AsioAudioClient.GetBackBuffer().data();
        }
    }
    if (position) *position = m_NewBufferWaiting ? m_Position : 0;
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
    {
        m_AsioAudioClient.SwapBuffersLocked();
        m_packetPosition=m_Position;
        m_packetTimestamp=m_NewBufferPerfCounter;
        m_packetGap=m_DataDiscontinuityFlag;
        m_packetSize=m_AsioAudioClient.GetBackBufferNumFrames();
    }
	std::vector<BYTE>& buffer = m_AsioAudioClient.GetBackBuffer();
	if (outOptionalPerfCounter)
	{
		*outOptionalPerfCounter = m_NewBufferPerfCounter;
	}
	if (outOptionalIsDiscontinuity)
	{
		*outOptionalIsDiscontinuity = m_DataDiscontinuityFlag;
	}
	m_WaitingForBufferRelease = true;
	m_NewBufferWaiting = false;
	m_DataDiscontinuityFlag = false;
	return buffer.data();
}



template class RSAsioAudioClientServiceBase<IAudioCaptureClient>;
template class RSAsioAudioClientServiceBase<IAudioRenderClient>;
