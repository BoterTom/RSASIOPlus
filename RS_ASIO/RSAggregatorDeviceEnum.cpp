#include "stdafx.h"
#include "RSAggregatorDeviceEnum.h"

void RSAggregatorDeviceEnum::AddDeviceEnumerator(IMMDeviceEnumerator* enumerator, bool enableOutputs, bool enableInputs)
{
	if (!enumerator || !(enableOutputs || enableInputs)) return;
	m_DeviceListNeedsUpdate = true;
	for (auto& entry : m_Enumerators)
	{
		if (entry.enumerator.get() != enumerator) continue;
		entry.enableOutputs |= enableOutputs;
		entry.enableInputs |= enableInputs;
		return;
	}
	m_Enumerators.push_back({ RetainInterface(enumerator), enableOutputs, enableInputs });
}

HRESULT RSAggregatorDeviceEnum::UpdateAvailableDevices(Devices& next)
{
	RS_INFO << __FUNCTION__ << std::endl;
	for (const auto& entry : m_Enumerators)
	{
		if (entry.enableOutputs)
		{
			const HRESULT hr = next.render.Append(*entry.enumerator, eRender);
			if (FAILED(hr)) return hr;
		}
		if (entry.enableInputs)
		{
			const HRESULT hr = next.capture.Append(*entry.enumerator, eCapture);
			if (FAILED(hr)) return hr;
		}
	}
	return S_OK;
}
