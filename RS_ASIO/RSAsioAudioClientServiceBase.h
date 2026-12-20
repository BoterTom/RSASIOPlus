#pragma once

#include "ComBaseUnknown.h"
#include <atomic>

class RSAsioAudioClient;

template<typename TBaseClientService>
class RSAsioAudioClientServiceBase : public ComBaseUnknown<TBaseClientService>
{
public:
	RSAsioAudioClientServiceBase(RSAsioAudioClient& asioAudioClient, bool isOutput);
	RSAsioAudioClientServiceBase(const RSAsioAudioClientServiceBase&) = delete;
	RSAsioAudioClientServiceBase(RSAsioAudioClientServiceBase&&) = delete;
	virtual ~RSAsioAudioClientServiceBase();

	ULONG STDMETHODCALLTYPE AddRef() override;
	ULONG STDMETHODCALLTYPE Release() override;
	bool HasOutstandingBuffer() const { return m_WaitingForBufferRelease.load(); }
	bool NotifyNewBuffer(); // caller holds the client buffer lock
	bool HasNewBufferWaiting() const;
	void ResetPending(bool ready)
	{
		m_NewBufferWaiting = ready;
		m_NewBufferPerfCounter = 0;
		m_Position = m_NextPosition = 0;
		m_DataDiscontinuityFlag = false;
	}

protected:
	RSAsioAudioClient& m_AsioAudioClient;
	std::atomic<bool> m_WaitingForBufferRelease{false};
	UINT64 m_Position = 0, m_NextPosition = 0;

	BYTE* GetBackbufferIfPending(UINT64* outOptionalPerfCounter, bool* outOptionalIsDiscontinuity, UINT64* position = nullptr);

private:
	// Buffer state and timestamps share the audio client buffer lock.

	bool m_NewBufferWaiting; // set in ctor
	UINT64 m_NewBufferPerfCounter = 0;

	bool m_DataDiscontinuityFlag = false;

};
