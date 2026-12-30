#pragma once

#include <windows.h>
#include <audioclient.h>
#include "asio.h"
#include "AudioRingBuffer.h"
#include "StreamQueue.h"
#include "StreamVolumeHint.h"
#include "PolyphaseResampler.h"
#include <array>
#include "AudioTiming.h"
#include <cstdint>

#include <string>
#include <thread>
#include <memory>

class WasapiStreamOutput
{
public:
	WasapiStreamOutput() = default;
	WasapiStreamOutput(const WasapiStreamOutput&) = delete;
	WasapiStreamOutput& operator=(const WasapiStreamOutput&) = delete;
	~WasapiStreamOutput();

	bool Initialize(const std::string& deviceName, DWORD sourceSampleRate, DWORD bufferMilliseconds,
		int volumePercent, DWORD maxCallbackFrames, DWORD periodMilliseconds,
		bool adaptiveLatency, bool rawMode, bool statistics, bool autoReconnect);
	void Start();
	void Stop();

	// Single producer per stream, no blocking or allocation.
	void PushFloatInterleaved(const float* interleavedData, DWORD frames, WORD channels);

private:
	friend struct StreamOutputTests;
	void WorkerThread();
	void Discard(uint32_t frames);
	void RunEndpoint();
	void ResetResampler(bool discontinuity = false);
	uint32_t HeldFrames() const;
	void StoreResamplerFrame(size_t frameIndex, float left, float right);
	bool EnsureResamplerWindow();
	float SanitizeSourceSample(float sample);
	void RenderFrames(BYTE* output, UINT32 frames, const WAVEFORMATEX* format);
	bool GetResampledFrame(float& left, float& right);
	bool Direct() const;
	UINT32 InputNeeded(UINT32 frames) const;
	UINT32 PlanRender(UINT32 requested, UINT32 padding, UINT32 period, UINT32 available) const;
	UINT32 SelectPacket(UINT32 requested, UINT32 padding, UINT32 period, UINT32 available, UINT32 needed = UINT32_MAX);
	bool RenderFirBlock(float* output, UINT32 frames);
	void UpdateResampleStep(UINT32 rendered, UINT32 deferredFrames, DWORD now, bool overflow = false, UINT32 queued = UINT32_MAX);

	AudioRingBuffer m_ring;
	std::string m_deviceName;
	std::string m_logLabel = "Stream.Output";
	DWORD m_sourceSampleRate = 0;
	DWORD m_maxCallbackFrames = 0;
	DWORD m_bufferMilliseconds = 15;
	DWORD m_periodMilliseconds = 0;
	int m_volumePercent = 100;
	bool m_adaptiveLatency = false;
	bool m_rawMode = false;
	bool m_initialized = false;

	HANDLE m_stopEvent = nullptr;
	std::thread m_worker;

	PolyphaseResampler m_resampler;
	// A mirrored window for scalar rendering, with room for a contiguous
	// block of new input for the common stereo float path.
	std::array<float, 2 * (PolyphaseResampler::MaxTaps + 1024)> m_firWindow{};
	unsigned m_taps = 81;
	size_t m_firFramesLoaded = 0;
	size_t m_firWindowStart = 0;
	bool m_usingDirectPath = false;
	double m_resamplePhase = 0.0;
	double m_resampleStep = 1.0;
	double m_nominalResampleStep = 1.0;
	StreamClock m_clock;
	StreamQueue m_queue{};
	StreamVolumeHint m_volumeHint;
	UINT32 m_deferredFrames = 0;
	bool m_autoReconnect = true, m_inGap = false, m_blockGap = false, m_newGap = false;
	struct Stats {
		struct Depth {
			double minimum = 1e9, maximum = 0, sum = 0;
			// 0.1 ms through 50 ms, then 1 ms through 1000 ms.
			std::array<uint32_t, 1451> bins{};
			void Observe(double ms);
			double Percentile(unsigned percent, uint64_t blocks) const;
			void Merge(const Depth& other);
		};
		struct Segment {
			Depth reserve, combined;
			std::array<uint64_t, static_cast<size_t>(StreamDecision::Count)> decisions{};
			uint64_t blocks = 0, gaps = 0, missing = 0;
			uint64_t deferred = 0, withheld = 0, empty = 0;
			uint32_t maxDeferred = 0;
			uint32_t minFree = UINT32_MAX;
		} startup, play;
		Segment* active = nullptr;
		uint64_t discarded = 0, retries = 0, direct=0, filtered=0, reconnectLoss=0, primeLoss=0;
		uint64_t paddingCount=0, intervals=0, steadyWrites=0;
		double minPaddingMs=1e9, fillSumMs=0, maxFillMs=0;
		Depth intervalsMs, steady;
		struct Endpoint {
			struct Level { uint32_t target=0, firstStable=UINT32_MAX; double seconds=0; };
			std::array<Level, 8> levels{};
			Level* current = nullptr;
			double total=0, other=0, consumed=0;
			uint64_t reads=0;
			uint32_t failed=0, restored=0;
			uint32_t firstFloor=UINT32_MAX;
			void Record(uint32_t target, uint32_t elapsed, double seconds, bool ramping,
				bool atFloor, bool settled);
			void Report(const std::string& label, uint32_t rate) const;
		} endpoint;
		struct Incident {
			DWORD elapsed;
			UINT32 padding, ready, requested, written;
			double step, arrivalMs;
		};
		std::array<Incident, 8> incidents{};
		unsigned recorded=0;
		double minFillMs=1e9, lastFillMs=0, combinedMs=0;
		DWORD firstFloorMs=UINT32_MAX;
		DWORD volumeHintMs=UINT32_MAX, firstReductionMs=UINT32_MAX;
		AudioTiming render;
	};
	// Producer timing is collected only while stream diagnostics are enabled.
	std::atomic<uint64_t> m_lastSubmit{0};
	uint64_t m_longestSubmit=0;
	std::unique_ptr<Stats> m_stats;
	HANDLE m_ready = nullptr;
	std::atomic<uint32_t> m_prime{0};
    std::atomic<bool> m_accept{false}, m_overflow{false};
    bool m_changed=false, m_trimmed=false;
    unsigned m_lockedBlocks=0;
    DWORD m_sessionStart=0;
	bool m_float = false;
	WORD m_bits = 0, m_validBits = 0;
	uint32_t m_outputSampleRate = 0;
	float m_fadeGain = 0.0f;
	float m_lastOutput[2] = { 0.0f, 0.0f };
	float m_anchor[2]{};
	bool m_low = false;
	uint32_t m_ditherState = 0x9e3779b9u;
};
