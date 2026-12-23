#pragma once
#include "AudioStrings.h"
#include "ScopedInterface.h"
namespace
{
	// The callback owns only its wake event. All device work stays on the worker.
	class DefaultWatcher final : public ComBaseUnknown<IMMNotificationClient>
	{
	public:
		HANDLE changed = CreateEvent(nullptr, FALSE, FALSE, nullptr);
		~DefaultWatcher() { if (changed) CloseHandle(changed); }
		HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override
		{
			if (flow == eRender && role == eConsole) SetEvent(changed);
			return S_OK;
		}
		HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
		HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
		HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
		HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }
	};

	static std::wstring ToWide(const std::string& value)
	{
		if (value.empty())
			return std::wstring();

		return AudioWide(value);
	}

	static std::wstring ToLower(const std::wstring& value)
	{
		std::wstring result = value;
		CharLowerBuffW(result.data(), DWORD(result.size()));
		return result;
	}

	static bool GetFriendlyName(IMMDevice* device, std::wstring& name)
	{
		IPropertyStore* store = nullptr;
		HRESULT hr = device->OpenPropertyStore(STGM_READ, &store);
		if (FAILED(hr) || !store)
			return false;

		ScopedInterface<IPropertyStore> owner(store);
        PROPVARIANT value;
        struct Clear { PROPVARIANT* p; ~Clear(){ PropVariantClear(p); } } clear{&value};
		PropVariantInit(&value);
		hr = store->GetValue(PKEY_Device_FriendlyName, &value);
		if (SUCCEEDED(hr) && value.vt == VT_LPWSTR && value.pwszVal)
			name = value.pwszVal;


		return SUCCEEDED(hr) && !name.empty();
	}

	static IMMDevice* FindRenderDevice(IMMDeviceEnumerator* enumerator, const std::string& configuredName, const std::string& logLabel)
	{
		const std::wstring wanted = ToLower(ToWide(configuredName));
		if (wanted.empty() || wanted == L"default")
		{
			IMMDevice* device = nullptr;
			const HRESULT hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
			if (FAILED(hr))
				RS_ERROR << logLabel << ": could not get the default Windows render endpoint (0x" << std::hex << hr << ")" << std::endl;
			return device;
		}

		if (wanted.front() == L'{')
		{
			IMMDevice* exact = nullptr;
			if (SUCCEEDED(enumerator->GetDevice(ToWide(configuredName).c_str(), &exact))) return exact;
		}
		IMMDeviceCollection* collection = nullptr;
		HRESULT hr = enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &collection);
		if (FAILED(hr) || !collection)
		{
			RS_ERROR << logLabel << ": could not enumerate Windows render endpoints (0x" << std::hex << hr << ")" << std::endl;
			return nullptr;
		}

        ScopedInterface<IMMDeviceCollection> devices(collection);
        ScopedInterface<IMMDevice> result;
        UINT count=0;
        devices->GetCount(&count);
        unsigned matches=0;
        bool exact=false;
        std::wstring selected;
        for (UINT i=0;i<count;++i) {
            IMMDevice* item=nullptr;
            if (FAILED(devices->Item(i,&item)) || !item) continue;
            ScopedInterface<IMMDevice> candidate(item);
            std::wstring name;
            if (!GetFriendlyName(item,name)) continue;
            const auto lower=ToLower(name);
            if (lower==wanted) {
                if (!exact) { exact=true; matches=0; }
            } else if (exact || lower.find(wanted)==std::wstring::npos) continue;
            ++matches;
            result=std::move(candidate);
            selected=std::move(name);
        }
        if (matches>1) {
            RS_ERROR << logLabel << ": ambiguous device, use an exact name or endpoint ID" << std::endl;
            return nullptr;
        }
        if (result) {
            RS_INFO << logLabel << ": selected Windows endpoint: " << AudioUtf8(selected) << std::endl;
        } else {
            RS_ERROR << logLabel << ": no active render endpoint matched Device=" << configuredName << std::endl;
        }
        return result.release();
	}

	static bool GetFormatProperties(const WAVEFORMATEX* format, bool& isFloat,
		WORD& containerBitsPerSample, WORD& validBitsPerSample)
	{
		if (!format || format->nChannels == 0 || format->nBlockAlign == 0 || format->nSamplesPerSec == 0)
			return false;

		isFloat = false;
		containerBitsPerSample = format->wBitsPerSample;
		validBitsPerSample = containerBitsPerSample;
		if (format->wFormatTag == WAVE_FORMAT_EXTENSIBLE)
		{
			if (format->cbSize < sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX))
				return false;
			const WAVEFORMATEXTENSIBLE* extensible = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(format);
			if (extensible->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT)
				isFloat = true;
			else if (extensible->SubFormat == KSDATAFORMAT_SUBTYPE_PCM)
			{
				validBitsPerSample = extensible->Samples.wValidBitsPerSample;
				if (validBitsPerSample == 0)
					validBitsPerSample = containerBitsPerSample;
			}
			else
				return false;
		}
		else if (format->wFormatTag == WAVE_FORMAT_IEEE_FLOAT)
		{
			isFloat = true;
		}
		else if (format->wFormatTag != WAVE_FORMAT_PCM)
		{
			return false;
		}

		if (isFloat)
			return (containerBitsPerSample == 32 || containerBitsPerSample == 64) &&
				validBitsPerSample == containerBitsPerSample;
		return (containerBitsPerSample == 8 || containerBitsPerSample == 16 ||
			containerBitsPerSample == 24 || containerBitsPerSample == 32) &&
			validBitsPerSample > 0 && validBitsPerSample <= containerBitsPerSample;
	}

	static bool EnableRawAudioMode(IAudioClient* audioClient, const std::string& logLabel)
	{
		IAudioClient2* audioClient2 = nullptr;
		HRESULT hr = audioClient->QueryInterface(__uuidof(IAudioClient2), (void**)&audioClient2);
		if (FAILED(hr) || !audioClient2)
		{
			RS_INFO << logLabel << ": RAW audio mode is unavailable; using normal Windows audio processing" << std::endl;
			return false;
		}

		AudioClientProperties properties{};
		properties.cbSize = sizeof(properties);
		properties.bIsOffload = FALSE;
		properties.eCategory = AudioCategory_GameMedia;
		properties.Options = AUDCLNT_STREAMOPTIONS_RAW;
		hr = audioClient2->SetClientProperties(&properties);
		audioClient2->Release();
		if (FAILED(hr))
		{
			RS_INFO << logLabel << ": endpoint rejected RAW audio mode (0x" << std::hex << hr
				<< "); using normal Windows audio processing" << std::endl;
			return false;
		}

		RS_INFO << logLabel << ": RAW audio mode enabled; Windows audio effects may be bypassed" << std::endl;
		return true;
	}


    // A failed Initialize can leave the client unusable. Reapply RAW and
    // renegotiate the format and period on every fresh client.
    static HRESULT OpenShared(IMMDevice* device, bool raw, unsigned milliseconds,
        const std::string& label, IAudioClient*& client, WAVEFORMATEX*& format,
        UINT32& period, bool& floating, WORD& bits, WORD& valid)
    {
        UINT32 prior = 0;
        for (unsigned attempt=0; attempt<=3; ++attempt) {
            if (client) { client->Release(); client=nullptr; }
            CoTaskMemFree(format); format=nullptr;
            HRESULT hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&client);
            if (FAILED(hr) || !client) return FAILED(hr) ? hr : E_FAIL;
            if (raw) raw = EnableRawAudioMode(client,label);
            hr = client->GetMixFormat(&format);
            if (FAILED(hr)) return hr;
            if (!GetFormatProperties(format,floating,bits,valid) ||
                format->nBlockAlign < format->nChannels*(bits/8) ||
                format->nSamplesPerSec < 8000 || format->nSamplesPerSec > 384000)
                return AUDCLNT_E_UNSUPPORTED_FORMAT;
            IAudioClient3* v3=nullptr;
            if (attempt < 2 && SUCCEEDED(client->QueryInterface(IID_PPV_ARGS(&v3)))) {
                UINT32 def=0, step=0, lo=0, hi=0;
                hr=v3->GetSharedModeEnginePeriod(format,&def,&step,&lo,&hi);
                if (SUCCEEDED(hr) && step && lo && hi>=lo && hi<=format->nSamplesPerSec) {
                    const UINT32 requested=(milliseconds*format->nSamplesPerSec+999)/1000;
                    period=(std::min)(hi/step, ((std::max)(lo,requested)+step-1)/step)*step;
                    if (attempt) {
                        UINT32 running=0;
                        WAVEFORMATEX* active=nullptr;
                        if (SUCCEEDED(v3->GetCurrentSharedModeEnginePeriod(&active,&running)) && active &&
                            active->nSamplesPerSec==format->nSamplesPerSec && running>=lo &&
                            running<=hi && running%step==0 && running!=prior)
                            period=running;
                        else period=prior+step;
                        CoTaskMemFree(active);
                    }
                    if (period>=lo && period<=hi) {
                        prior=period;
                        hr=v3->InitializeSharedAudioStream(AUDCLNT_STREAMFLAGS_EVENTCALLBACK,period,format,nullptr);
                        v3->Release();
                        if (SUCCEEDED(hr)) {
                            RS_INFO << label << ": IAudioClient3 period " << period << " frames ("
                                << 1000.*period/format->nSamplesPerSec << " ms), min " << lo
                                << " frames, default " << def << " frames" << std::endl;
                            return hr;
                        }
                        continue;
                    }
                }
                v3->Release();
            }
            REFERENCE_TIME duration=0;
            period=SUCCEEDED(client->GetDevicePeriod(&duration,nullptr)) && duration>0 && duration<10000000 ?
                UINT32((duration*format->nSamplesPerSec+5000000)/10000000) : 0;
            hr=client->Initialize(AUDCLNT_SHAREMODE_SHARED,AUDCLNT_STREAMFLAGS_EVENTCALLBACK,0,0,format,nullptr);
            if (SUCCEEDED(hr) || !raw) return hr;
            raw=false;
            attempt=2;
        }
        return E_FAIL;
    }
}
