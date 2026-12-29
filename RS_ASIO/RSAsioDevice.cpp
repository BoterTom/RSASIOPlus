#include "stdafx.h"
#include "AsioSharedHost.h"
#include "RSAsioDevice.h"
#include "RSAsioDevicePropertyStore.h"
#include "RSAsioAudioClient.h"
#include "RSAsioAudioEndpointVolume.h"
#include "VolumeTaper.h"

RSAsioDevice::RSAsioDevice(AsioSharedHost& asioSharedHost, const std::wstring& id, const Config& config)
	: m_AsioSharedHost(asioSharedHost)
	, m_Id(id)
	, m_Config(config)
{
	m_AsioSharedHost.AddRef();
}

RSAsioDevice::~RSAsioDevice()
{
	m_AsioSharedHost.Release();
}

HRESULT STDMETHODCALLTYPE RSAsioDevice::QueryInterface(REFIID riid, void **ppvObject)
{
	if (!ppvObject)
		return E_POINTER;
	*ppvObject = nullptr;

	if (riid == __uuidof(IMMEndpoint))
	{
		*ppvObject = new(std::nothrow) RSAsioEndpoint(*this, m_Config.isOutput ? eRender : eCapture);
		return *ppvObject ? S_OK : E_OUTOFMEMORY;
	}

	return ComBaseUnknown<IMMDevice>::QueryInterface(riid, ppvObject);
}

HRESULT STDMETHODCALLTYPE RSAsioDevice::Activate(REFIID iid, DWORD dwClsCtx, PROPVARIANT *pActivationParams, void **ppInterface)
{
	if (!ppInterface)
		return E_POINTER;
	*ppInterface = nullptr;

	if (iid == __uuidof(IAudioClient) || iid == __uuidof(IAudioClient2) || iid == __uuidof(IAudioClient3))
	{
		try { *ppInterface = new RSAsioAudioClient(*this); } catch(const std::bad_alloc&) { return E_OUTOFMEMORY; }
		return S_OK;
	}
	else if (iid == __uuidof(IAudioEndpointVolume))
	{
		*ppInterface = new(std::nothrow) RSAsioAudioEndpointVolume(*this);
        if (!*ppInterface) return E_OUTOFMEMORY;
		return S_OK;
	}

	return E_NOINTERFACE;
}

HRESULT STDMETHODCALLTYPE RSAsioDevice::OpenPropertyStore(DWORD stgmAccess, IPropertyStore **ppProperties)
{
	if (!ppProperties)
		return E_POINTER;
	*ppProperties = nullptr;

	if (stgmAccess != STGM_READ)
		return E_FAIL;

	*ppProperties = new(std::nothrow) RSAsioDevicePropertyStore(*this);
    if (!*ppProperties) return E_OUTOFMEMORY;

	return S_OK;
}

HRESULT STDMETHODCALLTYPE RSAsioDevice::GetId(LPWSTR *ppstrId)
{
	if (!ppstrId)
		return E_POINTER;
	*ppstrId = nullptr;

	const size_t numCharacters = m_Id.length();
	const size_t numBytes = (numCharacters + 1) * sizeof(*m_Id.c_str());
	LPWSTR str = (LPWSTR)CoTaskMemAlloc(numBytes);
	if (!str)
		return E_OUTOFMEMORY;
	memcpy(str, m_Id.c_str(), numBytes);

	*ppstrId = str;

	return S_OK;
}

HRESULT STDMETHODCALLTYPE RSAsioDevice::GetState(DWORD *pdwState)
{
	if (!pdwState)
		return E_POINTER;

	*pdwState = DEVICE_STATE_ACTIVE;

	return S_OK;
}

AsioSharedHost& RSAsioDevice::GetAsioHost()
{
	return m_AsioSharedHost;
}

unsigned RSAsioDevice::GetNumWasapiChannels() const
{
	return std::max<unsigned>(m_Config.numAsioChannels, 2);
}

bool RSAsioDevice::SetEndpointVolumeLevelScalar(float fLevel)
{
	if (!m_Config.enableSoftwareEndpointVolmeControl)
		return false;
	// Precompute the taper off the audio callback.
	std::lock_guard<std::mutex> lock(m_EndpointVolumeSetMutex);
	m_SoftwareEndpointVolumeAmplitude.store(VolumeTaper::ScalarToAmplitude(fLevel), std::memory_order_relaxed);
	m_SoftwareEndpointVolumeScalar.store(fLevel, std::memory_order_release);
	if (m_Config.inputVolumeWrites)
		m_Config.inputVolumeWrites->fetch_add(1, std::memory_order_relaxed);
	return true;
}

float RSAsioDevice::GetEndpointVolumeLevelScalar() const
{
	return m_SoftwareEndpointVolumeScalar.load(std::memory_order_acquire);
}

bool RSAsioDevice::SetMasterVolumeLevelScalar(float fLevel)
{
	if (!m_Config.enableSoftwareMasterVolumeControl)
		return false;
	m_SoftwareMasterVolumeScalar.store(fLevel, std::memory_order_relaxed);
	return true;
}

float RSAsioDevice::GetMasterVolumeLevelScalar() const
{
	return m_SoftwareMasterVolumeScalar.load(std::memory_order_relaxed);
}

bool RSAsioDevice::GetSoftwareVolumeScalar(float* pOutScalar) const
{
	if (!m_Config.enableSoftwareEndpointVolmeControl && !m_Config.enableSoftwareMasterVolumeControl)
		return false;

	if (pOutScalar)
	{
		float volumeScalar = 1.0f;

		if (m_Config.enableSoftwareEndpointVolmeControl)
			volumeScalar *= m_SoftwareEndpointVolumeAmplitude.load(std::memory_order_relaxed);

		if (m_Config.enableSoftwareMasterVolumeControl)
			volumeScalar *= m_SoftwareMasterVolumeScalar.load(std::memory_order_relaxed);

		*pOutScalar = volumeScalar;
	}

	return true;
}



RSAsioEndpoint::RSAsioEndpoint(RSAsioDevice& asioDevice, EDataFlow dataFlow)
	: m_AsioDevice(asioDevice)
	, m_DataFlow(dataFlow)
{
	m_AsioDevice.AddRef();
}

RSAsioEndpoint::~RSAsioEndpoint()
{
	m_AsioDevice.Release();
}

HRESULT RSAsioEndpoint::QueryInterface(REFIID iid,void** out)
{
    if (iid==__uuidof(IMMEndpoint)) return ComBaseUnknown<IMMEndpoint>::QueryInterface(iid,out);
    return m_AsioDevice.QueryInterface(iid,out);
}

HRESULT RSAsioEndpoint::GetDataFlow(EDataFlow *pDataFlow)
{
	if (!pDataFlow)
		return E_POINTER;

	*pDataFlow = m_DataFlow;

	return S_OK;
}
