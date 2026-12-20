// dllmain.cpp : Defines the entry point for the DLL application.
#include "stdafx.h"

typedef int(*BLINDWRAPPER)(void);

struct REAL_FUNCTIONS
{
	BLINDWRAPPER AvCreateTaskIndex;
	BLINDWRAPPER AvQuerySystemResponsiveness;
	BLINDWRAPPER AvQueryTaskIndexValue;
	BLINDWRAPPER AvRevertMmThreadCharacteristics;
	BLINDWRAPPER AvRtCreateThreadOrderingGroup;
	BLINDWRAPPER AvRtCreateThreadOrderingGroupExA;
	BLINDWRAPPER AvRtCreateThreadOrderingGroupExW;
	BLINDWRAPPER AvRtDeleteThreadOrderingGroup;
	BLINDWRAPPER AvRtJoinThreadOrderingGroup;
	BLINDWRAPPER AvRtLeaveThreadOrderingGroup;
	BLINDWRAPPER AvRtWaitOnThreadOrderingGroup;
	BLINDWRAPPER AvSetMmMaxThreadCharacteristicsA;
	BLINDWRAPPER AvSetMmMaxThreadCharacteristicsW;
	BLINDWRAPPER AvSetMmThreadCharacteristicsA;
	BLINDWRAPPER AvSetMmThreadCharacteristicsW;
	BLINDWRAPPER AvSetMmThreadPriority;
	BLINDWRAPPER AvSetMultimediaMode;
	BLINDWRAPPER AvTaskIndexYield;
	BLINDWRAPPER AvTaskIndexYieldCancel;
	BLINDWRAPPER AvThreadOpenTaskIndex;
};

static HMODULE hModuleReal = NULL;
static REAL_FUNCTIONS RealFunctions = {};

#define IMPLEMENT_FORWARDER(x) void __declspec(naked) Wrapped_##x(){ _asm { jmp RealFunctions.##x }; }
#define FILLREALPROCADDRESS(x) RealFunctions.##x = (decltype(RealFunctions.##x))GetProcAddress(hModuleReal, #x);

IMPLEMENT_FORWARDER(AvCreateTaskIndex);
IMPLEMENT_FORWARDER(AvQuerySystemResponsiveness);
IMPLEMENT_FORWARDER(AvQueryTaskIndexValue);
IMPLEMENT_FORWARDER(AvRevertMmThreadCharacteristics);
IMPLEMENT_FORWARDER(AvRtCreateThreadOrderingGroup);
IMPLEMENT_FORWARDER(AvRtCreateThreadOrderingGroupExA);
IMPLEMENT_FORWARDER(AvRtCreateThreadOrderingGroupExW);
IMPLEMENT_FORWARDER(AvRtDeleteThreadOrderingGroup);
IMPLEMENT_FORWARDER(AvRtJoinThreadOrderingGroup);
IMPLEMENT_FORWARDER(AvRtLeaveThreadOrderingGroup);
IMPLEMENT_FORWARDER(AvRtWaitOnThreadOrderingGroup);
IMPLEMENT_FORWARDER(AvSetMmMaxThreadCharacteristicsA);
IMPLEMENT_FORWARDER(AvSetMmMaxThreadCharacteristicsW);
IMPLEMENT_FORWARDER(AvSetMmThreadCharacteristicsA);
IMPLEMENT_FORWARDER(AvSetMmThreadCharacteristicsW);
IMPLEMENT_FORWARDER(AvSetMmThreadPriority);
IMPLEMENT_FORWARDER(AvSetMultimediaMode);
IMPLEMENT_FORWARDER(AvTaskIndexYield);
IMPLEMENT_FORWARDER(AvTaskIndexYieldCancel);
IMPLEMENT_FORWARDER(AvThreadOpenTaskIndex);

static bool LoadOriginalDll()
{
	wchar_t sysDir[MAX_PATH]{};
	const UINT size = GetSystemDirectoryW(sysDir, MAX_PATH);
	if (!size || size + 10 > MAX_PATH) return false;
	wcscat_s(sysDir, L"\\avrt.dll");
	hModuleReal = LoadLibraryW(sysDir);
	if (!hModuleReal) return false;
	FILLREALPROCADDRESS(AvCreateTaskIndex);
	FILLREALPROCADDRESS(AvQuerySystemResponsiveness);
	FILLREALPROCADDRESS(AvQueryTaskIndexValue);
	FILLREALPROCADDRESS(AvRevertMmThreadCharacteristics);
	FILLREALPROCADDRESS(AvRtCreateThreadOrderingGroup);
	FILLREALPROCADDRESS(AvRtCreateThreadOrderingGroupExA);
	FILLREALPROCADDRESS(AvRtCreateThreadOrderingGroupExW);
	FILLREALPROCADDRESS(AvRtDeleteThreadOrderingGroup);
	FILLREALPROCADDRESS(AvRtJoinThreadOrderingGroup);
	FILLREALPROCADDRESS(AvRtLeaveThreadOrderingGroup);
	FILLREALPROCADDRESS(AvRtWaitOnThreadOrderingGroup);
	FILLREALPROCADDRESS(AvSetMmMaxThreadCharacteristicsA);
	FILLREALPROCADDRESS(AvSetMmMaxThreadCharacteristicsW);
	FILLREALPROCADDRESS(AvSetMmThreadCharacteristicsA);
	FILLREALPROCADDRESS(AvSetMmThreadCharacteristicsW);
	FILLREALPROCADDRESS(AvSetMmThreadPriority);
	FILLREALPROCADDRESS(AvSetMultimediaMode);
	FILLREALPROCADDRESS(AvTaskIndexYield);
	FILLREALPROCADDRESS(AvTaskIndexYieldCancel);
	FILLREALPROCADDRESS(AvThreadOpenTaskIndex);
	return RealFunctions.AvSetMmThreadCharacteristicsW && RealFunctions.AvSetMmThreadPriority &&
		RealFunctions.AvRevertMmThreadCharacteristics;
}

static void UnloadOriginalDll()
{
	if (hModuleReal)
	{
		FreeLibrary(hModuleReal);
		hModuleReal = NULL;
	}
}

static HWND GetGameWindow()
{
	return FindWindowA("Rocksmith 2014", "Rocksmith 2014");
}

BOOL APIENTRY DllMain( HMODULE hModule,
                       DWORD  ul_reason_for_call,
                       LPVOID lpReserved
                     )
{
    switch (ul_reason_for_call)
    {
    case DLL_PROCESS_ATTACH:
		if (!LoadOriginalDll()) { UnloadOriginalDll(); return FALSE; }
		if (!LoadLibrary(TEXT("RS_ASIO.dll")))
		{
			MessageBox(GetGameWindow(), TEXT("Failed to load RS_ASIO.dll"), TEXT("Error"), MB_OK | MB_ICONERROR);
			UnloadOriginalDll();
			return FALSE;
		}
		
		break;
	case DLL_PROCESS_DETACH:
		UnloadOriginalDll();
		break;

    case DLL_THREAD_ATTACH:
    case DLL_THREAD_DETACH:
		break;
    }
    return TRUE;
}

