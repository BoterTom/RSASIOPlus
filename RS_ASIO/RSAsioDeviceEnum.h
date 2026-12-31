#pragma once

#include "RSBaseDeviceEnum.h"
#include "RSAsioDevice.h"
#include "AsioSharedHost.h"

#include <optional>

struct RSAsioOutputConfig
{
	std::string asioDriverName;
	unsigned baseChannel = 0;
	std::optional<unsigned> altBaseChannel;
	unsigned numChannels = 2;
	bool enableSoftwareEndpointVolumeControl = true;
	bool enableSoftwareMasterVolumeControl = true;
	int softwareMasterVolumePercent = 100;
	std::optional<bool> enableRefCountHack;
};

struct RSAsioInputConfig
{
	std::string asioDriverName;
	unsigned useChannel = 0;
	bool enableSoftwareEndpointVolumeControl = true;
	bool enableSoftwareMasterVolumeControl = true;
	int softwareMasterVolumePercent = 100;
	bool microphone = false;
	std::optional<bool> enableRefCountHack;
};

struct RSAsioConfig
{
	RSAsioOutputConfig output;
	std::array<RSAsioInputConfig, 3> inputs;
	RSAsioDevice::BufferSizeMode bufferMode = RSAsioDevice::BufferSizeMode_Driver;
	unsigned customBufferSize = 128;
	AsioSharedHost::ResamplingMode resamplingMode = AsioSharedHost::ResamplingMode_Auto;
};

struct RSStreamOutputConfig
{
	bool enabled = false;
	bool windowsAudio = true;
	std::string device = "default";
	unsigned bufferMilliseconds = 15;
	unsigned periodMilliseconds = 0;
	int volumePercent = 100;
	bool adaptiveLatency = false;
	bool rawMode = false;
	bool statistics = true;
	bool autoReconnect = true;
};

struct RSConfig
{
	std::optional<bool> enableWasapiOutputs = false;
	bool enableWasapiInputs = false;
	bool enableAsioOutput = false;
	bool enableAsioInputs = false;
	RSAsioConfig asioConfig;
	RSStreamOutputConfig streamOutput;
};

class RSAsioDeviceEnum : public RSBaseDeviceEnum
{
public:
	void SetConfig(const RSAsioConfig& config, bool enableOutputs, bool enableInputs);

protected:
	HRESULT UpdateAvailableDevices(Devices& next) override;

	RSAsioConfig m_Config;
};
