#pragma once

#include <atomic>
#include "AudioTiming.h"

#include "ComBaseUnknown.h"

#include <memory>
#include <string>
#include <mutex>
#include <thread>

class IAsioBufferSwitchListener
{
public:
	virtual bool OnAsioBufferSwitch(unsigned buffIdx, unsigned syncGeneration) = 0;
    virtual bool IsCapture() const = 0;
};

class AsioSharedHost : public ComBaseUnknown<IUnknown>
{
public:
	AsioSharedHost(const CLSID& clsid, const std::string& asioDllPath);
	AsioSharedHost(const AsioSharedHost&) = delete;
	AsioSharedHost(AsioSharedHost&&) = delete;
	virtual ~AsioSharedHost();

	bool IsValid() const;
    bool IsSetup() const { return m_IsSetup; }
    auto LockSetup() { return std::unique_lock<std::recursive_mutex>(m_StartStopMutex); }
    bool Matches(REFCLSID id,const std::string& path) const { return m_clsid==id && path==m_AsioDllPath; }
    void RequestChannels(bool output,unsigned base,unsigned count);
    struct Output { ASIOBufferInfo* buffer; size_t bytes; };
    const std::vector<Output>& Outputs() const { return m_outputs; }
    static void ClearOutputs(const std::vector<Output>& outputs, unsigned index);
    long InputLatency() const { return m_inputLatency.load(std::memory_order_acquire); }
    // Read while holding LockSetup(). A negative value means no valid estimate.
    long SetupLatency(bool output) const {
        const auto input=InputLatency();
        return output && input>=0 ? m_outputLatency : input;
    }
    unsigned SyncGeneration() const { return m_syncGeneration.load(std::memory_order_relaxed); }
    void RefreshLatencyIfNeeded(bool fromCapture=false);
    void DrainCallbacks() const;
	IAsioDriver* GetDriver() { return m_Driver; }
	const bool GetIsAsio4All() const { return m_AsioDllIsAsio4all; }

	const std::string& GetAsioDllPath() const { return m_AsioDllPath; }

	enum ResamplingMode
	{
		ResamplingMode_Disabled,
		ResamplingMode_Always,
		ResamplingMode_Auto,
	};

	ASIOError SetSamplerate(const DWORD rate);
	void SetResamplingMode(ResamplingMode mode) { m_ResamplingMode = mode; }
	ResamplingMode GetResamplingMode() const { return m_ResamplingMode; }
	DWORD GetAsioSampleRate() const { return m_AsioSampleRate; }
	ASIOError Setup(const WAVEFORMATEX& format, const DWORD bufferDurationFrames);
	void Reset();

	ASIOError Start();

	void Stop();
	bool GetPreferredBufferSize(DWORD& outBufferSizeFrames) const;
	bool ClampBufferSizeToLimits(DWORD& inOutBufferSizeFrames) const;

	void AddBufferSwitchListener(IAsioBufferSwitchListener* listener);
	void RemoveBufferSwitchListener(IAsioBufferSwitchListener* listener);

	bool IsWaveFormatSupported(const WAVEFORMATEX& format, bool output, unsigned firstAsioChannel, unsigned numAsioChannels) const;

	UINT32 GetBufferNumFrames() const;
	bool GetLatencyTime(REFERENCE_TIME& in, REFERENCE_TIME& out);

	ASIOBufferInfo* GetOutputBuffer(unsigned channel);
	ASIOBufferInfo* GetInputBuffer(unsigned channel);
	const ASIOChannelInfo* GetOutputChannelInfo(unsigned channel) const;
	const ASIOChannelInfo* GetInputChannelInfo(unsigned channel) const;
	unsigned GetNumInputChannels() const { return m_AsioInChannelInfo.size(); }
	unsigned GetNumOutputChannels() const { return m_AsioOutChannelInfo.size(); }

private:
	void DisplayCurrentError() const;

	void __cdecl AsioCalback_bufferSwitch(long doubleBufferIndex, ASIOBool directProcess);
	void __cdecl AsioCalback_sampleRateDidChange(ASIOSampleRate sRate);
	long __cdecl AsioCalback_asioMessage(long selector, long value, void* message, double* opt);
	ASIOTime* __cdecl AsioCalback_bufferSwitchTimeInfo(ASIOTime* params, long doubleBufferIndex, ASIOBool directProcess);

	HMODULE m_Module = nullptr;
	IAsioDriver* m_Driver = nullptr;
	std::atomic<ULONG> m_StartCount{ 0 };
	std::recursive_mutex m_StartStopMutex;
    CLSID m_clsid{};
    std::atomic<bool> m_invalid{false};
    std::atomic<unsigned> m_syncGeneration{0};
    // ASIO reports nonnegative frame counts. Publish validity and latency together.
    static constexpr long LatencyPending=-2, LatencyUnknown=-1;
    std::atomic<long> m_inputLatency{LatencyUnknown};
    long m_outputLatency=LatencyUnknown;
    bool ReadLatencies();
	bool m_PostOutputReady = false;
	std::atomic<bool> m_IsSetup{false}, m_rateChanged{false};
	bool m_debug = false;
	WAVEFORMATEXTENSIBLE m_CurrentWaveFormat;

	TrampolineToMethod<decltype(ASIOCallbacks::bufferSwitch)> m_Trampoline_bufferSwitch;
	TrampolineToMethod<decltype(ASIOCallbacks::sampleRateDidChange)> m_Trampoline_sampleRateDidChange;
	TrampolineToMethod<decltype(ASIOCallbacks::asioMessage)> m_Trampoline_asioMessage;
	TrampolineToMethod<decltype(ASIOCallbacks::bufferSwitchTimeInfo)> m_Trampoline_bufferSwitchTimeInfo;
	ASIOCallbacks m_AsioCallbacks;

	UINT32 m_NumBufferFrames = 0;
	std::vector<ASIOBufferInfo> m_AsioBuffers;
	std::vector<ASIOChannelInfo> m_AsioInChannelInfo;
	std::vector<ASIOChannelInfo> m_AsioOutChannelInfo;
	using Plan = std::vector<IAsioBufferSwitchListener*>;
    Plan m_plans[2];
    std::atomic<unsigned> m_currentPlan{0}, m_readers{0};
    void Publish(unsigned next);
    std::vector<Output> m_outputs;
    std::vector<unsigned> m_lookup;
    std::vector<unsigned char> m_requested;
	std::mutex m_AsioMutex;
	std::optional<ASIOSampleRate> m_SampleRateRestore;
	ResamplingMode m_ResamplingMode = ResamplingMode_Auto;
	std::atomic<DWORD> m_AsioSampleRate{0};

	AudioTiming m_timing;

	std::string m_DriverName;
	std::string m_AsioDllPath;
	bool m_AsioDllIsAsio4all = false;
};
