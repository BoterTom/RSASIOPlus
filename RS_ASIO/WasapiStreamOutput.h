#pragma once

#include <windows.h>
#include <audioclient.h>
#include "asio.h"
#include "AudioRingBuffer.h"
#include "StreamQueue.h"
#include "PolyphaseResampler.h"
#include <array>
#include <cstdint>

#include <string>
#include <thread>
#include <vector>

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

	// Called only by the ASIO callback. These methods do not block or allocate.
	void PushFromAudio(const BYTE* interleavedData, ASIOSampleType sampleType,
		DWORD frames, WORD channels, WORD blockAlign);
	void PushFloatInterleaved(const float* interleavedData, DWORD frames, WORD channels);

private:
	void WorkerThread();
	void RunEndpoint();
	void ResetResampler();
	void StoreResamplerFrame(size_t frameIndex, float left, float right);
	bool EnsureResamplerWindow();
	float SanitizeSourceSample(float sample);
	void RenderFrames(BYTE* output, UINT32 frames, const WAVEFORMATEX* format);
	bool GetResampledFrame(float& left, float& right);
	void UpdateResampleStep(UINT32 rendered);

	AudioRingBuffer m_ring;
	std::vector<float> m_conversionScratch;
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
	// without shifting 129 stereo frames for every new source frame.
	std::array<float, PolyphaseResampler::TapCount * 4> m_firWindow{};
	size_t m_firFramesLoaded = 0;
	size_t m_firWindowStart = 0;
	bool m_usingDirectPath = false;
	double m_resamplePhase = 0.0;
	double m_resampleStep = 1.0;
	double m_nominalResampleStep = 1.0;
	StreamClock m_clock;
	StreamQueue m_queue{};
	bool m_autoReconnect = true, m_statistics = true, m_inGap = false;
	uint32_t m_minReserve = UINT32_MAX;
	uint64_t m_sumReserve = 0, m_blocks = 0, m_gaps = 0, m_observedUnderrunFrames = 0;
	uint32_t m_outputSampleRate = 0;
	float m_fadeGain = 0.0f;
	float m_lastOutput[2] = { 0.0f, 0.0f };
	bool m_wasUnderrun = true;
	uint32_t m_ditherState = 0x9e3779b9u;
	uint64_t m_clippedSamples = 0;
	uint64_t m_nonFiniteSamples = 0;
	uint64_t m_underrunFrames = 0;
	uint64_t m_recoveredFrames = 0;
};
