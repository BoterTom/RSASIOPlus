#include "stdafx.h"
#include "DebugWrapperDevice.h"
#include "ScopedInterface.h"
#include "DebugWrapperAudioClient.h"
#include "DebugWrapperDevicePropertyStore.h"
#include "DebugWrapperEndpoint.h"
#include "DebugWrapperAudioEndpointVolume.h"

#define DEBUG_PRINT_HR(hr) if(FAILED(hr)) RS_DEBUG_LOG << "  hr: " << HResultToStr(hr) << std::endl;

DebugWrapperDevice::DebugWrapperDevice(IMMDevice& realDevice)
	: m_RealDevice(realDevice)
{
	LPWSTR id = nullptr;
	if (SUCCEEDED(realDevice.GetId(&id)) && id)
	{
		std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owner(id, &CoTaskMemFree);
		m_Id = id;
	}
	realDevice.AddRef();
}

DebugWrapperDevice::~DebugWrapperDevice()
{
	m_RealDevice.Release();
}

HRESULT STDMETHODCALLTYPE DebugWrapperDevice::QueryInterface(REFIID riid, void **ppvObject)
{
	if (!ppvObject) return E_POINTER;
	*ppvObject = nullptr;
	RS_DEBUG_LOG << m_Id << " " << __FUNCTION__ << " - riid: " << riid << std::endl;
	if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMDevice))
		return ComBaseUnknown<IMMDevice>::QueryInterface(riid, ppvObject);
	if (riid != __uuidof(IMMEndpoint))
		return m_RealDevice.QueryInterface(riid, ppvObject);

	IMMEndpoint* endpoint = nullptr;
	const HRESULT hr = m_RealDevice.QueryInterface(IID_PPV_ARGS(&endpoint));
	DEBUG_PRINT_HR(hr);
	if (FAILED(hr)) return hr;
	if (!endpoint) return E_UNEXPECTED;
	ScopedInterface<IMMEndpoint> owner(endpoint);
	try { *ppvObject = new DebugWrapperEndpoint(*endpoint, m_Id, *this); }
	catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }
	return hr;
}

template<class Interface, class Wrapper>
static HRESULT ActivateWrapped(IMMDevice& device, DWORD context, PROPVARIANT* params, const std::wstring& id, void** out)
{
	Interface* real = nullptr;
	const HRESULT hr = device.Activate(__uuidof(Interface), context, params, reinterpret_cast<void**>(&real));
	if (FAILED(hr)) return hr;
	if (!real) return E_UNEXPECTED;
	ScopedInterface<Interface> owner(real);
	try { *out = static_cast<Interface*>(new Wrapper(*real, id)); }
	catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }
	return hr;
}

HRESULT STDMETHODCALLTYPE DebugWrapperDevice::Activate(REFIID iid, DWORD dwClsCtx, PROPVARIANT *pActivationParams, void **ppInterface)
{
	if (!ppInterface) return E_POINTER;
	*ppInterface = nullptr;
	RS_DEBUG_LOG << m_Id << " " << __FUNCTION__ << " - Activate iid: " << iid << " dwClsCtx: " << std::hex << dwClsCtx << std::endl;
	HRESULT hr;
	if (iid == __uuidof(IAudioClient) || iid == __uuidof(IAudioClient2) || iid == __uuidof(IAudioClient3))
	{
		hr = ActivateWrapped<IAudioClient3, DebugWrapperAudioClient3>(m_RealDevice, dwClsCtx, pActivationParams, m_Id, ppInterface);
		if (FAILED(hr) && hr != E_OUTOFMEMORY && iid != __uuidof(IAudioClient3))
			hr = ActivateWrapped<IAudioClient2, DebugWrapperAudioClient2<>>(m_RealDevice, dwClsCtx, pActivationParams, m_Id, ppInterface);
		if (FAILED(hr) && hr != E_OUTOFMEMORY && iid == __uuidof(IAudioClient))
			hr = ActivateWrapped<IAudioClient, DebugWrapperAudioClient<>>(m_RealDevice, dwClsCtx, pActivationParams, m_Id, ppInterface);
	}
	else if (iid == __uuidof(IAudioEndpointVolume))
		hr = ActivateWrapped<IAudioEndpointVolume, DebugWrapperAudioEndpointVolume>(m_RealDevice, dwClsCtx, pActivationParams, m_Id, ppInterface);
	else
		hr = m_RealDevice.Activate(iid, dwClsCtx, pActivationParams, ppInterface);
	DEBUG_PRINT_HR(hr);
	return hr;
}

HRESULT STDMETHODCALLTYPE DebugWrapperDevice::OpenPropertyStore(DWORD stgmAccess, IPropertyStore **ppProperties)
{
	if (!ppProperties) return E_POINTER;
	*ppProperties = nullptr;
	RS_DEBUG_LOG << m_Id << " " << __FUNCTION__ << " - stgmAccess: " << std::hex << stgmAccess << std::endl;
	IPropertyStore* store = nullptr;
	const HRESULT hr = m_RealDevice.OpenPropertyStore(stgmAccess, &store);
	DEBUG_PRINT_HR(hr);
	if (FAILED(hr)) return hr;
	if (!store) return E_UNEXPECTED;
	ScopedInterface<IPropertyStore> owner(store);
	try { *ppProperties = new DebugWrapperDevicePropertyStore(*store, m_Id); }
	catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }
	return hr;
}

HRESULT STDMETHODCALLTYPE DebugWrapperDevice::GetId(LPWSTR *ppstrId)
{
	if (!ppstrId) return E_POINTER;
	*ppstrId = nullptr;
	HRESULT hr = m_RealDevice.GetId(ppstrId);
	DEBUG_PRINT_HR(hr);
	return hr;
}

HRESULT STDMETHODCALLTYPE DebugWrapperDevice::GetState(DWORD *pdwState)
{
	HRESULT hr = m_RealDevice.GetState(pdwState);
	DEBUG_PRINT_HR(hr);
	return hr;
}
