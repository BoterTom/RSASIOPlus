#include "stdafx.h"
#include "AudioStrings.h"
#include "ScopedInterface.h"
#include "RSAsioDeviceEnum.h"
#include "Configurator.h"
#include "StreamVolumeHint.h"
#include "RSAsioDevice.h"
#include "AsioHelpers.h"
#include "AsioSharedHost.h"

void RSAsioDeviceEnum::SetConfig(const RSAsioConfig& config)
{
	m_DeviceListNeedsUpdate = true;
	m_Config = config;
}

void RSAsioDeviceEnum::UpdateAvailableDevices()
{
	m_DeviceListNeedsUpdate = false;

	ClearAll();

	std::vector<AsioHelpers::DriverInfo> asioDriversInfo = AsioHelpers::FindDrivers();

	std::vector<ScopedInterface<AsioSharedHost>> createdAsioHosts;
	auto fnFindOrCreateAsioHost = [&](const std::string& name) -> AsioSharedHost*
	{
		for (const auto& info : asioDriversInfo)
		{
			if (info.Name == name || AudioWide(info.Name)==AudioWide(name))
			{
				// check if we already have this host created
				for (const auto& host : createdAsioHosts)
				{
					if (host->Matches(info.Clsid,info.DllPath))
					{
						return host.get();
					}
				}

				// if we got here, we don't have it created yet and we'll create it now
				AsioSharedHost* newHost = AsioHelpers::CreateAsioHost(info);
				if (newHost)
				{
					newHost->SetResamplingMode(m_Config.resamplingMode);
					ScopedInterface<AsioSharedHost> owner(newHost);
                    createdAsioHosts.emplace_back(std::move(owner));
					return newHost;
				}
			}
		}

		return nullptr;
	};
	
	if (!m_Config.output.asioDriverName.empty())
	{
		RS_INFO << __FUNCTION__ << " - " << "output requesting ASIO driver: " << m_Config.output.asioDriverName << std::endl;

		AsioSharedHost* host = fnFindOrCreateAsioHost(m_Config.output.asioDriverName);
		if (host)
		{
			RSAsioDevice::Config config;
			config.isOutput = true;
			config.baseAsioChannelNumber = m_Config.output.baseChannel;
			config.altOutputBaseAsioChannelNumber = m_Config.output.altBaseChannel;
			config.numAsioChannels = m_Config.output.numChannels;
			config.bufferSizeMode = m_Config.bufferMode;
			config.customBufferSize = m_Config.customBufferSize;
			config.enableSoftwareEndpointVolmeControl = m_Config.output.enableSoftwareEndpointVolumeControl;
			config.enableSoftwareMasterVolumeControl = m_Config.output.enableSoftwareMasterVolumeControl;
			config.enableRefCountHack = m_Config.output.enableRefCountHack;

			host->RequestChannels(true,config.baseAsioChannelNumber,config.numAsioChannels);
            if (config.altOutputBaseAsioChannelNumber) host->RequestChannels(true,*config.altOutputBaseAsioChannelNumber,config.numAsioChannels);
            ScopedInterface<RSAsioDevice> device(new RSAsioDevice(*host, L"{ASIO Out}", config));
			device->SetMasterVolumeLevelScalar((float)m_Config.output.softwareMasterVolumePercent / 100.0f);
			m_RenderDevices.AddDevice(device.get());

			RS_INFO << __FUNCTION__ << " - OK" << std::endl;
		}
		else
		{
			RS_ERROR << __FUNCTION__ << " - " << "failed." << std::endl;
		}
	}

	const auto& stream = GetStreamOutputConfig();
	static_assert(std::tuple_size_v<decltype(m_Config.inputs)> == StreamVolumeHint::writes.size());
	int inputIdx = 0;
	for (const RSAsioInputConfig& inputCfg : m_Config.inputs)
	{
		if (!inputCfg.asioDriverName.empty())
		{
			RS_INFO << __FUNCTION__ << " - " << "input[" << inputIdx << "] requesting ASIO driver: " << inputCfg.asioDriverName << std::endl;

			AsioSharedHost* host = fnFindOrCreateAsioHost(inputCfg.asioDriverName);
			if (host)
			{
				wchar_t id[64]{};
				swprintf(id, 63, L"{ASIO IN %i}", inputIdx);

				RSAsioDevice::Config config;
				config.isOutput = false;
				config.baseAsioChannelNumber = inputCfg.useChannel;
				config.numAsioChannels = 1;
				config.bufferSizeMode = m_Config.bufferMode;
				config.customBufferSize = m_Config.customBufferSize;
				config.enableSoftwareEndpointVolmeControl = inputCfg.enableSoftwareEndpointVolumeControl;
				config.enableSoftwareMasterVolumeControl = inputCfg.enableSoftwareMasterVolumeControl;
				config.isMicrophone = inputCfg.microphone;
				if (stream.enabled && stream.windowsAudio && stream.adaptiveLatency)
					config.inputVolumeWrites = &StreamVolumeHint::writes[inputIdx];
				config.enableRefCountHack = inputCfg.enableRefCountHack;

				host->RequestChannels(false,config.baseAsioChannelNumber,1);
				ScopedInterface<RSAsioDevice> device(new RSAsioDevice(*host, id, config));
				device->SetMasterVolumeLevelScalar((float)inputCfg.softwareMasterVolumePercent / 100.0f);
				m_CaptureDevices.AddDevice(device.get());

				RS_INFO << __FUNCTION__ << " - OK" << std::endl;
			}
			else
			{
				RS_ERROR << __FUNCTION__ << " - " << "failed." << std::endl;
			}
		}

		++inputIdx;
	}

	// clear up
	createdAsioHosts.clear();

	// fill defaults
	for (IMMDevice* dev : m_RenderDevices)
	{
		for (IMMDevice*& defaultDev : m_DefaultRenderDevices)
		{
			defaultDev = dev;
			defaultDev->AddRef();
		}
		break;
	}
	for (IMMDevice* dev : m_CaptureDevices)
	{
		for (IMMDevice*& defaultDev : m_DefaultCaptureDevices)
		{
			defaultDev = dev;
			defaultDev->AddRef();
		}
		break;
	}
}
