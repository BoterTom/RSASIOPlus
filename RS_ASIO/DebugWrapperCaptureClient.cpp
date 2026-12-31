#include "stdafx.h"
#include "DebugWrapperCaptureClient.h"

#define DEBUG_PRINT_HR(hr) if(FAILED(hr)) RS_DEBUG_LOG << "  hr: " << HResultToStr(hr) << std::endl

DebugWrapperCaptureClient::DebugWrapperCaptureClient(IAudioCaptureClient& realClient, const std::wstring& deviceId)
	: m_RealClient(realClient)
	, m_DeviceId(deviceId)
{
	m_RealClient.AddRef();
}

DebugWrapperCaptureClient::~DebugWrapperCaptureClient()
{
	m_RealClient.Release();
}

HRESULT STDMETHODCALLTYPE DebugWrapperCaptureClient::GetBuffer(BYTE **ppData, UINT32 *pNumFramesToRead, DWORD *pdwFlags, UINT64 *pu64DevicePosition, UINT64 *pu64QPCPosition)
{
	const HRESULT hr = m_RealClient.GetBuffer(ppData, pNumFramesToRead, pdwFlags, pu64DevicePosition, pu64QPCPosition);
	if (m_GetCount < 3 || FAILED(hr))
	{
		RS_DEBUG_LOG << m_DeviceId << " " << __FUNCTION__ << std::endl;
		DEBUG_PRINT_HR(hr);
	}
	return hr;
}

HRESULT STDMETHODCALLTYPE DebugWrapperCaptureClient::ReleaseBuffer(UINT32 NumFramesRead)
{
	const HRESULT hr = m_RealClient.ReleaseBuffer(NumFramesRead);
	if (m_GetCount < 3 || FAILED(hr))
	{
		if (m_GetCount < 3) ++m_GetCount;
		RS_DEBUG_LOG << m_DeviceId << " " << __FUNCTION__ << " NumFramesRead: " << NumFramesRead << std::endl;
		DEBUG_PRINT_HR(hr);
	}
	return hr;
}

HRESULT STDMETHODCALLTYPE DebugWrapperCaptureClient::GetNextPacketSize(UINT32 *pNumFramesInNextPacket)
{
	const HRESULT hr = m_RealClient.GetNextPacketSize(pNumFramesInNextPacket);
	if (m_GetCount < 3 || FAILED(hr))
	{
		RS_DEBUG_LOG << m_DeviceId << " " << __FUNCTION__ << std::endl;
		if (SUCCEEDED(hr) && pNumFramesInNextPacket)
		{
			RS_DEBUG_LOG << "  *pNumFramesInNextPacket: " << *pNumFramesInNextPacket << std::endl;
		}
		DEBUG_PRINT_HR(hr);
	}
	return hr;
}
