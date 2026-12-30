#include "stdafx.h"
#include "ScopedInterface.h"
#include "RSAggregatorDeviceEnum.h"
#include "RSAsioDeviceEnum.h"
#include "Configurator.h"
#include "AsioHelpers.h"
#include "AsioSharedHost.h"

static void LoadConfigIni(RSConfig& out);

static RSConfig& GetConfig()
{
	static RSConfig config = []()
	{
		RSConfig loaded;
		LoadConfigIni(loaded);
		return loaded;
	}();
	return config;
}

static unsigned activeRate = 48000;
// Only the rate is needed during DLL loading. Defer device and stream
// configuration until the first enumeration.
bool Wants44100()
{
    wchar_t value[16]{};
    GetPrivateProfileStringW(L"Config",L"GameSampleRate44100",L"0",value,16,GetConfigFilePath().c_str());
    return !wcscmp(value,L"1") || !_wcsicmp(value,L"true") || !_wcsicmp(value,L"yes");
}
void Confirm44100() { activeRate = 44100; }
unsigned GetGameSampleRate() { return activeRate; }

const RSStreamOutputConfig& GetStreamOutputConfig()
{
	return GetConfig().streamOutput;
}


static void AddWasapiDevices(RSAggregatorDeviceEnum& rsEnum, bool enableOutputs, bool enableInputs)
{
	if (!enableOutputs && !enableInputs)
		return;

	IMMDeviceEnumerator* wasapiEnum = nullptr;
	HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&wasapiEnum);
	if (SUCCEEDED(hr) && wasapiEnum)
	{
		ScopedInterface<IMMDeviceEnumerator> owner(wasapiEnum);
        rsEnum.AddDeviceEnumerator(owner.get(),enableOutputs,enableInputs);
	}
}

static void AddAsioDevices(RSAggregatorDeviceEnum& rsEnum, bool enableOutputs, bool enableInputs)
{
	ScopedInterface<RSAsioDeviceEnum> asioEnum(new RSAsioDeviceEnum());
	asioEnum->SetConfig(GetConfig().asioConfig);

	rsEnum.AddDeviceEnumerator(asioEnum.get(), enableOutputs, enableInputs);
}

void SetupDeviceEnumerator(RSAggregatorDeviceEnum& rsEnum)
{
	RSConfig& config = GetConfig();

	if (!config.enableWasapiOutputs.has_value())
	{
		if (IDYES == MessageBoxA(GetGameWindow(), "Use WASAPI output only?", "RS ASIO", MB_YESNO | MB_ICONQUESTION | MB_SYSTEMMODAL | MB_SETFOREGROUND))
		{
			config.enableWasapiOutputs = true;
			config.enableAsioOutput = false;
		}
		else
		{
			config.enableWasapiOutputs = false;
		}
	}

	if (config.enableAsioOutput || config.enableAsioInputs)
	{
		AddAsioDevices(rsEnum, config.enableAsioOutput, config.enableAsioInputs);
	}
	AddWasapiDevices(rsEnum, config.enableWasapiOutputs.value_or(false), config.enableWasapiInputs);
}

std::wstring GetConfigFilePath()
{
	return GetGamePath() + L"RS_ASIO.ini";
}

static std::string trimString(const std::string& s)
{
	const size_t first = s.find_first_not_of(" \t\r\n");
	if (first == std::string::npos)
		return std::string();
	return s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
}

static std::string toLowerString(const std::string s)
{
	std::string res = s;
	std::transform(res.begin(), res.end(), res.begin(), [](unsigned char c) { return std::tolower(c); });
	return res;
}

static bool parseBoolString(const std::string& s, bool& out)
{
	if (s.empty())
		return false;

	if (s == "1")
	{
		out = true;
		return true;
	}
	if (s == "0")
	{
		out = false;
		return true;
	}

	std::string sl = toLowerString(s);
	if (sl == "true" || sl == "yes")
	{
		out = true;
		return true;
	}
	if (sl == "false" || sl == "no")
	{
		out = false;
		return true;
	}

	return false;
}

static bool parseIntString(const std::string& s, int& out)
{
	if (s.empty())
		return false;

	try
	{
		size_t parsed = 0;
		const int value = std::stoi(s, &parsed);
		if (parsed != s.size())
			return false;
		out = value;
	}
	catch (...)
	{
		return false;
	}

	return true;
}

template<class AudioConfig>
static void ParseControl(AudioConfig& cfg,const std::string& key,const std::string& value,size_t line)
{
    if (key=="enablesoftwareendpointvolumecontrol") parseBoolString(value,cfg.enableSoftwareEndpointVolumeControl);
    else if (key=="enablesoftwaremastervolumecontrol") parseBoolString(value,cfg.enableSoftwareMasterVolumeControl);
    else if (key=="softwaremastervolumepercent") {
        int n=0;
        if (parseIntString(value,n) && n>=0 && n<=1000) cfg.softwareMasterVolumePercent=n;
        else RS_ERROR << "SoftwareMasterVolumePercent must be 0..1000 at line " << line << std::endl;
    } else if (key=="enablerefcounthack") {
        bool b=false;
        if (parseBoolString(value,b)) cfg.enableRefCountHack=b;
    }
}

static void LoadConfigIni(RSConfig& out)
{
	const auto cfgPath = GetConfigFilePath();
	if (cfgPath.size() == 0)
		return;

	std::ifstream file;
	file.open(cfgPath, std::ifstream::in);
	if (!file.is_open())
	{
		RS_INFO << "failed to open config file" << std::endl;
		return;
	}

	enum
	{
		SectionNone,
		SectionConfig,
		SectionAsio,
		SectionAsioOut,
		SectionAsioIn0,
		SectionAsioIn1,
		SectionAsioInMic,
		SectionStreamOutput,
	} currentSection = SectionNone;

	bool isOldWasapiCfgMode = true;

	std::string currentLine;
	size_t line = 0;
	while (std::getline(file, currentLine))
	{
		++line;
		if (line == 1 && currentLine.compare(0, 3, "\xef\xbb\xbf") == 0) currentLine.erase(0, 3);
		currentLine = trimString(currentLine);
		if (currentLine.empty())
			continue;

		// new section
		if (currentLine[0] == '[')
		{
			currentSection = SectionNone;
			size_t pos = currentLine.find(']');
			if (pos != (currentLine.length()-1))
			{
				RS_ERROR << __FUNCTION__ << " - malformed ini section found at line " << line << std::endl;
			}
			else
			{
				std::string sectionName = toLowerString(currentLine.substr(1, currentLine.length() - 2));
				if (sectionName == "config")
					currentSection = SectionConfig;
				else if (sectionName == "asio")
					currentSection = SectionAsio;
				else if (sectionName == "asio.output")
					currentSection = SectionAsioOut;
				else if (sectionName == "asio.input.0")
					currentSection = SectionAsioIn0;
				else if (sectionName == "asio.input.1")
					currentSection = SectionAsioIn1;
				else if (sectionName == "asio.input.mic")
					currentSection = SectionAsioInMic;
				else if (sectionName == "stream.output")
					currentSection = SectionStreamOutput;
			}
		}
		else if (currentLine[0] == ';' || currentLine[0] == '#')
		{}
		else
		{
			// not even worth checking what this is until we're in a section
			if (currentSection == SectionNone)
				continue;

			std::string key, val;

			const size_t posEqual = currentLine.find('=');
			if (posEqual != std::string::npos)
			{
				key = toLowerString(trimString(currentLine.substr(0, posEqual)));
				val = trimString(currentLine.substr(posEqual + 1));
			}

			const bool streamTiming = currentSection == SectionStreamOutput &&
				(key == "buffermilliseconds" || key == "periodmilliseconds");
			if (!key.empty() && (!val.empty() || streamTiming))
			{
				if (currentSection == SectionConfig)
				{
					if (key == "enablewasapioutputs")
					{
						isOldWasapiCfgMode = false;
						bool v = false;
						if (parseBoolString(val, v))
						{
							out.enableWasapiOutputs = v;
						}
						else
						{
							int i = 0;
							if (parseIntString(val, i) && i < 0)
							{
								out.enableWasapiOutputs.reset();
							}
						}
					}
					else if (key == "enablewasapiinputs")
					{
						isOldWasapiCfgMode = false;
						parseBoolString(val, out.enableWasapiInputs);
					}
					else if (key == "enablewasapi")
					{
						if (isOldWasapiCfgMode)
						{
							bool v = false;
							parseBoolString(val, v);
							out.enableWasapiOutputs = out.enableWasapiInputs = v;
						}
					}
					else if (key == "enableasio")
					{
						parseBoolString(val, out.enableAsioOutput);
						out.enableAsioInputs = out.enableAsioOutput;
					}
				}
				else if (currentSection == SectionAsio)
				{
					if (key == "buffersizemode")
					{
						const std::string valLower = toLowerString(val);
						if (valLower == "driver")
						{
							out.asioConfig.bufferMode = RSAsioDevice::BufferSizeMode_Driver;
						}
						else if (valLower == "host")
						{
							out.asioConfig.bufferMode = RSAsioDevice::BufferSizeMode_Host;
						}
						else if (valLower == "custom")
						{
							out.asioConfig.bufferMode = RSAsioDevice::BufferSizeMode_Custom;
						}
						else
						{
							RS_ERROR << __FUNCTION__ << " - invalid value for buffer size mode. valid values are \"driver\", \"host\", \"custom\". line: " << line << std::endl;
						}
					}
					else if (key == "custombuffersize")
					{
						int s = 0;
						if (parseIntString(val, s) && s > 0)
						{
							out.asioConfig.customBufferSize = (unsigned)s;
						}
						else
						{
							RS_ERROR << __FUNCTION__ << " - invalid value for buffer size, value should be an integer starting at 1. line: " << line << std::endl;
						}
					}
					else if (key == "resamplingmode")
					{
						const std::string valLower = toLowerString(val);
						if (valLower == "disabled" || valLower == "0" || valLower == "false")
						{
							out.asioConfig.resamplingMode = AsioSharedHost::ResamplingMode_Disabled;
						}
						else if (valLower == "always")
						{
							out.asioConfig.resamplingMode = AsioSharedHost::ResamplingMode_Always;
						}
						else if (valLower == "auto" || valLower == "1" || valLower == "true")
						{
							out.asioConfig.resamplingMode = AsioSharedHost::ResamplingMode_Auto;
						}
						else
						{
							RS_ERROR << __FUNCTION__ << " - invalid value for resampling mode. valid values are \"disabled\", \"always\", \"auto\". line: " << line << std::endl;
						}
					}
				}
				else if (currentSection == SectionAsioOut)
				{
					if (key == "driver")
						out.asioConfig.output.asioDriverName = val;
					else if (key == "basechannel")
					{
						int c = 0;
						if (parseIntString(val, c) && c >= 0 && c < 65535)
						{
							out.asioConfig.output.baseChannel = (unsigned)c;
						}
						else
						{
							RS_ERROR << __FUNCTION__ << " - invalid value for channel, value should be an integer starting at zero. line: " << line << std::endl;
						}
					}
					else if (key == "altbasechannel")
					{
						if (val.length() > 0)
						{
							int c = 0;
							if (parseIntString(val, c) && c >= 0 && c < 65535)
							{
								out.asioConfig.output.altBaseChannel = (unsigned)c;
							}
							else
							{
								RS_ERROR << __FUNCTION__ << " - invalid value for channel, value should be an integer starting at zero. line: " << line << std::endl;
							}
						}
					}
					else ParseControl(out.asioConfig.output,key,val,line);
				}
				else if (currentSection == SectionAsioIn0 || currentSection == SectionAsioIn1 || currentSection == SectionAsioInMic)
				{
					RSAsioInputConfig& asioInputConfig = out.asioConfig.inputs[currentSection - SectionAsioIn0];

					if (currentSection == SectionAsioInMic)
						asioInputConfig.microphone = true;

					if (key == "driver")
						asioInputConfig.asioDriverName = val;
					else if (key == "channel")
					{
						int c = 0;
						if (parseIntString(val, c) && c >= 0 && c < 65535)
						{
							asioInputConfig.useChannel = (unsigned)c;
						}
						else
						{
							RS_ERROR << __FUNCTION__ << " - invalid value for channel, value should be an integer starting at zero. line: " << line << std::endl;
						}
					}
					else ParseControl(asioInputConfig,key,val,line);
				}
				else if (currentSection == SectionStreamOutput)
				{
					auto& stream = out.streamOutput;
					const char* sectionLabel = "Stream.Output";
					if (key == "enable" || key == "enabled")
						parseBoolString(val, stream.enabled);
					else if (key == "type")
					{
						const std::string type = toLowerString(val);
						stream.windowsAudio = (type == "windowsaudio" || type == "wasapi");
						if (!stream.windowsAudio)
							RS_ERROR << __FUNCTION__ << " - unsupported " << sectionLabel << " Type: " << val << std::endl;
					}
					else if (key == "device")
						stream.device = val;
					else if (streamTiming)
					{
						const bool buffer = key == "buffermilliseconds";
						auto& setting = buffer ? stream.bufferMilliseconds : stream.periodMilliseconds;
						const int minMs = buffer ? 5 : 1, maxMs = buffer ? 500 : 100;
						int value = 0;
						if (parseIntString(val, value) && (value == 0 || (value >= minMs && value <= maxMs)))
							setting = static_cast<unsigned>(value);
						else
							RS_ERROR << std::dec << sectionLabel << " line " << line << " - invalid "
								<< (buffer ? "BufferMilliseconds=" : "PeriodMilliseconds=") << (val.empty() ? "<empty>" : val)
								<< ". Expected 0 or " << minMs << ".." << maxMs
								<< ". Keeping " << setting << (setting ? " ms" : " (auto)") << std::endl;
					}
					else if (key == "volumepercent")
					{
						int value = 0;
						if (parseIntString(val, value) && value >= 0 && value <= 200)
							stream.volumePercent = value;
						else
							RS_ERROR << __FUNCTION__ << " - " << sectionLabel << " VolumePercent must be 0..200" << std::endl;
					}
					else if (key == "adaptivelatency")
						parseBoolString(val, stream.adaptiveLatency);
					else if (key == "statistics")
						parseBoolString(val, stream.statistics);
					else if (key == "autoreconnect")
						parseBoolString(val, stream.autoReconnect);
					else if (key == "rawmode")
						parseBoolString(val, stream.rawMode);
				}
			}
		}
	}
}
