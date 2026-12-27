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
	bool NotifyNewBuffer();
    void Skip(UINT64 frames) { m_NextPosition+=frames; m_DataDiscontinuityFlag=true; }
    UINT32 ReplaySize() const { return m_replayFrames.load(std::memory_order_relaxed); }
    UINT32 PendingFrames() const { return m_pending.load(std::memory_order_acquire) >> 2; }
	bool HasNewBufferWaiting() const { return PendingFrames()!=0; }
	void ResetPending(bool ready)
	{
		m_replayFrames.store(0,std::memory_order_relaxed);
		// Stopped and drained. Keep the current middle slot, drop its contents.
		m_pending.store((m_pending.load() & 3u) | (ready ? 4u : 0u));
		m_expected = m_NextPosition = 0;
		m_DataDiscontinuityFlag = false;
	}

protected:
	RSAsioAudioClient& m_AsioAudioClient;
	std::atomic<bool> m_WaitingForBufferRelease{false};
	UINT64 m_NextPosition = 0;
    std::atomic<UINT32> m_replayFrames{0};

	BYTE* GetBackbufferIfPending(UINT64* outOptionalPerfCounter, bool* outOptionalIsDiscontinuity, UINT64* position = nullptr);

private:
	// Low two bits identify the middle slot. Publish size and slot together
	// so polling never sees a partially written packet or stale timestamps.
	std::atomic<UINT32> m_pending;
	struct Stamp { UINT64 position, time; bool gap; };
	Stamp m_stamp[3]{};
	UINT64 m_expected = 0;

	bool m_DataDiscontinuityFlag = false;

};
