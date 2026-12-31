#include "stdafx.h"
#include "RSDeviceCollection.h"

HRESULT STDMETHODCALLTYPE RSDeviceCollection::GetCount(UINT *pcDevices)
{
	if (!pcDevices) return E_POINTER;
	*pcDevices = static_cast<UINT>(m_Devices.size());
	return S_OK;
}

HRESULT STDMETHODCALLTYPE RSDeviceCollection::Item(UINT nDevice, IMMDevice **ppDevice)
{
	if (!ppDevice) return E_POINTER;
	*ppDevice = nullptr;
	if (nDevice >= m_Devices.size()) return E_INVALIDARG;
	*ppDevice = RetainInterface(m_Devices[nDevice].get()).release();
	return S_OK;
}

void RSDeviceCollection::AddDevice(ScopedInterface<IMMDevice> device)
{
	if (device && std::find(m_Devices.begin(), m_Devices.end(), device) == m_Devices.end())
		m_Devices.push_back(std::move(device));
}

void RSDeviceCollection::AppendActive(const RSDeviceCollection& source, DWORD stateMask)
{
	m_Devices.reserve(m_Devices.size() + source.size());
	for (const auto& device : source.m_Devices)
	{
		DWORD state = 0;
		if (SUCCEEDED(device->GetState(&state)) && (state & stateMask))
			m_Devices.push_back(RetainInterface(device.get()));
	}
}

IMMDevice* RSDeviceCollection::FindById(LPCWSTR id) const
{
	for (const auto& device : m_Devices)
	{
		LPWSTR strId = nullptr;
		if (SUCCEEDED(device->GetId(&strId)) && strId)
		{
			const bool match = lstrcmpW(id, strId) == 0;
			CoTaskMemFree(strId);
			if (match) return device.get();
		}
	}
	return nullptr;
}
