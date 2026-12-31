#include "stdafx.h"
#include "AudioStrings.h"
#include "AsioHelpers.h"
#include "AsioSharedHost.h"

static bool RegistryText(std::wstring& out, HKEY key, const wchar_t* subkey, const wchar_t* name)
{
	DWORD bytes = 0;
	const DWORD flags = RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ;
	if (RegGetValueW(key, subkey, name, flags, nullptr, nullptr, &bytes) != ERROR_SUCCESS ||
		!bytes || bytes > 65536) return false;
	out.resize(bytes / sizeof(wchar_t) + 1);
	if (RegGetValueW(key, subkey, name, flags, nullptr, out.data(), &bytes) != ERROR_SUCCESS) return false;
	out.resize(wcslen(out.c_str()));
	return !out.empty();
}

static bool GetRegistryDriverInfo(AsioHelpers::DriverInfo& info, HKEY root, const wchar_t* keyName)
{
	std::wstring value;
	if (!RegistryText(value, root, keyName, L"clsid") ||
		FAILED(CLSIDFromString(value.data(), &info.Clsid))) return false;

	wchar_t guid[39]{};
	if (!StringFromGUID2(info.Clsid, guid, _countof(guid))) return false;
	const std::wstring server = std::wstring(L"CLSID\\") + guid + L"\\InprocServer32";
	if (!RegistryText(value, HKEY_CLASSES_ROOT, server.c_str(), nullptr)) return false;
	info.Name = AudioUtf8(keyName);
	info.DllPath = AudioUtf8(value);
	return !info.DllPath.empty();
}

static std::optional<AsioHelpers::DriverInfo> GetWineAsioInfo()
{
	for (const char* name : { "wineasio32.dll", "wineasio.dll" })
	{
		RS_INFO << __FUNCTION__ << " - Looking for \"" << name << "\"..." << std::endl;
		HMODULE module = LoadLibraryExA(name, nullptr, DONT_RESOLVE_DLL_REFERENCES);
		if (!module) continue;
		wchar_t path[32768];
		const DWORD length = GetModuleFileNameW(module, path, _countof(path));
		FreeLibrary(module);
		if (!length || length >= _countof(path)) continue;
		RS_INFO << "  Found at \"" << path << "\"." << std::endl;
		AsioHelpers::DriverInfo info;
		info.Clsid = { 0x48d0c522, 0xbfcc, 0x45cc, { 0x8b, 0x84, 0x17, 0xf2, 0x5f, 0x33, 0xe6, 0xe8 } };
		info.DllPath = AudioUtf8(path);
		info.Name = "wineasio-rsasio";
		return info;
	}
	return std::nullopt;
}

std::vector<AsioHelpers::DriverInfo> AsioHelpers::FindDrivers()
{
	static const auto wineAsioInfo = GetWineAsioInfo();
	RS_INFO << __FUNCTION__ << std::endl;
	std::vector<DriverInfo> result;
	HKEY key = nullptr;
	if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"software\\asio", 0, KEY_READ, &key) == ERROR_SUCCESS)
	{
		std::unique_ptr<std::remove_pointer_t<HKEY>, decltype(&RegCloseKey)> owner(key, &RegCloseKey);
		wchar_t name[MAX_PATH];
		for (DWORD i = 0; RegEnumKeyW(key, i, name, _countof(name)) == ERROR_SUCCESS; ++i)
		{
			DriverInfo info;
			if (!GetRegistryDriverInfo(info, key, name)) continue;
			RS_INFO << "  " << info.Name << std::endl;
			result.push_back(std::move(info));
		}
	}

	if (wineAsioInfo)
	{
		RS_INFO << "  " << wineAsioInfo->Name << std::endl;
		result.push_back(*wineAsioInfo);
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
