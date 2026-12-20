#pragma once

#include "RSAsioDeviceEnum.h"

class RSAggregatorDeviceEnum;

bool Wants44100();
void Confirm44100();
unsigned GetGameSampleRate();
const RSStreamOutputConfig& GetStreamOutputConfig();
std::wstring GetConfigFilePath();

void SetupDeviceEnumerator(RSAggregatorDeviceEnum& deviceCollection);
