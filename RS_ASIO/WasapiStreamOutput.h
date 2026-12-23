#pragma once

#include <windows.h>
#include <audioclient.h>
#include "asio.h"
#include "AudioRingBuffer.h"
#include "StreamQueue.h"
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
	void UpdateResampleStep(UINT32 rendered);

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
	// Two copies of the circular FIR window let Process() read a contiguous span
	// without shifting all stereo frames for every new source frame.
	std::array<float, PolyphaseResampler::MaxTaps * 4> m_firWindow{};
	unsigned m_taps = 81;
	size_t m_firFramesLoaded = 0;
	size_t m_firWindowStart = 0;
	bool m_usingDirectPath = false;
	double m_resamplePhase = 0.0;
	double m_resampleStep = 1.0;
	double m_nominalResampleStep = 1.0;
	StreamClock m_clock;
	StreamQueue m_queue{};
	bool m_autoReconnect = true, m_inGap = false, m_blockGap = false, m_newGap = false;
	struct Stats {
		struct Segment {
			uint32_t minimum = UINT32_MAX, maximum = 0;
			uint64_t sum = 0, blocks = 0, gaps = 0, missing = 0;
			std::array<uint32_t, 501> bins{};
			void Observe(uint32_t frames, uint32_t rate);
			double Percentile(unsigned percent) const;
		} startup, play;
		Segment* active = nullptr;
		uint64_t discarded = 0, retries = 0, direct=0, filtered=0, reconnectLoss=0, primeLoss=0;
        uint64_t lastWake=0, paddingSum=0, paddingCount=0;
        UINT32 minPadding=UINT32_MAX, maxPadding=0;
        AudioTiming render, wake;
	};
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
