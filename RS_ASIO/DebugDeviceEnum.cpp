#include "stdafx.h"
#include "DebugDeviceEnum.h"
#include "DebugWrapperDevice.h"

DebugDeviceEnum::DebugDeviceEnum(IMMDeviceEnumerator* enumerator)
	: m_RealEnumerator(RetainInterface(enumerator))
{
}

HRESULT STDMETHODCALLTYPE DebugDeviceEnum::QueryInterface(REFIID riid, void **ppvObject)
{
	RS_INFO << __FUNCTION__ << std::endl;

	return RSBaseDeviceEnum::QueryInterface(riid, ppvObject);
}

HRESULT STDMETHODCALLTYPE DebugDeviceEnum::EnumAudioEndpoints(EDataFlow dataFlow, DWORD dwStateMask, IMMDeviceCollection **ppDevices)
{
	RS_INFO << __FUNCTION__ << " - dataFlow: " << Dataflow2String(dataFlow) << " - dwStateMask: " << dwStateMask << std::endl;
	
	HRESULT hr = RSBaseDeviceEnum::EnumAudioEndpoints(dataFlow, dwStateMask, ppDevices);
	RS_INFO << "  hr: " << HResultToStr(hr) << std::endl;
	if (ppDevices)
	{
		RS_INFO << "  *ppDevices: " << *ppDevices << std::endl;
	}

	return hr;
}

HRESULT STDMETHODCALLTYPE DebugDeviceEnum::GetDefaultAudioEndpoint(EDataFlow dataFlow, ERole role, IMMDevice **ppEndpoint)
{
	RS_INFO << __FUNCTION__ << " - dataFlow: " << Dataflow2String(dataFlow) << " - role: " << Role2String(role) << std::endl;

	HRESULT hr = RSBaseDeviceEnum::GetDefaultAudioEndpoint(dataFlow, role, ppEndpoint);
	RS_INFO << "  hr: " << HResultToStr(hr) << std::endl;
	if (ppEndpoint)
	{
		RS_INFO << "  *ppEndpoint: " << *ppEndpoint << std::endl;
	}

	return hr;
}

HRESULT STDMETHODCALLTYPE DebugDeviceEnum::GetDevice(LPCWSTR pwstrId, IMMDevice **ppDevice)
{
	HRESULT hr = RSBaseDeviceEnum::GetDevice(pwstrId, ppDevice);
	RS_INFO << "  hr: " << HResultToStr(hr) << std::endl;
	if (ppDevice)
	{
		RS_INFO << "  *ppEndpoint: " << *ppDevice << std::endl;
	}

	return hr;
}

HRESULT STDMETHODCALLTYPE DebugDeviceEnum::RegisterEndpointNotificationCallback(IMMNotificationClient *pClient)
{
	RS_INFO << __FUNCTION__ << std::endl;

	if (!m_RealEnumerator) return E_UNEXPECTED;
	return m_RealEnumerator->RegisterEndpointNotificationCallback(pClient);
}

HRESULT STDMETHODCALLTYPE DebugDeviceEnum::UnregisterEndpointNotificationCallback(IMMNotificationClient *pClient)
{
	RS_INFO << __FUNCTION__ << std::endl;

	if (!m_RealEnumerator) return E_UNEXPECTED;
	return m_RealEnumerator->UnregisterEndpointNotificationCallback(pClient);
}

HRESULT DebugDeviceEnum::UpdateAvailableDevices(Devices& next)
{
	if (!m_RealEnumerator) return E_UNEXPECTED;
	auto wrap = [](IMMDevice& device) -> IMMDevice* { return new DebugWrapperDevice(device); };
	HRESULT hr = next.render.Append(*m_RealEnumerator, eRender, wrap);
	if (FAILED(hr)) return hr;
	hr = next.capture.Append(*m_RealEnumerator, eCapture, wrap);
	if (FAILED(hr)) return hr;
	RS_INFO << __FUNCTION__ << " - " << next.render.devices.size() << " render devices, "
		<< next.capture.devices.size() << " capture devices" << std::endl;
	return S_OK;
}
