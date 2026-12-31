#include "stdafx.h"
#include "RSAsioAudioCaptureClient.h"
#include "RSAsioAudioClient.h"
#include "RSAsioDevice.h"

RSAsioAudioCaptureClient::RSAsioAudioCaptureClient(RSAsioAudioClient& asioAudioClient)
	: RSAsioAudioClientServiceBase<IAudioCaptureClient>(asioAudioClient, /*isOutput =*/false)
{
}

HRESULT STDMETHODCALLTYPE RSAsioAudioCaptureClient::GetBuffer(BYTE **ppData, UINT32 *pNumFramesToRead, DWORD *pdwFlags, UINT64 *pu64DevicePosition, UINT64 *pu64QPCPosition)
{
	std::lock_guard<std::mutex> g(m_mutex);

	if (ppData) *ppData = nullptr;
	if (!ppData || !pNumFramesToRead || !pdwFlags)
		return E_POINTER;

	if (!m_AsioAudioClient.GetAsioDevice().GetAsioHost().IsValid())
		return AUDCLNT_E_DEVICE_INVALIDATED;

	if (m_WaitingForBufferRelease)
		return AUDCLNT_E_OUT_OF_ORDER;

	bool isDiscontinuity = true;
	UINT64 backbufferTimestamp = 0;
	BYTE* backbuffer = GetBackbufferIfPending(&backbufferTimestamp, &isDiscontinuity, pu64DevicePosition);

	*ppData = backbuffer;
	*pNumFramesToRead = backbuffer ? m_AsioAudioClient.GetBackBufferNumFrames() : 0;

	DWORD dwOutFlags = 0;
	if (backbufferTimestamp == 0)
	{
		dwOutFlags |= AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR;
		// Keep this packet's error flag, even if the next offset is available now.
		if (backbuffer) m_AsioAudioClient.GetAsioDevice().GetAsioHost().RefreshLatencyIfNeeded(true);
	}
	if (!backbuffer)
	{
		dwOutFlags |= AUDCLNT_BUFFERFLAGS_SILENT;
	}
	if (isDiscontinuity)
	{
		dwOutFlags |= AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY;
	}
	*pdwFlags = dwOutFlags;

	if (pu64QPCPosition)
	{
		static const UINT64 frequency = [] { LARGE_INTEGER f{}; QueryPerformanceFrequency(&f); return UINT64(f.QuadPart); }();
		// A 10 MHz counter already reports the 100 ns units expected by WASAPI.
		if (frequency == 10000000)
			*pu64QPCPosition = backbufferTimestamp;
		else
			*pu64QPCPosition = frequency ? (backbufferTimestamp / frequency) * 10000000 +
				(backbufferTimestamp % frequency) * 10000000 / frequency : 0;
	}

	if (!backbuffer) return AUDCLNT_S_BUFFER_EMPTY;

	return S_OK;
}

HRESULT STDMETHODCALLTYPE RSAsioAudioCaptureClient::ReleaseBuffer(UINT32 NumFramesRead)
{
	std::lock_guard<std::mutex> g(m_mutex);

	if (!m_WaitingForBufferRelease)
		return AUDCLNT_E_OUT_OF_ORDER;

	const UINT32 expectedNumFrames = m_AsioAudioClient.GetBackBufferNumFrames();
	if (NumFramesRead != 0 && NumFramesRead != expectedNumFrames)
		return AUDCLNT_E_INVALID_SIZE;

    // Consuming the entire back buffer does not touch the callback's front
    // buffer. Only replay changes state shared with Reset and Start.
    if (NumFramesRead) {
        m_WaitingForBufferRelease=false;
    } else {
        std::lock_guard<std::mutex> lock(m_AsioAudioClient.m_controlMutex);
        m_replayFrames.store(expectedNumFrames,std::memory_order_relaxed);
        m_WaitingForBufferRelease=false;
        if (m_AsioAudioClient.m_IsStarted && m_AsioAudioClient.m_EventHandle)
            SetEvent(m_AsioAudioClient.m_EventHandle);
    }

	return S_OK;
}

HRESULT STDMETHODCALLTYPE RSAsioAudioCaptureClient::GetNextPacketSize(UINT32 *pNumFramesInNextPacket)
{

	if (!pNumFramesInNextPacket)
		return E_POINTER;

	return m_AsioAudioClient.GetCurrentPadding(pNumFramesInNextPacket);
}
