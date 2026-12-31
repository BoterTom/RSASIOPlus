#pragma once

#include "RSDeviceCollection.h"
#include <mutex>

class RSBaseDeviceEnum : public ComBaseUnknown<IMMDeviceEnumerator>
{
public:
	RSBaseDeviceEnum() = default;
	RSBaseDeviceEnum(const RSBaseDeviceEnum&) = delete;
	RSBaseDeviceEnum(RSBaseDeviceEnum&&) = delete;
	~RSBaseDeviceEnum() override = default;

	virtual HRESULT STDMETHODCALLTYPE EnumAudioEndpoints(EDataFlow dataFlow, DWORD dwStateMask, IMMDeviceCollection **ppDevices) override;
	virtual HRESULT STDMETHODCALLTYPE GetDefaultAudioEndpoint(EDataFlow dataFlow, ERole role, IMMDevice **ppEndpoint) override;
	virtual HRESULT STDMETHODCALLTYPE GetDevice(LPCWSTR pwstrId, IMMDevice **ppDevice) override;
	virtual HRESULT STDMETHODCALLTYPE RegisterEndpointNotificationCallback(IMMNotificationClient *pClient) override;
	virtual HRESULT STDMETHODCALLTYPE UnregisterEndpointNotificationCallback(IMMNotificationClient *pClient) override;

protected:
	struct Endpoints
	{
		RSDeviceCollection devices;
		std::array<ScopedInterface<IMMDevice>, ERole_enum_count> defaults;
		using Wrap = IMMDevice* (*)(IMMDevice&);
		HRESULT Append(IMMDeviceEnumerator& enumerator, EDataFlow flow, Wrap wrap = nullptr);
	};

	struct Devices
	{
		Endpoints render, capture;
	};

	virtual HRESULT UpdateAvailableDevices(Devices& next) = 0;
	// Configuration is finalized before the enumerator is handed to the game.
	bool m_DeviceListNeedsUpdate = true;

private:
	HRESULT EnsureDevices();
	std::mutex m_RefreshMutex;
	std::unique_ptr<Devices> m_Devices;
};
