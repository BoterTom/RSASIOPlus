#include "stdafx.h"

#include <cmath>

#include "AsioSharedHost.h"


typedef HRESULT(STDAPICALLTYPE * fnPtrDllGetClassObject)(REFCLSID rClsID, REFIID riid, void **pv);

AsioSharedHost::AsioSharedHost(const CLSID& clsid, const std::string& asioDllPath)
	: m_Trampoline_bufferSwitch(*this, &AsioSharedHost::AsioCalback_bufferSwitch)
	, m_Trampoline_sampleRateDidChange(*this, &AsioSharedHost::AsioCalback_sampleRateDidChange)
	, m_Trampoline_asioMessage(*this, &AsioSharedHost::AsioCalback_asioMessage)
	, m_Trampoline_bufferSwitchTimeInfo(*this, &AsioSharedHost::AsioCalback_bufferSwitchTimeInfo)
	, m_AsioDllPath(asioDllPath)
{
	rslog::info_ts() << "Creating AsioSharedHost - dll: " << m_AsioDllPath << std::endl;

	m_AsioCallbacks.bufferSwitch = m_Trampoline_bufferSwitch.GetFuncPtr();
	m_AsioCallbacks.sampleRateDidChange = m_Trampoline_sampleRateDidChange.GetFuncPtr();
	m_AsioCallbacks.asioMessage = m_Trampoline_asioMessage.GetFuncPtr();
	m_AsioCallbacks.bufferSwitchTimeInfo = m_Trampoline_bufferSwitchTimeInfo.GetFuncPtr();

	memset(&m_CurrentWaveFormat, 0, sizeof(m_CurrentWaveFormat));

	m_Module = LoadLibraryA(asioDllPath.c_str());
	if (m_Module)
	{
		fnPtrDllGetClassObject fn = (fnPtrDllGetClassObject)GetProcAddress(m_Module, "DllGetClassObject");

		if (!fn)
		{
			rslog::error_ts() << "Failed to GetProcAddress for DllGetClassObject() in ASIO driver "
				<< m_AsioDllPath << std::endl << "\tBad ASIO driver?" << std::endl;
				
			return;
		}

		IClassFactory* pClassFactory = nullptr;

		HRESULT hr = fn(clsid, __uuidof(IClassFactory), (void**)&pClassFactory);
		if (SUCCEEDED(hr) && pClassFactory)
		{
			hr = pClassFactory->CreateInstance(nullptr, clsid, (void**)&m_Driver);
			pClassFactory->Release();

			if (SUCCEEDED(hr) && m_Driver)
			{
				HMODULE hModule = GetModuleHandle(nullptr);
				if (m_Driver->init((void*)hModule) == ASIOFalse)
				{
					DisplayCurrentError();
					m_Driver->Release();
					m_Driver = nullptr;
				}
			}
			else
			{
				rslog::error_ts() << "Failed to create instance of ASIO driver " << clsid << " "
					<< m_AsioDllPath << std::endl << "\tBad ASIO driver?" << std::endl;
				return;
			}
		}
		else
		{
			rslog::error_ts() << "Failed to get class factory " << clsid << " from ASIO driver "
				<< m_AsioDllPath << std::endl << "\tBad ASIO driver?" << std::endl;
			return;
		}
		
		std::string pathLowercase = asioDllPath;
		std::transform(pathLowercase.begin(), pathLowercase.end(), pathLowercase.begin(),
			[](unsigned char c) { return std::tolower(c); } 
		);

		m_AsioDllIsAsio4all = (pathLowercase.find("asio4all.dll") != std::string::npos);
		if (m_AsioDllIsAsio4all)
		{
			rslog::info_ts() << "  info: asio4all detected" << std::endl;
		}
	}

	if (m_Driver)
	{
		bool err = false;

		long numInputChannels = 0;
		long numOutputChannels = 0;
		if (m_Driver->getChannels(&numInputChannels, &numOutputChannels) != ASE_OK ||
		numInputChannels < 0 || numOutputChannels < 0 || numInputChannels > 65535 || numOutputChannels > 65535)
		{
			err = true;
		}
		else
		{
			// get channel info
			m_AsioInChannelInfo.resize(numInputChannels);
			m_AsioOutChannelInfo.resize(numOutputChannels);

			for (size_t i = 0; i < m_AsioInChannelInfo.size() && !err; ++i)
			{
				ASIOChannelInfo& ci = m_AsioInChannelInfo[i];
				ci.channel = (long)i;
				ci.isInput = ASIOTrue;
				if (m_Driver->getChannelInfo(&ci) != ASE_OK)
				{
					err = true;
					DisplayCurrentError();
				}
			}
			for (size_t i = 0; i < m_AsioOutChannelInfo.size() && !err; ++i)
			{
				ASIOChannelInfo& ci = m_AsioOutChannelInfo[i];
				ci.channel = (long)i;
				ci.isInput = ASIOFalse;
				if (m_Driver->getChannelInfo(&ci) != ASE_OK)
				{
					err = true;
					DisplayCurrentError();
				}
			}

			char tmpName[129]{};
			m_Driver->getDriverName(tmpName);

			m_DriverName = tmpName;

			// display channel information
			rslog::info_ts() << "  ASIO input channels info:" << std::endl;
			for (size_t i = 0; i < m_AsioInChannelInfo.size(); ++i)
			{
				auto& ci = m_AsioInChannelInfo[i];
			ci.name[sizeof(ci.name)-1] = 0;
				rslog::info_ts() << "    " << i << " - active: " << ci.isActive << ", channel: " << ci.channel << ", group: " << ci.channelGroup << ", isInput: " << ci.isInput << ", type: " << ci.type << ", name: " << ci.name << std::endl;
			}
			rslog::info_ts() << "  ASIO output channels info:" << std::endl;
			for (size_t i = 0; i < m_AsioOutChannelInfo.size(); ++i)
			{
				auto& ci = m_AsioOutChannelInfo[i];
			ci.name[sizeof(ci.name)-1] = 0;
				rslog::info_ts() << "    " << i << " - active: " << ci.isActive << ", channel: " << ci.channel << ", group: " << ci.channelGroup << ", isInput: " << ci.isInput << ", type: " << ci.type << ", name: " << ci.name << std::endl;
			}
		}

		if (err)
		{
			m_AsioInChannelInfo.clear();
			m_AsioOutChannelInfo.clear();

			DisplayCurrentError();
			m_Driver->Release();
			m_Driver = nullptr;
		}
	}
}

AsioSharedHost::~AsioSharedHost()
{
	rslog::info_ts() << "Destroying AsioSharedHost - dll: " << m_AsioDllPath << std::endl;

	if (m_Driver)
	{
		Reset();

		m_Driver->Release();
		m_Driver = nullptr;
	}
	if (m_Module)
	{
		FreeLibrary(m_Module);
		m_Module = nullptr;
	}
}

bool AsioSharedHost::IsValid() const
{
	return m_Driver != nullptr;
}

// Interfaces that are locked to 44.1 kHz can still be used by running the game
// natively at that rate, so point the user at the option instead of failing silently.
static void LogGameSampleRateHint(IAsioDriver* driver, const DWORD rate)
{
	static bool logged = false;
	if (logged || rate != 48000 || driver->canSampleRate(44100.0) != ASE_OK)
		return;
	logged = true;
		rslog::error_ts() << "  could not use 48000 Hz, but the driver reports 44100 Hz support;"
		" set GameSampleRate44100=true under [Config] in RS_ASIO.ini" << std::endl;
}

ASIOError AsioSharedHost::SetSamplerate(const DWORD rate)
{
	std::lock_guard<std::mutex> lifecycleGuard(m_StartStopMutex);
	if (!IsValid())
		return ASE_NotPresent;

	ASIOSampleRate asioSampleRate = 0.0;
	if (m_Driver->getSampleRate(&asioSampleRate) != ASE_OK || !(asioSampleRate >= 8000 && asioSampleRate <= 384000))
	{
		DisplayCurrentError();
		return ASE_HWMalfunction;
	}
	const DWORD currentRate = (DWORD)std::lround(asioSampleRate);

	DWORD targetRate = rate;
	if (m_ResamplingMode == ResamplingMode_Always)
	{
		if (currentRate > 0)
		{
			if (currentRate != rate)
			{
				rslog::info_ts() << std::dec << "  ResamplingMode=Always; keeping current driver rate " << currentRate << " Hz with resampling" << std::endl;
			}
			targetRate = currentRate;
		}
	}
	else if (m_ResamplingMode == ResamplingMode_Auto && m_Driver->canSampleRate((ASIOSampleRate)rate) != ASE_OK)
	{
		if (currentRate > 0 && m_Driver->canSampleRate((ASIOSampleRate)currentRate) == ASE_OK)
		{
			rslog::info_ts() << std::dec << "  Driver does not support " << rate << " Hz; falling back to current driver rate " << currentRate << " Hz with resampling" << std::endl;
			targetRate = currentRate;
		}
	}

	if (m_IsSetup)
	{
		if (currentRate != m_AsioSampleRate) return ASE_HWMalfunction;
		return ASE_OK;
	}

	if (currentRate != targetRate)
	{
		const ASIOSampleRate targetSampleRate = (ASIOSampleRate)targetRate;

		rslog::info_ts() << std::dec << "  Switching sample rate from " << currentRate << " to " << targetRate << "..." << std::endl;
		if (m_Driver->setSampleRate(targetSampleRate) != ASE_OK)
		{
			DisplayCurrentError();
			if (m_ResamplingMode != ResamplingMode_Disabled && currentRate > 0)
			{
				rslog::info_ts() << "  Failed to set " << targetRate << " Hz; keeping current driver rate " << currentRate << " Hz with resampling..." << std::endl;
				m_AsioSampleRate = currentRate;
				return ASE_OK;
			}
			LogGameSampleRateHint(m_Driver, rate);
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
	std::lock_guard<std::mutex> lifecycleGuard(m_StartStopMutex);
	rslog::info_ts() << __FUNCTION__ << " - startCount: " << m_StartCount << std::endl;

	if (!IsValid())
		return ASE_NotPresent;

	if (m_IsSetup)
	{
		if (format.nSamplesPerSec != m_CurrentWaveFormat.Format.nSamplesPerSec ||
			format.wFormatTag != m_CurrentWaveFormat.Format.wFormatTag)
		{
			rslog::error_ts() << "  wave format is different from a previous call to Setup()." << std::endl;
			return ASE_InvalidMode;
		}

		if (bufferDurationFrames != m_NumBufferFrames)
		{
			rslog::error_ts() << "  buffer duration is different from a previous call to Setup()." << std::endl;
			return ASE_InvalidMode;
		}
	}
	else
	{
		// make sure all channels are using a supported format for now
		if (m_AsioInChannelInfo.size())
		{
			if (!IsWaveFormatSupported(format, false, 0, m_AsioInChannelInfo.size()))
			{
				rslog::error_ts() << "  wave format not supported on inputs." << std::endl;
				return ASE_HWMalfunction;
			}
		}
		if (m_AsioOutChannelInfo.size())
		{
			if (!IsWaveFormatSupported(format, true, 0, m_AsioOutChannelInfo.size()))
			{
				rslog::error_ts() << "  wave format not supported on outputs." << std::endl;
				return ASE_HWMalfunction;
			}
		}

		// Ensure ASIO sample rate is correct
		ASIOSampleRate asioSampleRate;
		if (m_Driver->getSampleRate(&asioSampleRate) != ASE_OK || !(asioSampleRate >= 8000 && asioSampleRate <= 384000))
		{
			DisplayCurrentError();
			return ASE_HWMalfunction;
		}
		const DWORD actualAsioRate = (DWORD)std::lround(asioSampleRate);
		const DWORD expectedAsioRate = m_AsioSampleRate ? m_AsioSampleRate.load() : format.nSamplesPerSec;
		if (actualAsioRate != expectedAsioRate && actualAsioRate != format.nSamplesPerSec)
		{
			rslog::error_ts() << std::dec << "  Current sample rate is " << actualAsioRate << " which is not the expected " << expectedAsioRate << std::endl;
			return ASE_InvalidMode;
		}
		m_AsioSampleRate = actualAsioRate;
		if (m_AsioSampleRate != format.nSamplesPerSec)
		{
			rslog::info_ts() << std::dec << "  ASIO running at " << m_AsioSampleRate << " Hz (host format is " << format.nSamplesPerSec << " Hz - real-time resampling enabled)" << std::endl;
		}

		// check if driver wants to be notified about output being ready
		m_PostOutputReady = (m_Driver->outputReady() == ASE_OK);
		rslog::info_ts() << "  post output ready: " << m_PostOutputReady << std::endl;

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

		rslog::info_ts() << std::dec << "  ASIOBufferSize - min: " << minAsioBufferFrames << " max: " << maxAsioBufferFrames << " preferred: " << preferredAsioBufferFrames << " granularity: " << asioBufferGranularity << std::endl;

		// create the buffers
		m_AsioBuffers.resize(m_AsioOutChannelInfo.size() + m_AsioInChannelInfo.size());
		{
			size_t i = 0;
			for (unsigned outC = 0; outC < m_AsioOutChannelInfo.size(); ++outC, ++i)
			{
				ASIOBufferInfo& asioBuffer = m_AsioBuffers[i];
				asioBuffer.isInput = ASIOFalse;
				asioBuffer.channelNum = outC;
				asioBuffer.buffers[0] = asioBuffer.buffers[1] = nullptr;
			}
			for (unsigned inC = 0; inC < m_AsioInChannelInfo.size(); ++inC, ++i)
			{
				ASIOBufferInfo& asioBuffer = m_AsioBuffers[i];
				asioBuffer.isInput = ASIOTrue;
				asioBuffer.channelNum = inC;
				asioBuffer.buffers[0] = asioBuffer.buffers[1] = nullptr;
			}
		}

		rslog::info_ts() << "  Creating ASIO buffers (" << m_AsioOutChannelInfo.size() << " out, " << m_AsioInChannelInfo.size() << " in)..." << std::endl;
		if (m_Driver->createBuffers(m_AsioBuffers.data(), m_AsioBuffers.size(), (LONG)bufferDurationFrames, &m_AsioCallbacks) != ASE_OK)
		{
			rslog::error_ts() << "  Failed to create ASIO buffers" << std::endl;
			DisplayCurrentError();

			m_AsioBuffers.clear();
			return ASE_HWMalfunction;
		}

		for (const auto& buf : m_AsioBuffers)
		{
			if (buf.buffers[0] && buf.buffers[1]) continue;
			m_Driver->disposeBuffers();
			m_AsioBuffers.clear();
			return ASE_HWMalfunction;
		}
		m_debug = rslog::DebugEnabled();
		// store config
		m_NumBufferFrames = (UINT32)bufferDurationFrames;
		if (format.wFormatTag == WAVE_FORMAT_EXTENSIBLE)
			m_CurrentWaveFormat = (WAVEFORMATEXTENSIBLE&)format;
		else
			m_CurrentWaveFormat.Format = format;

		m_IsSetup = true;
	}

	return ASE_OK;
}

void AsioSharedHost::Reset()
{
	std::lock_guard<std::mutex> lifecycleGuard(m_StartStopMutex);
	if (!m_IsSetup && !m_SampleRateRestore) return;

	if (m_StartCount.exchange(0, std::memory_order_acq_rel) > 0 && m_Driver->stop() != ASE_OK)
		DisplayCurrentError();

	std::lock_guard<std::mutex> guard(m_AsioMutex);
	if (m_IsSetup.exchange(false) && m_Driver->disposeBuffers() != ASE_OK)
	{
		DisplayCurrentError();
	}
	m_AsioBuffers.clear();
	memset(&m_CurrentWaveFormat, 0, sizeof(m_CurrentWaveFormat));

	// restore sample rate
	if (m_rateChanged.exchange(false)) m_SampleRateRestore.reset();
	if (m_SampleRateRestore.has_value())
	{
		rslog::info_ts() << "Restoring previously set sample rate" << std::endl;
		if (m_Driver->setSampleRate(m_SampleRateRestore.value()) != ASE_OK)
		{
			DisplayCurrentError();
		}
		m_SampleRateRestore.reset();
	}

	m_AsioSampleRate = 0;
}

ASIOError AsioSharedHost::Start()
{
	std::lock_guard<std::mutex> lifecycleGuard(m_StartStopMutex);
	rslog::info_ts() << __FUNCTION__ << " - enter startCount: " << m_StartCount << std::endl;

	if (!IsValid() || !m_IsSetup)
		return ASE_NotPresent;

	if (m_StartCount.load(std::memory_order_relaxed) == 0)
	{
		if (m_debug) m_timing = {};
		// Publish the started state before the driver can issue its first callback.
		// Roll it back if the driver refuses to start.
		++m_StartCount;
		rslog::info_ts() << "  Starting ASIO stream..." << std::endl;
		if (m_Driver->start() != ASE_OK)
		{
			--m_StartCount;
			rslog::error_ts() << "  Failed to start ASIO stream" << std::endl;
			DisplayCurrentError();
			return ASE_HWMalfunction;
		}
	}
	else
		++m_StartCount;

	rslog::info_ts() << __FUNCTION__ << " - leave startCount: " << m_StartCount << std::endl;

	return ASE_OK;
}

void AsioSharedHost::Stop()
{
	std::lock_guard<std::mutex> lifecycleGuard(m_StartStopMutex);

	rslog::info_ts() << __FUNCTION__ << " - enter startCount: " << m_StartCount << std::endl;

	if (m_StartCount == 0)
	{
		rslog::error_ts() << __FUNCTION__ << " - too many stop calls!" << std::endl;
		return;
	}
	if (--m_StartCount == 0)
	{
		rslog::info_ts() << __FUNCTION__ << " - stopping ASIO stream" << std::endl;
		if (m_Driver->stop() != ASE_OK)
		{
			rslog::error_ts() << "  Failed to stop ASIO stream" << std::endl;
			DisplayCurrentError();
		}
		if (m_debug)
		{
			std::lock_guard<std::mutex> lock(m_AsioMutex);
			LARGE_INTEGER freq{};
			if (m_timing.count && QueryPerformanceFrequency(&freq))
			{
				const double us = 1e6 / freq.QuadPart;
				rslog::info_ts() << "ASIO callback avg/max " << m_timing.ticks * us / m_timing.count
					<< "/" << m_timing.longest * us << " us, blocks " << m_timing.count << std::endl;
			}
		}
	}


	rslog::info_ts() << __FUNCTION__ << " - leave startCount: " << m_StartCount << std::endl;
	const uint64_t dropped = m_debug ? m_DroppedBufferSwitches.exchange(0, std::memory_order_relaxed) : 0;
	if (dropped > 0)
		rslog::info_ts() << m_DriverName << " skipped " << dropped
			<< " ASIO callbacks while the host was stopping or updating" << std::endl;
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

bool AsioSharedHost::ClampBufferSizeToLimits(DWORD& inOutBufferSizeFrames) const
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

	if (minAsioBufferFrames < 0 || maxAsioBufferFrames < 0 || minAsioBufferFrames > maxAsioBufferFrames)
	{
		return false;
	}

	const uint64_t minimum = (uint64_t)minAsioBufferFrames;
	const uint64_t maximum = (uint64_t)maxAsioBufferFrames;
	uint64_t requested = (std::max)(minimum, (std::min)(maximum, (uint64_t)inOutBufferSizeFrames));

	if (asioBufferGranularity > 1)
	{
		const uint64_t step = (uint64_t)asioBufferGranularity;
		const uint64_t offset = requested - minimum;
		const uint64_t roundedOffset = ((offset + step - 1) / step) * step;
		const uint64_t maxOffset = maximum - minimum;
		requested = minimum + (std::min)(roundedOffset, (maxOffset / step) * step);
	}
	else if (asioBufferGranularity == -1)
	{
		uint64_t powerOfTwo = 1;
		while (powerOfTwo < requested && powerOfTwo <= maximum / 2)
			powerOfTwo <<= 1;
		if (powerOfTwo > maximum)
			powerOfTwo >>= 1;
		while (powerOfTwo < minimum && powerOfTwo <= maximum / 2)
			powerOfTwo <<= 1;
		if (powerOfTwo < minimum || powerOfTwo > maximum)
			return false;
		requested = powerOfTwo;
	}

	inOutBufferSizeFrames = (DWORD)requested;
	return requested >= minimum && requested <= maximum;
}

void AsioSharedHost::AddBufferSwitchListener(IAsioBufferSwitchListener* listener)
{
	std::lock_guard<std::mutex> guard(m_AsioMutex);
	m_AsioBufferListeners.emplace(listener);
}

void AsioSharedHost::RemoveBufferSwitchListener(IAsioBufferSwitchListener* listener)
{
	std::lock_guard<std::mutex> guard(m_AsioMutex);
	auto it = m_AsioBufferListeners.find(listener);
	if (it != m_AsioBufferListeners.end())
		m_AsioBufferListeners.erase(it);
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
		rslog::error_ts() << "  ASIO: failed to obtain number of channels" << std::endl;
		return false;
	}

	// basic format checks
	if (format.wFormatTag != WAVE_FORMAT_PCM && format.wFormatTag != WAVE_FORMAT_IEEE_FLOAT && format.wFormatTag != WAVE_FORMAT_EXTENSIBLE)
	{
		rslog::error_ts() << "  unknown wFormatTag: " << format.wFormatTag << std::endl;
		return false;
	}

	// check channels
	const long maxChannels = output ? numOutputChannels : numInputChannels;
	const long maxUsedChannel = firstAsioChannel + numAsioChannels;
	const long actualMaxUsedChannel = std::min<long>(maxChannels, maxUsedChannel);
	const long actualNumAsioChannels = actualMaxUsedChannel - firstAsioChannel;

	if (maxUsedChannel > maxChannels)
	{
		rslog::info_ts() << "  WARNING: max requested channel " << maxUsedChannel << " is beyond the max asio channels available " << maxChannels << std::endl;
	}

	if (actualNumAsioChannels <= 0 || !format.nChannels || format.nChannels > 2)
	{
		rslog::error_ts() << "  no valid channels" << std::endl;
		return false;
	}

	// check sample rate
	if (format.nSamplesPerSec < 8000 || format.nSamplesPerSec > 384000)
	{
		rslog::error_ts() << "  invalid sample rate: " << format.nSamplesPerSec << std::endl;
		return false;
	}
	if (m_ResamplingMode == ResamplingMode_Always)
	{
		ASIOSampleRate currentAsioRate = 0.0;
		if (m_Driver->getSampleRate(&currentAsioRate) == ASE_OK && currentAsioRate > 0.0)
		{
			const DWORD currentRate = (DWORD)std::lround(currentAsioRate);
			if (currentRate != format.nSamplesPerSec)
			{
				rslog::info_ts() << "  ResamplingMode=Always; " << currentRate << " Hz resampling will be used for requested " << format.nSamplesPerSec << " Hz" << std::endl;
			}
		}
		else if (m_Driver->canSampleRate((ASIOSampleRate)format.nSamplesPerSec) != ASE_OK)
		{
			rslog::error_ts() << "  unsupported sample rate: " << format.nSamplesPerSec << std::endl;
			LogGameSampleRateHint(m_Driver, format.nSamplesPerSec);
			return false;
		}
	}
	else if (m_Driver->canSampleRate((ASIOSampleRate)format.nSamplesPerSec) != ASE_OK)
	{
		ASIOSampleRate currentAsioRate = 0.0;
		if (m_ResamplingMode == ResamplingMode_Auto && m_Driver->getSampleRate(&currentAsioRate) == ASE_OK && currentAsioRate > 0.0)
		{
			rslog::info_ts() << "  sample rate " << format.nSamplesPerSec << " Hz not natively supported by ASIO driver; " << (DWORD)std::lround(currentAsioRate) << " Hz resampling will be used" << std::endl;
		}
		else
		{
			rslog::error_ts() << "  unsupported sample rate: " << format.nSamplesPerSec << std::endl;
			LogGameSampleRateHint(m_Driver, format.nSamplesPerSec);
			return false;
		}
	}

	// check bit depth
	if ((format.wBitsPerSample % 8) != 0)
	{
		rslog::error_ts() << "  bad wBitsPerSample: " << format.wBitsPerSample << std::endl;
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
		rslog::error_ts() << "  unexpected nBlockAlign: " << format.nBlockAlign << " | expected: " << expectedBlockAlign << std::endl;
		return false;
	}

	// nAvgBytesPerSec sanity check
	const DWORD expectedBytesPerSec = format.nBlockAlign * format.nSamplesPerSec;
	if (format.nAvgBytesPerSec != expectedBytesPerSec)
	{
		rslog::error_ts() << "  unexpected nAvgBytesPerSec: " << format.nAvgBytesPerSec << " | expected: " << expectedBytesPerSec << std::endl;
		return false;
	}

	bool floating = format.wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
	if (format.wFormatTag == WAVE_FORMAT_EXTENSIBLE && format.cbSize >= 22)
	{
		const WAVEFORMATEXTENSIBLE& wfe = (const WAVEFORMATEXTENSIBLE&)format;

		// format check
		if (wfe.SubFormat != KSDATAFORMAT_SUBTYPE_PCM && wfe.SubFormat != KSDATAFORMAT_SUBTYPE_IEEE_FLOAT)
		{
			rslog::info_ts() << "  compressed formats are not supported" << std::endl;
			return false;
		}

		floating = wfe.SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;

		// check bit depth
		if (wfe.Format.wBitsPerSample < wfe.Samples.wValidBitsPerSample)
		{
			rslog::info_ts() << "  wBitsPerSample: " << wfe.Format.wBitsPerSample << " is smaller than wValidBitsPerSample: " << wfe.Samples.wValidBitsPerSample << std::endl;
			return false;
		}
	}
	return AsioSampleTypeFromFormat(nullptr, format.wBitsPerSample, floating);
}

UINT32 AsioSharedHost::GetBufferNumFrames() const
{
	return m_NumBufferFrames;
}

bool AsioSharedHost::GetLatencyTime(REFERENCE_TIME& in, REFERENCE_TIME& out)
{
	if (!IsValid() || !m_IsSetup)
		return false;

	long inputLatency = 0;
	long outputLatency = 0;
	if (m_Driver->getLatencies(&inputLatency, &outputLatency) != ASE_OK)
		return false;

	const DWORD asioRate = m_AsioSampleRate ? m_AsioSampleRate.load() : m_CurrentWaveFormat.Format.nSamplesPerSec;
	in = AudioFramesToDuration(inputLatency, asioRate);
	out = AudioFramesToDuration(outputLatency, asioRate);

	return true;
}

ASIOBufferInfo* AsioSharedHost::GetOutputBuffer(unsigned channel)
{
	if (!m_IsSetup)
		return nullptr;

	if (channel >= m_AsioOutChannelInfo.size())
		return nullptr;

	return &m_AsioBuffers[channel];
}

ASIOBufferInfo* AsioSharedHost::GetInputBuffer(unsigned channel)
{
	if (!m_IsSetup)
		return nullptr;

	if (channel >= m_AsioInChannelInfo.size())
		return nullptr;

	return &m_AsioBuffers[m_AsioOutChannelInfo.size() + channel];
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

	rslog::error_ts() << "ASIO Error: " << err << std::endl;
}

void __cdecl AsioSharedHost::AsioCalback_bufferSwitch(long doubleBufferIndex, ASIOBool directProcess)
{
	if (unsigned(doubleBufferIndex) > 1 || !m_StartCount.load(std::memory_order_acquire)) return;
	if (!m_AsioMutex.try_lock())
	{
		if (m_debug) m_DroppedBufferSwitches.fetch_add(1, std::memory_order_relaxed);
		return;
	}

	std::lock_guard<std::mutex> guard(m_AsioMutex, std::adopt_lock);

	if (m_StartCount == 0)
		return;

	LARGE_INTEGER started;
	if (m_debug) QueryPerformanceCounter(&started);
	// zero output
	const size_t numOuts = m_AsioOutChannelInfo.size();
	for (size_t i = 0; i < numOuts; ++i)
	{
		ASIOBufferInfo* asioBuffer = GetOutputBuffer(i);
		if (asioBuffer)
		{
			const UINT32 numBufferBytes = m_NumBufferFrames * GetAsioSampleTypeNumBytes(m_AsioOutChannelInfo[i].type);
			memset(asioBuffer->buffers[doubleBufferIndex], 0, numBufferBytes);
		}
	}

	for (IAsioBufferSwitchListener* listener : m_AsioBufferListeners)
	{
		listener->OnAsioBufferSwitch((unsigned)doubleBufferIndex);
	}

	if (m_PostOutputReady)
		m_Driver->outputReady();
	if (m_debug)
	{
		LARGE_INTEGER now;
		QueryPerformanceCounter(&now);
		const uint64_t elapsed = now.QuadPart - started.QuadPart;
		++m_timing.count;
		m_timing.ticks += elapsed;
		m_timing.longest = (std::max)(elapsed, m_timing.longest);
	}
}

void __cdecl AsioSharedHost::AsioCalback_sampleRateDidChange(ASIOSampleRate sRate)
{
	if (m_IsSetup && std::abs(sRate - m_AsioSampleRate.load()) >= 0.5) m_rateChanged = true;
}

long __cdecl AsioSharedHost::AsioCalback_asioMessage(long selector, long value, void* message, double* opt)
{
	return selector == kAsioEngineVersion ? 1 : 0;
}

ASIOTime* __cdecl AsioSharedHost::AsioCalback_bufferSwitchTimeInfo(ASIOTime* params, long doubleBufferIndex, ASIOBool directProcess)
{
	AsioCalback_bufferSwitch(doubleBufferIndex, directProcess);

	return nullptr;
}
