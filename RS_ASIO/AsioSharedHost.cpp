#include "stdafx.h"

#include <cmath>
#include <thread>

#include "AsioSharedHost.h"
#include "AudioStrings.h"


typedef HRESULT(STDAPICALLTYPE * fnPtrDllGetClassObject)(REFCLSID rClsID, REFIID riid, void **pv);

AsioSharedHost::AsioSharedHost(const CLSID& clsid, const std::string& asioDllPath)
	: m_clsid(clsid)
	, m_debug(rslog::DebugEnabled())
	, m_Trampoline_bufferSwitch(*this, &AsioSharedHost::AsioCalback_bufferSwitch)
	, m_Trampoline_sampleRateDidChange(*this, &AsioSharedHost::AsioCalback_sampleRateDidChange)
	, m_Trampoline_asioMessage(*this, &AsioSharedHost::AsioCalback_asioMessage)
	, m_Trampoline_bufferSwitchTimeInfo(*this, &AsioSharedHost::AsioCalback_bufferSwitchTimeInfo)
	, m_AsioDllPath(asioDllPath)
{
	RS_INFO << "Creating AsioSharedHost - dll: " << m_AsioDllPath << std::endl;

	m_AsioCallbacks.bufferSwitch = m_Trampoline_bufferSwitch.GetFuncPtr();
	m_AsioCallbacks.sampleRateDidChange = m_Trampoline_sampleRateDidChange.GetFuncPtr();
	m_AsioCallbacks.asioMessage = m_Trampoline_asioMessage.GetFuncPtr();
	m_AsioCallbacks.bufferSwitchTimeInfo = m_Trampoline_bufferSwitchTimeInfo.GetFuncPtr();
	if (!m_AsioCallbacks.bufferSwitch || !m_AsioCallbacks.sampleRateDidChange ||
		!m_AsioCallbacks.asioMessage || !m_AsioCallbacks.bufferSwitchTimeInfo) return;

	m_Module.reset(LoadLibraryW(AudioWide(asioDllPath).c_str()));
	if (!m_Module)
	{
		RS_ERROR << "Failed to load ASIO driver " << m_AsioDllPath << std::endl;
		return;
	}

	auto fn = reinterpret_cast<fnPtrDllGetClassObject>(GetProcAddress(m_Module.get(), "DllGetClassObject"));
	if (!fn)
	{
		RS_ERROR << "Missing DllGetClassObject in ASIO driver " << m_AsioDllPath << std::endl;
		return;
	}

	IClassFactory* factory = nullptr;
	if (FAILED(fn(clsid, __uuidof(IClassFactory), (void**)&factory)) || !factory)
	{
		RS_ERROR << "Failed to get class factory " << clsid << " from ASIO driver " << m_AsioDllPath << std::endl;
		return;
	}
	ScopedInterface<IClassFactory> owner(factory);
	IAsioDriver* driver = nullptr;
	const HRESULT hr = owner->CreateInstance(nullptr, clsid, (void**)&driver);
	owner.reset();
	if (FAILED(hr) || !driver)
	{
		RS_ERROR << "Failed to create instance of ASIO driver " << clsid << " " << m_AsioDllPath << std::endl;
		return;
	}

	m_Driver.reset(driver);
	if (m_Driver->init(GetGameWindow()) == ASIOFalse)
	{
		DisplayCurrentError();
		m_Driver.reset();
		return;
	}

	std::string pathLowercase = asioDllPath;
	std::transform(pathLowercase.begin(), pathLowercase.end(), pathLowercase.begin(),
		[](unsigned char c) { return std::tolower(c); });
	m_AsioDllIsAsio4all = pathLowercase.find("asio4all.dll") != std::string::npos;
	if (m_AsioDllIsAsio4all)
	{
		RS_INFO << "  info: asio4all detected" << std::endl;
	}

	auto readChannels = [&](std::vector<ASIOChannelInfo>& channels, long count, ASIOBool input) {
		channels.resize(count);
		RS_INFO << "  ASIO " << (input ? "input" : "output") << " channels info:" << std::endl;
		for (long i = 0; i < count; ++i)
		{
			auto& ci = channels[i];
			ci.channel = i;
			ci.isInput = input;
			if (m_Driver->getChannelInfo(&ci) != ASE_OK) return false;
			ci.name[sizeof(ci.name) - 1] = 0;
			RS_INFO << "    " << i << " - active: " << ci.isActive << ", channel: " << ci.channel
				<< ", group: " << ci.channelGroup << ", isInput: " << ci.isInput
				<< ", type: " << ci.type << ", name: " << ci.name << std::endl;
		}
		return true;
	};

	long inputs = 0, outputs = 0;
	if (m_Driver->getChannels(&inputs, &outputs) != ASE_OK ||
		inputs < 0 || outputs < 0 || inputs > 65535 || outputs > 65535 ||
		!readChannels(m_AsioInChannelInfo, inputs, ASIOTrue) ||
		!readChannels(m_AsioOutChannelInfo, outputs, ASIOFalse))
	{
		DisplayCurrentError();
		m_AsioInChannelInfo.clear();
		m_AsioOutChannelInfo.clear();
		m_Driver.reset();
	}
}

AsioSharedHost::~AsioSharedHost()
{
	RS_INFO << "Destroying AsioSharedHost - dll: " << m_AsioDllPath << std::endl;
	if (m_Driver) Reset();
}

bool AsioSharedHost::IsValid() const
{
	return m_Driver != nullptr && !m_invalid.load(std::memory_order_acquire);
}

static bool ValidSampleRate(ASIOSampleRate rate)
{
	return rate >= 8000 && rate <= 384000;
}

// Interfaces that are locked to 44.1 kHz can still be used by running the game
// natively at that rate, so point the user at the option instead of failing silently.
static void LogGameSampleRateHint(IAsioDriver* driver, const DWORD rate)
{
	static std::atomic<bool> logged{false};
	if (rate != 48000 || logged.load() || driver->canSampleRate(44100.0) != ASE_OK || logged.exchange(true))
		return;
	RS_ERROR << "  could not use 48000 Hz, but the driver reports 44100 Hz support;"
		" set GameSampleRate44100=true under [Config] in RS_ASIO.ini" << std::endl;
}

ASIOError AsioSharedHost::SetSamplerate(const DWORD rate)
{
	std::lock_guard<std::recursive_mutex> lifecycleGuard(m_StartStopMutex);
	if (!IsValid())
		return ASE_NotPresent;

	ASIOSampleRate asioSampleRate = 0.0;
	if (m_Driver->getSampleRate(&asioSampleRate) != ASE_OK || !ValidSampleRate(asioSampleRate))
	{
		DisplayCurrentError();
		return ASE_HWMalfunction;
	}
	const DWORD currentRate = (DWORD)std::lround(asioSampleRate);

	if (m_IsSetup)
	{
		if (currentRate != m_AsioSampleRate)
		{
			m_rateChanged = true;
			Invalidate();
			return ASE_HWMalfunction;
		}
		return IsValid() ? ASE_OK : ASE_NotPresent;
	}

	DWORD targetRate = rate;
	if (m_ResamplingMode == ResamplingMode_Always)
	{
		if (currentRate != rate)
		{
			RS_INFO << std::dec << "  ResamplingMode=Always; keeping current driver rate " << currentRate << " Hz with resampling" << std::endl;
		}
		targetRate = currentRate;
	}
	else if (m_ResamplingMode == ResamplingMode_Auto && m_Driver->canSampleRate((ASIOSampleRate)rate) != ASE_OK)
	{
		if (m_Driver->canSampleRate((ASIOSampleRate)currentRate) == ASE_OK)
		{
			RS_INFO << std::dec << "  Driver does not support " << rate << " Hz; falling back to current driver rate " << currentRate << " Hz with resampling" << std::endl;
			targetRate = currentRate;
		}
	}

	if (currentRate != targetRate)
	{
		const ASIOSampleRate targetSampleRate = (ASIOSampleRate)targetRate;

		RS_INFO << std::dec << "  Switching sample rate from " << currentRate << " to " << targetRate << "..." << std::endl;
		if (m_Driver->setSampleRate(targetSampleRate) != ASE_OK)
		{
			DisplayCurrentError();
			if (m_ResamplingMode != ResamplingMode_Disabled)
			{
				RS_INFO << "  Failed to set " << targetRate << " Hz; keeping current driver rate " << currentRate << " Hz with resampling..." << std::endl;
				m_AsioSampleRate = currentRate;
				return ASE_OK;
			}
			LogGameSampleRateHint(m_Driver.get(), rate);
			return ASE_HWMalfunction;
		}
		else
		{
			// save previously selected sample rate so that we can restore it later
			if (!m_SampleRateRestore) m_SampleRateRestore = asioSampleRate;
		}

		// Many drivers switch synchronously. Wait for stable readings on asynchronous ones.
		const auto started = GetTickCount();
		unsigned stable = 0;
		do
		{
			Sleep(25);
			const bool ready = m_Driver->getSampleRate(&asioSampleRate) == ASE_OK &&
				std::abs(asioSampleRate - targetSampleRate) < 0.5;
			stable = ready ? stable + 1 : 0;
		} while (stable < 3 && GetTickCount() - started < 5000);
		if (stable < 3) return ASE_HWMalfunction;
	}
	m_AsioSampleRate = targetRate;

	return ASE_OK;
}

ASIOError AsioSharedHost::Setup(const WAVEFORMATEX& format, const DWORD bufferDurationFrames)
{
	std::lock_guard<std::recursive_mutex> lifecycleGuard(m_StartStopMutex);
	RS_INFO << __FUNCTION__ << " - startCount: " << m_StartCount << std::endl;

	if (!IsValid())
		return ASE_NotPresent;

	if (m_IsSetup)
	{
		// Clients convert their own sample formats. Only timing is shared.
		if (format.nSamplesPerSec != m_gameSampleRate)
		{
			RS_ERROR << "  game sample rate differs from the active host." << std::endl;
			return ASE_InvalidMode;
		}

		if (bufferDurationFrames != m_NumBufferFrames)
		{
			RS_ERROR << "  buffer duration is different from a previous call to Setup()." << std::endl;
			return ASE_InvalidMode;
		}
	}
	else
	{
		// Ensure ASIO sample rate is correct
		ASIOSampleRate asioSampleRate = 0;
		if (m_Driver->getSampleRate(&asioSampleRate) != ASE_OK || !ValidSampleRate(asioSampleRate))
		{
			DisplayCurrentError();
			return ASE_HWMalfunction;
		}
		const DWORD actualAsioRate = (DWORD)std::lround(asioSampleRate);
		const DWORD expectedAsioRate = m_AsioSampleRate ? m_AsioSampleRate.load() : format.nSamplesPerSec;
		if (actualAsioRate != expectedAsioRate && actualAsioRate != format.nSamplesPerSec)
		{
			RS_ERROR << std::dec << "  Current sample rate is " << actualAsioRate << " which is not the expected " << expectedAsioRate << std::endl;
			return ASE_InvalidMode;
		}
		m_AsioSampleRate = actualAsioRate;
		if (m_AsioSampleRate != format.nSamplesPerSec)
		{
			RS_INFO << std::dec << "  ASIO running at " << m_AsioSampleRate << " Hz (host format is " << format.nSamplesPerSec << " Hz - real-time resampling enabled)" << std::endl;
		}

		// check if driver wants to be notified about output being ready
		m_PostOutputReady = (m_Driver->outputReady() == ASE_OK);
		RS_INFO << "  post output ready: " << m_PostOutputReady << std::endl;

		// get buffer info
		long minAsioBufferFrames = 0;
		long maxAsioBufferFrames = 0;
		long preferredAsioBufferFrames = 0;
		long asioBufferGranularity = 0;
		if (m_Driver->getBufferSize(&minAsioBufferFrames, &maxAsioBufferFrames, &preferredAsioBufferFrames, &asioBufferGranularity) != ASE_OK)
		{
			DisplayCurrentError();
			return ASE_HWMalfunction;
		}

		RS_INFO << std::dec << "  ASIOBufferSize - min: " << minAsioBufferFrames << " max: " << maxAsioBufferFrames << " preferred: " << preferredAsioBufferFrames << " granularity: " << asioBufferGranularity << std::endl;

		// create the buffers
        const unsigned outputs=GetNumOutputChannels(), total=outputs+GetNumInputChannels();
        m_outputs.clear();
        m_outputs.reserve(outputs);
        m_AsioBuffers.reserve(total);
        m_lookup.resize(total);
        auto create = [&](bool selected) {
            m_AsioBuffers.clear();
            std::fill(m_lookup.begin(),m_lookup.end(),UINT_MAX);
            for (unsigned i=0;i<total;++i) {
                if (selected && !m_requested[i]) continue;
                const bool input=i>=outputs;
                const unsigned ch=input?i-outputs:i;
                const auto& info=input?m_AsioInChannelInfo[ch]:m_AsioOutChannelInfo[ch];
                if (!GetAsioSampleTypeNumBytes(info.type)) continue;
                m_lookup[i]=unsigned(m_AsioBuffers.size());
                m_AsioBuffers.push_back({input ? ASIOTrue : ASIOFalse, long(ch), {nullptr,nullptr}});
            }
            return !m_AsioBuffers.empty() && m_Driver->createBuffers(m_AsioBuffers.data(),
                long(m_AsioBuffers.size()),long(bufferDurationFrames),&m_AsioCallbacks)==ASE_OK;
        };
        const bool selected=!m_requested.empty() && !m_AsioDllIsAsio4all;
        if (!create(selected) && (!selected || !IsValid() || !create(false))) {
            DisplayCurrentError();
            m_AsioBuffers.clear();
            return ASE_HWMalfunction;
        }
		// Validate the returned routes before trusting a driver-supplied index.
		for (unsigned i = 0; i < total; ++i)
		{
			if (m_lookup[i] == UINT_MAX) continue;
			auto& buf = m_AsioBuffers[m_lookup[i]];
			const bool input = i >= outputs;
			if (!buf.buffers[0] || !buf.buffers[1] || bool(buf.isInput) != input ||
				buf.channelNum != long(input ? i - outputs : i))
			{
				if (m_Driver->disposeBuffers() != ASE_OK) Invalidate();
				m_outputs.clear();
				m_AsioBuffers.clear();
				return ASE_HWMalfunction;
			}
			if (!input)
				m_outputs.push_back({&buf, size_t(bufferDurationFrames) * GetAsioSampleTypeNumBytes(m_AsioOutChannelInfo[i].type)});
		}
		m_NumBufferFrames = (UINT32)bufferDurationFrames;
		m_gameSampleRate = format.nSamplesPerSec;
		m_IsSetup = true;
		if (!IsValid()) return ASE_NotPresent;
		ReadLatencies();
		RS_INFO << "  Active ASIO buffers: " << m_outputs.size() << " out, " << m_AsioBuffers.size()-m_outputs.size() << " in" << std::endl;
	}

	return IsValid() ? ASE_OK : ASE_NotPresent;
}

void AsioSharedHost::Reset()
{
	std::lock_guard<std::recursive_mutex> lifecycleGuard(m_StartStopMutex);
	if (!m_IsSetup && !m_SampleRateRestore && !m_AsioSampleRate) return;

	if (m_StartCount.exchange(0, std::memory_order_acq_rel) > 0 && m_Driver->stop() != ASE_OK)
	{
		Invalidate();
		DisplayCurrentError();
	}

	DrainCallbacks();
	std::lock_guard<std::mutex> guard(m_AsioMutex);
	if (m_IsSetup.exchange(false) && m_Driver->disposeBuffers() != ASE_OK)
	{
		Invalidate();
		DisplayCurrentError();
	}
	m_AsioBuffers.clear();
	m_outputs.clear();
	m_lookup.clear();
	m_inputLatency = LatencyUnknown;
	m_gameSampleRate = 0;
	m_NumBufferFrames = 0;
	m_AsioSampleRate = 0;

	// restore sample rate
	if (m_rateChanged.exchange(false)) m_SampleRateRestore.reset();
	if (m_SampleRateRestore.has_value())
	{
		RS_INFO << "Restoring previously set sample rate" << std::endl;
		if (m_Driver->setSampleRate(m_SampleRateRestore.value()) != ASE_OK)
		{
			DisplayCurrentError();
		}
		m_SampleRateRestore.reset();
	}
}

ASIOError AsioSharedHost::Start()
{
	std::lock_guard<std::recursive_mutex> lifecycleGuard(m_StartStopMutex);
	RS_INFO << __FUNCTION__ << " - enter startCount: " << m_StartCount << std::endl;

	if (!IsValid() || !m_IsSetup)
		return ASE_NotPresent;

	if (m_StartCount.load(std::memory_order_relaxed) == 0)
	{
		if (m_debug)
		{
			m_timing = {};
			m_timing.Init();
			m_syncAtStart = SyncGeneration();
			m_overloads = 0;
			m_resetRequests = 0;
		}
		// Publish the started state before the driver can issue its first callback.
		// Roll it back if the driver refuses to start.
		++m_StartCount;
		RS_INFO << "  Starting ASIO stream..." << std::endl;
		if (m_Driver->start() != ASE_OK)
		{
			--m_StartCount;
			DrainCallbacks();
			RS_ERROR << "  Failed to start ASIO stream" << std::endl;
			DisplayCurrentError();
			return ASE_HWMalfunction;
		}
	}
	else
		++m_StartCount;

	// start() can synchronously report a reset or a clock change.
	if (!IsValid())
	{
		Stop();
		return ASE_NotPresent;
	}

	RS_INFO << __FUNCTION__ << " - leave startCount: " << m_StartCount << std::endl;

	return ASE_OK;
}

ASIOError AsioSharedHost::Stop()
{
	std::lock_guard<std::recursive_mutex> lifecycleGuard(m_StartStopMutex);

	RS_INFO << __FUNCTION__ << " - enter startCount: " << m_StartCount << std::endl;

	if (m_StartCount == 0)
	{
		RS_ERROR << __FUNCTION__ << " - too many stop calls!" << std::endl;
		return ASE_InvalidMode;
	}
	ASIOError status = ASE_OK;
	if (--m_StartCount == 0)
	{
		RS_INFO << __FUNCTION__ << " - stopping ASIO stream" << std::endl;
		status = m_Driver->stop();
		if (status != ASE_OK)
		{
			Invalidate();
			RS_ERROR << "  Failed to stop ASIO stream" << std::endl;
			DisplayCurrentError();
		}
		DrainCallbacks();
		if (m_debug)
		{
			RS_INFO << std::dec << "ASIO notifications: overloads " << m_overloads.load()
				<< ", resync requests " << SyncGeneration() - m_syncAtStart
				<< ", reset requests " << m_resetRequests.load() << std::endl;
			LARGE_INTEGER freq{};
			if (m_timing.count && QueryPerformanceFrequency(&freq))
			{
				const double us = 1e6 / freq.QuadPart;
				RS_INFO << "ASIO callback avg/max " << m_timing.ticks * us / m_timing.count
					<< "/" << m_timing.longest * us << " us, blocks " << m_timing.count << ", p50/95/99/99.9 us (cap 2100) " << m_timing.Quantile(500) << "/" << m_timing.Quantile(950) << "/" << m_timing.Quantile(990) << "/" << m_timing.Quantile(999) << std::endl;
			}
		}
	}

	RS_INFO << __FUNCTION__ << " - leave startCount: " << m_StartCount << std::endl;
	return status;
}

bool AsioSharedHost::GetPreferredBufferSize(DWORD& outBufferSizeFrames) const
{
	if (!IsValid())
		return false;

	if (m_IsSetup)
	{
		outBufferSizeFrames = m_NumBufferFrames;
		return true;
	}

	// get buffer info
	long minAsioBufferFrames = 0;
	long maxAsioBufferFrames = 0;
	long preferredAsioBufferFrames = 0;
	long asioBufferGranularity = 0;
	if (m_Driver->getBufferSize(&minAsioBufferFrames, &maxAsioBufferFrames, &preferredAsioBufferFrames, &asioBufferGranularity) != ASE_OK)
	{
		DisplayCurrentError();
		return false;
	}

	if (minAsioBufferFrames < 0 || preferredAsioBufferFrames <= 0 ||
		preferredAsioBufferFrames < minAsioBufferFrames || preferredAsioBufferFrames > maxAsioBufferFrames) return false;
	outBufferSizeFrames = (DWORD)preferredAsioBufferFrames;

	return true;
}

bool AsioSharedHost::SelectBufferSize(DWORD& frames, bool roundDown) const
{
	if (!IsValid())
		return false;

	// get buffer info
	long minAsioBufferFrames = 0;
	long maxAsioBufferFrames = 0;
	long preferredAsioBufferFrames = 0;
	long asioBufferGranularity = 0;
	if (m_Driver->getBufferSize(&minAsioBufferFrames, &maxAsioBufferFrames, &preferredAsioBufferFrames, &asioBufferGranularity) != ASE_OK)
	{
		DisplayCurrentError();
		return false;
	}

	if (minAsioBufferFrames<=0 || maxAsioBufferFrames<minAsioBufferFrames || asioBufferGranularity< -1)
	{
		return false;
	}

	const uint64_t minimum = (uint64_t)minAsioBufferFrames;
	const uint64_t maximum = (uint64_t)maxAsioBufferFrames;
	uint64_t requested = std::clamp<uint64_t>(frames, minimum, maximum);

	if (!asioBufferGranularity && roundDown)
	{
		// No selectable step was reported. Only recommend a known driver setting.
		if (preferredAsioBufferFrames < minAsioBufferFrames || preferredAsioBufferFrames > maxAsioBufferFrames)
			return false;
		requested = preferredAsioBufferFrames;
	}
	else if (asioBufferGranularity > 1)
	{
		const uint64_t step = (uint64_t)asioBufferGranularity;
		const uint64_t offset = requested - minimum;
		const uint64_t roundedOffset = ((offset + (roundDown ? 0 : step - 1)) / step) * step;
		const uint64_t maxOffset = maximum - minimum;
		requested = minimum + (std::min)(roundedOffset, (maxOffset / step) * step);
	}
	else if (asioBufferGranularity == -1)
	{
		uint64_t powerOfTwo = 1;
		while (powerOfTwo < requested && powerOfTwo <= maximum / 2)
			powerOfTwo <<= 1;
		if (roundDown && powerOfTwo > requested && powerOfTwo / 2 >= minimum)
			powerOfTwo >>= 1;
		if (powerOfTwo < minimum || powerOfTwo > maximum)
			return false;
		requested = powerOfTwo;
	}

	frames = (DWORD)requested;
	return true;
}

void AsioSharedHost::RequestChannels(bool output,unsigned base,unsigned count)
{
    const unsigned limit=output?GetNumOutputChannels():GetNumInputChannels();
    if (base>=limit) return;
    m_requested.resize(GetNumOutputChannels()+GetNumInputChannels());
    const auto offset=(output?0:GetNumOutputChannels())+base;
    std::fill_n(m_requested.begin()+offset,(std::min)(count,limit-base),1);
}

// Only control threads wait. Two plans keep the callback independent of device
// enumeration, and make removal allocation-free even during teardown.
void AsioSharedHost::DrainCallbacks() const
{
    while (m_readers.load()!=0) std::this_thread::yield();
}

void AsioSharedHost::Publish(unsigned next)
{
    m_currentPlan.store(next);
    DrainCallbacks();
}

// The driver can stop issuing buffer callbacks immediately after a reset.
// Protect listener lifetimes exactly as in bufferSwitch, without taking a lock.
void AsioSharedHost::Invalidate()
{
	++m_readers;
	if (!m_invalid.exchange(true))
	{
		for (auto* listener : m_plans[m_currentPlan.load()])
			listener->OnAsioInvalidated();
	}
	--m_readers;
}

void AsioSharedHost::AddBufferSwitchListener(IAsioBufferSwitchListener* listener)
{
    std::lock_guard<std::mutex> guard(m_AsioMutex);
    const auto index=m_currentPlan.load();
    auto& next=m_plans[index^1];
    next=m_plans[index];
    next.insert(listener->IsCapture()?next.begin():next.end(),listener);
    Publish(index^1);
}

void AsioSharedHost::RemoveBufferSwitchListener(IAsioBufferSwitchListener* listener)
{
    std::lock_guard<std::mutex> guard(m_AsioMutex);
    const auto index=m_currentPlan.load();
    const auto& current=m_plans[index];
    if (std::find(current.begin(),current.end(),listener)==current.end()) return;
    auto& next=m_plans[index^1];
    next.clear();
    for (auto p : current) if (p!=listener) next.push_back(p);
    Publish(index^1);
}

bool AsioSharedHost::IsWaveFormatSupported(const WAVEFORMATEX& format, bool output, unsigned firstAsioChannel, unsigned numAsioChannels) const
{
	if (!IsValid())
		return false;

	long numInputChannels = 0;
	long numOutputChannels = 0;
	if (m_Driver->getChannels(&numInputChannels, &numOutputChannels) != ASE_OK ||
		numInputChannels < 0 || numOutputChannels < 0 || numInputChannels > 65535 || numOutputChannels > 65535)
	{
		RS_ERROR << "  ASIO: failed to obtain number of channels" << std::endl;
		return false;
	}

	// basic format checks
	if (format.wFormatTag != WAVE_FORMAT_PCM && format.wFormatTag != WAVE_FORMAT_IEEE_FLOAT && format.wFormatTag != WAVE_FORMAT_EXTENSIBLE)
	{
		RS_ERROR << "  unknown wFormatTag: " << format.wFormatTag << std::endl;
		return false;
	}

	// check channels
	const unsigned maxChannels = output ? numOutputChannels : numInputChannels;
	if (firstAsioChannel >= maxChannels || !numAsioChannels || !format.nChannels || format.nChannels > 2)
	{
		RS_ERROR << "  no valid channels" << std::endl;
		return false;
	}
	const unsigned available = maxChannels - firstAsioChannel;
	const unsigned actualMaxUsedChannel = firstAsioChannel + (std::min)(numAsioChannels, available);
	if (numAsioChannels > available)
	{
		RS_INFO << "  WARNING: requested " << numAsioChannels << " channels, only " << available
			<< " available starting at " << firstAsioChannel << std::endl;
	}

	// check sample rate
	if (!ValidSampleRate(format.nSamplesPerSec))
	{
		RS_ERROR << "  invalid sample rate: " << format.nSamplesPerSec << std::endl;
		return false;
	}
	if (m_ResamplingMode == ResamplingMode_Always)
	{
		ASIOSampleRate currentAsioRate = 0.0;
		if (m_Driver->getSampleRate(&currentAsioRate) == ASE_OK && ValidSampleRate(currentAsioRate))
		{
			const DWORD currentRate = (DWORD)std::lround(currentAsioRate);
			if (currentRate != format.nSamplesPerSec)
			{
				RS_INFO << "  ResamplingMode=Always; " << currentRate << " Hz resampling will be used for requested " << format.nSamplesPerSec << " Hz" << std::endl;
			}
		}
		else if (m_Driver->canSampleRate((ASIOSampleRate)format.nSamplesPerSec) != ASE_OK)
		{
			RS_ERROR << "  unsupported sample rate: " << format.nSamplesPerSec << std::endl;
			LogGameSampleRateHint(m_Driver.get(), format.nSamplesPerSec);
			return false;
		}
	}
	else if (m_Driver->canSampleRate((ASIOSampleRate)format.nSamplesPerSec) != ASE_OK)
	{
		ASIOSampleRate currentAsioRate = 0.0;
		if (m_ResamplingMode == ResamplingMode_Auto && m_Driver->getSampleRate(&currentAsioRate) == ASE_OK && ValidSampleRate(currentAsioRate))
		{
			RS_INFO << "  sample rate " << format.nSamplesPerSec << " Hz not natively supported by ASIO driver; " << (DWORD)std::lround(currentAsioRate) << " Hz resampling will be used" << std::endl;
		}
		else
		{
			RS_ERROR << "  unsupported sample rate: " << format.nSamplesPerSec << std::endl;
			LogGameSampleRateHint(m_Driver.get(), format.nSamplesPerSec);
			return false;
		}
	}

	// check bit depth
	if ((format.wBitsPerSample % 8) != 0)
	{
		RS_ERROR << "  bad wBitsPerSample: " << format.wBitsPerSample << std::endl;
		return false;
	}
	const std::vector<ASIOChannelInfo>& channelInfo = output ? m_AsioOutChannelInfo : m_AsioInChannelInfo;

	// Each cached route has its own sample type and converter.
	if (size_t(actualMaxUsedChannel) > channelInfo.size()) return false;
	for (size_t i = firstAsioChannel; i < size_t(actualMaxUsedChannel); ++i)
		if (!GetAsioSampleTypeNumBytes(channelInfo[i].type)) return false;

	// block align sanity check
	const WORD expectedBlockAlign = (format.wBitsPerSample / 8) * format.nChannels;
	if (format.nBlockAlign != expectedBlockAlign)
	{
		RS_ERROR << "  unexpected nBlockAlign: " << format.nBlockAlign << " | expected: " << expectedBlockAlign << std::endl;
		return false;
	}

	// nAvgBytesPerSec sanity check
	const DWORD expectedBytesPerSec = format.nBlockAlign * format.nSamplesPerSec;
	if (format.nAvgBytesPerSec != expectedBytesPerSec)
	{
		RS_ERROR << "  unexpected nAvgBytesPerSec: " << format.nAvgBytesPerSec << " | expected: " << expectedBytesPerSec << std::endl;
		return false;
	}

	bool floating = format.wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
	if (format.wFormatTag == WAVE_FORMAT_EXTENSIBLE)
	{
		if (format.cbSize < sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) return false;
		const WAVEFORMATEXTENSIBLE& wfe = (const WAVEFORMATEXTENSIBLE&)format;

		// format check
		if (wfe.SubFormat != KSDATAFORMAT_SUBTYPE_PCM && wfe.SubFormat != KSDATAFORMAT_SUBTYPE_IEEE_FLOAT)
		{
			RS_INFO << "  compressed formats are not supported" << std::endl;
			return false;
		}

		floating = wfe.SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;

		// check bit depth
		if (wfe.Format.wBitsPerSample < wfe.Samples.wValidBitsPerSample)
		{
			RS_INFO << "  wBitsPerSample: " << wfe.Format.wBitsPerSample << " is smaller than wValidBitsPerSample: " << wfe.Samples.wValidBitsPerSample << std::endl;
			return false;
		}
	}
	return AsioSampleTypeFromFormat(nullptr, format.wBitsPerSample, floating);
}

UINT32 AsioSharedHost::GetBufferNumFrames() const
{
	return m_NumBufferFrames;
}

// The driver callback only invalidates the cache. One capture read can pick
// up a change even when the game never asks for stream latency again.
void AsioSharedHost::RefreshLatencyIfNeeded(bool fromCapture)
{
    const auto latency=InputLatency();
    if (latency>=0 || (fromCapture && latency!=LatencyPending)) return;
    std::unique_lock<std::recursive_mutex> guard(m_StartStopMutex,std::defer_lock);
    if (fromCapture) {
        // Never wait for setup or retry a failed query on every packet.
        if (!guard.try_lock() || InputLatency()!=LatencyPending) return;
    } else guard.lock();
    if (IsValid() && m_IsSetup && InputLatency()<0) ReadLatencies();
}

// Caller holds m_StartStopMutex. Do not overwrite a newer notification that
// arrives during getLatencies, including one from the driver call itself.
bool AsioSharedHost::ReadLatencies()
{
    long expected=InputLatency();
    if (expected==LatencyPending) {
        expected=LatencyUnknown;
        m_inputLatency.store(expected,std::memory_order_release);
    }
    long input=0, output=0;
    const bool valid=m_Driver->getLatencies(&input,&output)==ASE_OK && input>=0 && output>=0;
    m_outputLatency=valid ? output : LatencyUnknown;
    return m_inputLatency.compare_exchange_strong(expected,valid ? input : LatencyUnknown) && valid;
}

bool AsioSharedHost::GetLatencyTime(REFERENCE_TIME& in, REFERENCE_TIME& out)
{
	std::lock_guard<std::recursive_mutex> lifecycleGuard(m_StartStopMutex);
	if (!IsValid() || !m_IsSetup)
		return false;

	if (!ReadLatencies()) return false;
	const auto inputLatency=InputLatency();
	if (inputLatency<0) return false;

	const DWORD asioRate = m_AsioSampleRate.load();
    in = AudioFramesToDuration(inputLatency, asioRate);
	out = AudioFramesToDuration(m_outputLatency, asioRate);

	return true;
}

ASIOBufferInfo* AsioSharedHost::GetOutputBuffer(unsigned channel)
{
	if (!m_IsSetup)
		return nullptr;

	if (channel >= m_AsioOutChannelInfo.size())
		return nullptr;

	return m_lookup[channel]==UINT_MAX ? nullptr : &m_AsioBuffers[m_lookup[channel]];
}

ASIOBufferInfo* AsioSharedHost::GetInputBuffer(unsigned channel)
{
	if (!m_IsSetup)
		return nullptr;

	if (channel >= m_AsioInChannelInfo.size())
		return nullptr;

	const auto index=m_lookup[m_AsioOutChannelInfo.size()+channel];
    return index==UINT_MAX ? nullptr : &m_AsioBuffers[index];
}

const ASIOChannelInfo* AsioSharedHost::GetOutputChannelInfo(unsigned channel) const
{
	if (channel >= m_AsioOutChannelInfo.size())
		return nullptr;
	return &m_AsioOutChannelInfo[channel];
}

const ASIOChannelInfo* AsioSharedHost::GetInputChannelInfo(unsigned channel) const
{
	if (channel >= m_AsioInChannelInfo.size())
		return nullptr;
	return &m_AsioInChannelInfo[channel];
}

void AsioSharedHost::DisplayCurrentError() const
{
	if (!m_Driver)
		return;

	char err[129] = {};
	m_Driver->getErrorMessage(err);

	RS_ERROR << "ASIO Error: " << err << std::endl;
}

void AsioSharedHost::ClearOutputs(const std::vector<Output>& outputs, unsigned index)
{
    for (const auto& out : outputs) memset(out.buffer->buffers[index], 0, out.bytes);
}

void __cdecl AsioSharedHost::AsioCalback_bufferSwitch(long index, ASIOBool)
{
    if (unsigned(index)>1 || !m_StartCount.load(std::memory_order_acquire)) return;
    ++m_readers;
    if (m_StartCount.load()) {
        const uint64_t start=m_debug ? AudioTiming::Now() : 0;
        const auto sync=SyncGeneration();
        bool written=false;
        for (auto* client : m_plans[m_currentPlan.load()])
            written |= client->OnAsioBufferSwitch(unsigned(index),sync);
        if (!written) ClearOutputs(m_outputs, index);
        if (m_PostOutputReady) m_Driver->outputReady();
        if (m_debug) m_timing.Observe(AudioTiming::Now()-start);
    }
    --m_readers;
}

void __cdecl AsioSharedHost::AsioCalback_sampleRateDidChange(ASIOSampleRate rate)
{
    // Also cover notifications during createBuffers. Zero while we set or restore the clock.
    const DWORD expected = m_AsioSampleRate.load();
    if (expected && (!std::isfinite(rate) || std::abs(rate - expected) >= 0.5)) {
        m_rateChanged=true;
        Invalidate();
    }
}

long __cdecl AsioSharedHost::AsioCalback_asioMessage(long selector,long value,void*,double*)
{
    switch (selector) {
    case kAsioSelectorSupported:
        return value==kAsioEngineVersion || value==kAsioResyncRequest ||
               value==kAsioLatenciesChanged || value==kAsioResetRequest ||
               (m_debug && value==kAsioOverload);
    case kAsioEngineVersion: return 1;
    case kAsioOverload:
        if (!m_debug) return 0;
        m_overloads.fetch_add(1, std::memory_order_relaxed);
        return 1;
    case kAsioResyncRequest: ++m_syncGeneration; return 1;
    case kAsioLatenciesChanged:
        m_inputLatency.store(LatencyPending,std::memory_order_release);
        return 1;
    case kAsioResetRequest:
        if (m_debug) m_resetRequests.fetch_add(1, std::memory_order_relaxed);
        Invalidate();
        return 1;
    default: return 0;
    }
}

ASIOTime* __cdecl AsioSharedHost::AsioCalback_bufferSwitchTimeInfo(ASIOTime* params, long doubleBufferIndex, ASIOBool directProcess)
{
	AsioCalback_bufferSwitch(doubleBufferIndex, directProcess);

	return nullptr;
}
