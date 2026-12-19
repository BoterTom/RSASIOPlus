#pragma once

#include "RSAsioDeviceEnum.h"

class RSAggregatorDeviceEnum;

unsigned GetGameSampleRate();
const RSStreamOutputConfig& GetStreamOutputConfig();
std::wstring GetConfigFilePath();

void SetupDeviceEnumerator(RSAggregatorDeviceEnum& deviceCollection);
