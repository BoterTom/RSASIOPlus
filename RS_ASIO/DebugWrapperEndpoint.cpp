#include "stdafx.h"
#include "DebugWrapperEndpoint.h"

#define DEBUG_PRINT_HR(hr) if(FAILED(hr)) RS_DEBUG_LOG << "  hr: " << HResultToStr(hr) << std::endl

DebugWrapperEndpoint::DebugWrapperEndpoint(IMMEndpoint& realEndpoint, const std::wstring& deviceId, IMMDevice& owner)
	: m_RealEndpoint(realEndpoint)
	, m_owner(owner), m_DeviceId(deviceId)
{
	m_owner.AddRef(); m_RealEndpoint.AddRef();
}

DebugWrapperEndpoint::~DebugWrapperEndpoint()
{
	m_RealEndpoint.Release(); m_owner.Release();
}

HRESULT STDMETHODCALLTYPE DebugWrapperEndpoint::QueryInterface(REFIID riid, void **ppvObject)
{
	RS_DEBUG_LOG << m_DeviceId << " " << __FUNCTION__ << " riid: " << riid << std::endl;

	HRESULT hr = riid==__uuidof(IMMEndpoint) ? ComBaseUnknown<IMMEndpoint>::QueryInterface(riid,ppvObject)
        : m_owner.QueryInterface(riid,ppvObject);
	DEBUG_PRINT_HR(hr);

	return hr;
}

HRESULT STDMETHODCALLTYPE DebugWrapperEndpoint::GetDataFlow(EDataFlow *pDataFlow)
{
	RS_DEBUG_LOG << m_DeviceId << " " << __FUNCTION__ << std::endl;

	HRESULT hr = m_RealEndpoint.GetDataFlow(pDataFlow);
	DEBUG_PRINT_HR(hr);

	if (SUCCEEDED(hr) && pDataFlow)
	{
		RS_DEBUG_LOG << "  *pDataFlow: " << Dataflow2String(*pDataFlow) << std::endl;
	}

	return hr;
}
