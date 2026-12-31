#pragma once

#include "RSBaseDeviceEnum.h"

class RSAggregatorDeviceEnum : public RSBaseDeviceEnum
{
public:
	void AddDeviceEnumerator(IMMDeviceEnumerator* enumerator, bool enableOutputs, bool enableInputs);

private:
	struct TrackedEnumerator
	{
		ScopedInterface<IMMDeviceEnumerator> enumerator;
		bool enableOutputs;
		bool enableInputs;
	};

	HRESULT UpdateAvailableDevices(Devices& next) override;
	std::vector<TrackedEnumerator> m_Enumerators;
};
