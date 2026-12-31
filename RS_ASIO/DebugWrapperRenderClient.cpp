#include "stdafx.h"
#include "DebugWrapperRenderClient.h"

#define DEBUG_PRINT_HR(hr) if(FAILED(hr)) RS_DEBUG_LOG << "  hr: " << HResultToStr(hr) << std::endl

DebugWrapperRenderClient::DebugWrapperRenderClient(IAudioRenderClient& realClient, const std::wstring& deviceId)
	: m_RealClient(realClient)
	, m_DeviceId(deviceId)
{
	m_RealClient.AddRef();
}

DebugWrapperRenderClient::~DebugWrapperRenderClient()
{
	m_RealClient.Release();
}

HRESULT STDMETHODCALLTYPE DebugWrapperRenderClient::GetBuffer(UINT32 NumFramesRequested, BYTE **ppData)
{
	const HRESULT hr = m_RealClient.GetBuffer(NumFramesRequested, ppData);
	if (m_GetCount < 3 || FAILED(hr))
	{
		RS_DEBUG_LOG << m_DeviceId << " " << __FUNCTION__ << " NumFramesRequested: " << NumFramesRequested << std::endl;
		DEBUG_PRINT_HR(hr);
	}
	return hr;
}

HRESULT STDMETHODCALLTYPE DebugWrapperRenderClient::ReleaseBuffer(UINT32 NumFramesWritten, DWORD dwFlags)
{
	const HRESULT hr = m_RealClient.ReleaseBuffer(NumFramesWritten, dwFlags);
	if (m_GetCount < 3 || FAILED(hr))
	{
		if (m_GetCount < 3) ++m_GetCount;
		RS_DEBUG_LOG << m_DeviceId << " " << __FUNCTION__ << " NumFramesWritten: " << NumFramesWritten << std::endl;
		DEBUG_PRINT_HR(hr);
	}
	return hr;
}
