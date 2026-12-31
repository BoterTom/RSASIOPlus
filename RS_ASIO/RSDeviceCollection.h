#pragma once

#include "ComBaseUnknown.h"
#include "ScopedInterface.h"

class RSDeviceCollection : public ComBaseUnknown<IMMDeviceCollection>
{
public:
	HRESULT STDMETHODCALLTYPE GetCount(UINT *pcDevices) override;
	HRESULT STDMETHODCALLTYPE Item(UINT nDevice, IMMDevice **ppDevice) override;

	void AddDevice(ScopedInterface<IMMDevice> device);
	void AppendActive(const RSDeviceCollection& source, DWORD stateMask);
	IMMDevice* FindById(LPCWSTR id) const;
	size_t size() const { return m_Devices.size(); }

private:
	std::vector<ScopedInterface<IMMDevice>> m_Devices;
};
