#include "stdafx.h"
#include "AudioStrings.h"
#include "AsioHelpers.h"
#include "AsioSharedHost.h"

static const TCHAR* ASIO_PATH = TEXT("software\\asio");
static const TCHAR* ASIO_DESC = TEXT("description");
static const TCHAR* COM_CLSID = TEXT("clsid");
static const TCHAR* INPROC_SERVER = TEXT("InprocServer32");

static bool RegistryText(std::wstring& out,HKEY key,const wchar_t* name)
{
    DWORD bytes=0;
    const DWORD flags=RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ;
    if (RegGetValueW(key,nullptr,name,flags,nullptr,nullptr,&bytes)!=ERROR_SUCCESS ||
        !bytes || bytes>65536) return false;
    out.resize(bytes/sizeof(wchar_t)+1);
    if (RegGetValueW(key,nullptr,name,flags,nullptr,out.data(),&bytes)!=ERROR_SUCCESS) return false;
    out.resize(wcslen(out.c_str()));
    return !out.empty();
}

static bool ReadRegistryClsid(CLSID& id,HKEY key,const wchar_t* name)
{
    std::wstring s;
    return RegistryText(s,key,name) && SUCCEEDED(CLSIDFromString(s.data(),&id));
}

static bool GetRegistryAsioDriverPath(std::string& out, const CLSID& clsid)
{
	LPOLESTR clsidStr = nullptr;
	if (FAILED(StringFromCLSID(clsid, &clsidStr)))
	{
		return false;
	}

	bool result = false;
	HKEY hKeyClsidRoot = nullptr;

	LSTATUS regStatus = RegOpenKey(HKEY_CLASSES_ROOT, COM_CLSID, &hKeyClsidRoot);
	if (regStatus == ERROR_SUCCESS)
	{
		HKEY hKeyClsidFound = nullptr;
		regStatus = RegOpenKeyEx(hKeyClsidRoot, clsidStr, 0, KEY_READ, &hKeyClsidFound);
		if (regStatus == ERROR_SUCCESS)
		{
			HKEY hKeyInprocServer = nullptr;
			regStatus = RegOpenKeyEx(hKeyClsidFound, INPROC_SERVER, 0, KEY_READ, &hKeyInprocServer);
			if (regStatus == ERROR_SUCCESS)
			{
				std::wstring path;
                result=RegistryText(path,hKeyInprocServer,nullptr);
                if (result) out=AudioUtf8(path);
				RegCloseKey(hKeyInprocServer);
			}

			RegCloseKey(hKeyClsidFound);
		}

		RegCloseKey(hKeyClsidRoot);
	}

	CoTaskMemFree(clsidStr);

	return result;
}


static bool GetRegistryDriverInfo(AsioHelpers::DriverInfo& outInfo, HKEY hKey, const TCHAR* keyName)
{
	bool result = false;

	HKEY	hksub;
	LSTATUS regStatus = RegOpenKeyEx(hKey, keyName, 0, KEY_READ, &hksub);
	if (regStatus == ERROR_SUCCESS)
	{
		AsioHelpers::DriverInfo tmpInfo;

		// set name
		tmpInfo.Name = ConvertWStrToStr(keyName);

		// read CLSID
		result = ReadRegistryClsid(tmpInfo.Clsid, hksub, COM_CLSID);
		if (result)
		{
			// read description
			std::wstring description;
            if (RegistryText(description,hksub,ASIO_DESC)) tmpInfo.Description=AudioUtf8(description);

			// figure out DLL path
			result = GetRegistryAsioDriverPath(tmpInfo.DllPath, tmpInfo.Clsid);
		}

		RegCloseKey(hksub);

		if (result)
		{
			outInfo = std::move(tmpInfo);
		}
	}

	return result;
}

static std::optional<AsioHelpers::DriverInfo> GetWineAsioInfo()
{
	static std::optional<AsioHelpers::DriverInfo> result;

	static bool isFirstCall = true;
	if (isFirstCall)
	{
		isFirstCall = false;

		std::array possibleDllNames = {
			"wineasio32.dll",
			"wineasio.dll"
		};

		bool keepLooking = true;

		for (const char* dllToFind : possibleDllNames)
		{
			if (!keepLooking)
			{
				break;
			}

			RS_INFO << __FUNCTION__ << " - Looking for \"" << dllToFind << "\"...";

			HMODULE hWineAsio = LoadLibraryExA(dllToFind, nullptr, DONT_RESOLVE_DLL_REFERENCES);
			if (hWineAsio)
			{
				wchar_t path[32768] = {};
				if (GetModuleFileNameW(hWineAsio, path, 32767))
				{
					RS_INFO << "  Loaded and found at \"" << path << "\"." << std::endl;

					AsioHelpers::DriverInfo info;
					info.Clsid = { 0x48d0c522, 0xbfcc, 0x45cc, { 0x8b, 0x84, 0x17, 0xf2, 0x5f, 0x33, 0xe6, 0xe8 } };
					info.Description = "Auto-detected wineasio dll";
					info.DllPath = AudioUtf8(path);
					info.Name = "wineasio-rsasio";

					RS_INFO << "  name: " << info.Name.c_str() << std::endl;
					result = info;
					keepLooking = false;
				}
				else
				{
					RS_INFO << "  Loaded but could not get path." << std::endl;
				}
				FreeLibrary(hWineAsio);
			}
			else
			{
				RS_INFO << "  Not found." << std::endl;
			}
		}
	}

	return result;
}

std::vector<AsioHelpers::DriverInfo> AsioHelpers::FindDrivers()
{
	static std::optional<AsioHelpers::DriverInfo> WineAsioInfo = GetWineAsioInfo();

	RS_INFO << __FUNCTION__ << std::endl;

	std::vector<AsioHelpers::DriverInfo> result;

	HKEY hkEnum = 0;
	LSTATUS regStatus = RegOpenKey(HKEY_LOCAL_MACHINE, ASIO_PATH, &hkEnum);
	if (regStatus == ERROR_SUCCESS)
	{
		TCHAR keyName[MAX_PATH];
		DWORD keyIndex = 0;

		while (RegEnumKey(hkEnum, keyIndex++, keyName, MAX_PATH) == ERROR_SUCCESS)
		{
			AsioHelpers::DriverInfo info;
			if (GetRegistryDriverInfo(info, hkEnum, keyName))
			{
				RS_INFO << "  " << info.Name.c_str() << std::endl;
				result.push_back(std::move(info));
			}
		}

		RegCloseKey(hkEnum);
	}

	if (WineAsioInfo.has_value())
	{
		RS_INFO << "  " << (*WineAsioInfo).Name.c_str() << std::endl;
		result.push_back(*WineAsioInfo);
	}

	return result;
}

AsioSharedHost* AsioHelpers::CreateAsioHost(const DriverInfo& driverInfo)
{
	AsioSharedHost* host = new AsioSharedHost(driverInfo.Clsid, driverInfo.DllPath);
	if (!host->IsValid())
	{
		host->Release();
		host = nullptr;
	}

	return host;
}
