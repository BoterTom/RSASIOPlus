#include "stdafx.h"
#include "DebugDeviceEnum.h"

#include "RSAggregatorDeviceEnum.h"
#include "DebugWrapperDevice.h"

DebugDeviceEnum::DebugDeviceEnum(IMMDeviceEnumerator* enumerator)
	: m_RealEnumerator(enumerator)
{
	if (m_RealEnumerator)
	{
		m_RealEnumerator->AddRef();
		m_DeviceListNeedsUpdate = true;
	}
}

DebugDeviceEnum::~DebugDeviceEnum()
{
	if (m_RealEnumerator)
	{
		m_RealEnumerator->Release();
		m_RealEnumerator = nullptr;
	}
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

	return m_RealEnumerator->RegisterEndpointNotificationCallback(pClient);
}

HRESULT STDMETHODCALLTYPE DebugDeviceEnum::UnregisterEndpointNotificationCallback(IMMNotificationClient *pClient)
{
	RS_INFO << __FUNCTION__ << std::endl;

	return m_RealEnumerator->UnregisterEndpointNotificationCallback(pClient);
}

void DebugDeviceEnum::UpdateAvailableDevices()
{
	RSDeviceCollection aggregatedRenderCollection;
	RSDeviceCollection aggregatedCaptureCollection;

	// release defaults
	for (IMMDevice*& dev : m_DefaultRenderDevices)
	{
		if (dev)
		{
			dev->Release();
			dev = nullptr;
		}
	}
	for (IMMDevice*& dev : m_DefaultCaptureDevices)
	{
		if (dev)
		{
			dev->Release();
			dev = nullptr;
		}
	}

	auto fnUpdateCollection = [](IMMDeviceEnumerator* enumerator, EDataFlow dataFlow, RSDeviceCollection& out, std::array<IMMDevice*, ERole_enum_count>& outDefaults)
	{
		IMMDeviceCollection* collection = nullptr;
		if (SUCCEEDED(enumerator->EnumAudioEndpoints(dataFlow, DEVICE_STATEMASK_ALL, &collection)))
		{
			UINT num = 0;
			collection->GetCount(&num);
			for (UINT i = 0; i < num; ++i)
			{
				IMMDevice* dev = nullptr;
				if (SUCCEEDED(collection->Item(i, &dev)) && dev)
				{
					IMMDevice* debugDev = new DebugWrapperDevice(*dev);
					dev->Release();
					out.AddDevice(debugDev);
					debugDev->Release();
				}
			}

			collection->Release();
		}

		for (int i = eConsole; i < ERole_enum_count; ++i)
		{
			const ERole role = (ERole)i;
			if (!outDefaults[role])
			{
				IMMDevice* defaultDevice = nullptr;

				if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(dataFlow, role, &defaultDevice)))
				{
					outDefaults[role] = new DebugWrapperDevice(*defaultDevice);
					defaultDevice->Release();
				}
			}
		}
	};

	if (m_RealEnumerator)
	{
		fnUpdateCollection(m_RealEnumerator, eRender, aggregatedRenderCollection, m_DefaultRenderDevices);
		fnUpdateCollection(m_RealEnumerator, eCapture, aggregatedCaptureCollection, m_DefaultCaptureDevices);
	}

	m_RenderDevices.UpdateDevicesFromCollection(aggregatedRenderCollection, true);
	m_CaptureDevices.UpdateDevicesFromCollection(aggregatedCaptureCollection, true);

	RS_INFO << __FUNCTION__ << " - " << m_RenderDevices.size() << " render devices, " << m_CaptureDevices.size() << " capture devices" << std::endl;

	m_DeviceListNeedsUpdate = false;
}
