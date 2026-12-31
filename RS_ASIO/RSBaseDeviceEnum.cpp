#include "stdafx.h"
#include "RSBaseDeviceEnum.h"
#include <stdexcept>

HRESULT RSBaseDeviceEnum::Endpoints::Append(IMMDeviceEnumerator& enumerator, EDataFlow flow, Wrap wrap)
{
	IMMDeviceCollection* raw = nullptr;
	HRESULT hr = enumerator.EnumAudioEndpoints(flow, DEVICE_STATEMASK_ALL, &raw);
	if (FAILED(hr)) return hr;
	if (!raw) return E_UNEXPECTED;
	ScopedInterface<IMMDeviceCollection> collection(raw);

	UINT count = 0;
	hr = collection->GetCount(&count);
	if (FAILED(hr)) return hr;
	for (UINT i = 0; i < count; ++i)
	{
		IMMDevice* item = nullptr;
		hr = collection->Item(i, &item);
		if (FAILED(hr)) return hr;
		if (!item) return E_UNEXPECTED;
		ScopedInterface<IMMDevice> device(item);
		if (wrap) device.reset(wrap(*device));
		devices.AddDevice(std::move(device));
	}

	for (int role = eConsole; role < ERole_enum_count; ++role)
	{
		if (defaults[role]) continue;
		IMMDevice* item = nullptr;
		hr = enumerator.GetDefaultAudioEndpoint(flow, static_cast<ERole>(role), &item);
		if (hr == E_NOTFOUND) continue;
		if (FAILED(hr)) return hr;
		if (!item) return E_UNEXPECTED;
		defaults[role].reset(item);
		if (wrap) defaults[role].reset(wrap(*item));
	}
	return S_OK;
}

HRESULT RSBaseDeviceEnum::EnsureDevices()
{
	std::lock_guard<std::mutex> lock(m_RefreshMutex);
	if (!m_DeviceListNeedsUpdate) return S_OK;
	try
	{
		// Publish both directions and their defaults together. Retry failed refreshes.
		auto next = std::make_unique<Devices>();
		const HRESULT hr = UpdateAvailableDevices(*next);
		if (FAILED(hr)) return hr;
		m_Devices = std::move(next);
		m_DeviceListNeedsUpdate = false;
		return S_OK;
	}
	catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }
	catch (...) { return E_FAIL; }
}

HRESULT STDMETHODCALLTYPE RSBaseDeviceEnum::EnumAudioEndpoints(EDataFlow dataFlow, DWORD dwStateMask, IMMDeviceCollection **ppDevices)
{
	if (!ppDevices) return E_POINTER;
	*ppDevices = nullptr;
	if (dataFlow != eRender && dataFlow != eCapture && dataFlow != eAll) return E_INVALIDARG;
	const HRESULT hr = EnsureDevices();
	if (FAILED(hr)) return hr;
	try
	{
		ScopedInterface<RSDeviceCollection> result(new RSDeviceCollection());
		if (dataFlow != eCapture) result->AppendActive(m_Devices->render.devices, dwStateMask);
		if (dataFlow != eRender) result->AppendActive(m_Devices->capture.devices, dwStateMask);
		*ppDevices = result.release();
		return S_OK;
	}
	catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }
	catch (const std::length_error&) { return E_OUTOFMEMORY; }
}

HRESULT STDMETHODCALLTYPE RSBaseDeviceEnum::GetDefaultAudioEndpoint(EDataFlow dataFlow, ERole role, IMMDevice **ppEndpoint)
{
	if (!ppEndpoint) return E_POINTER;
	*ppEndpoint = nullptr;
	if ((dataFlow != eRender && dataFlow != eCapture) || static_cast<unsigned>(role) >= ERole_enum_count)
		return E_INVALIDARG;
	const HRESULT hr = EnsureDevices();
	if (FAILED(hr)) return hr;
	const auto& endpoints = dataFlow == eRender ? m_Devices->render : m_Devices->capture;
	*ppEndpoint = RetainInterface(endpoints.defaults[role].get()).release();
	return *ppEndpoint ? S_OK : E_NOTFOUND;
}

HRESULT STDMETHODCALLTYPE RSBaseDeviceEnum::GetDevice(LPCWSTR pwstrId, IMMDevice **ppDevice)
{
	if (!ppDevice) return E_POINTER;
	*ppDevice = nullptr;
	if (!pwstrId) return E_POINTER;
	const HRESULT hr = EnsureDevices();
	if (FAILED(hr)) return hr;
	auto* dev = m_Devices->render.devices.FindById(pwstrId);
	if (!dev) dev = m_Devices->capture.devices.FindById(pwstrId);
	*ppDevice = RetainInterface(dev).release();
	return *ppDevice ? S_OK : E_NOTFOUND;
}

HRESULT STDMETHODCALLTYPE RSBaseDeviceEnum::RegisterEndpointNotificationCallback(IMMNotificationClient *pClient)
{
	return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE RSBaseDeviceEnum::UnregisterEndpointNotificationCallback(IMMNotificationClient *pClient)
{
	return E_NOTIMPL;
}
