#pragma once
#include <string>
#include <windows.h>

// INI and logs use UTF-8. Accept legacy single-byte configurations too.
inline std::wstring AudioWide(const std::string& s)
{
    if (s.empty()) return {};
    UINT page=CP_UTF8;
    int n=MultiByteToWideChar(page,MB_ERR_INVALID_CHARS,s.data(),int(s.size()),nullptr,0);
    if (!n) {
        page=CP_ACP;
        n=MultiByteToWideChar(page,0,s.data(),int(s.size()),nullptr,0);
    }
    std::wstring result(n,0);
    if (n) MultiByteToWideChar(page,0,s.data(),int(s.size()),result.data(),n);
    return result;
}
inline std::string AudioUtf8(const std::wstring& s)
{
    if (s.empty()) return {};
    const int n=WideCharToMultiByte(CP_UTF8,0,s.data(),int(s.size()),nullptr,0,nullptr,nullptr);
    std::string result(n,0);
    if (n) WideCharToMultiByte(CP_UTF8,0,s.data(),int(s.size()),result.data(),n,nullptr,nullptr);
    return result;
}
