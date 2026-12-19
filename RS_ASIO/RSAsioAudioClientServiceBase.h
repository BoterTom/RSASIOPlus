#pragma once

#include "ComBaseUnknown.h"

class RSAsioAudioClient;

template<typename TBaseClientService>
class RSAsioAudioClientServiceBase : public ComBaseUnknown<TBaseClientService>
{
public:
	RSAsioAudioClientServiceBase(RSAsioAudioClient& asioAudioClient, bool isOutput);
	RSAsioAudioClientServiceBase(const RSAsioAudioClientServiceBase&) = delete;
	RSAsioAudioClientServiceBase(RSAsioAudioClientServiceBase&&) = delete;
	virtual ~RSAsioAudioClientServiceBase();

	bool NotifyNewBuffer(); // caller holds the client buffer lock
	bool HasNewBufferWaiting() const;
	void ResetPending(bool ready)
	{
		m_NewBufferWaiting = ready;
		m_NewBufferPerfCounter = 0;
		m_DataDiscontinuityFlag = false;
	}

protected:
	RSAsioAudioClient& m_AsioAudioClient;

	BYTE* GetBackbufferIfPending(UINT64* outOptionalPerfCounter, bool* outOptionalIsDiscontinuity);

private:
	// Buffer state and timestamps share the audio client buffer lock.

	bool m_NewBufferWaiting; // set in ctor
	UINT64 m_NewBufferPerfCounter = 0;

	bool m_DataDiscontinuityFlag = false;

};
