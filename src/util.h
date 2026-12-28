#pragma once
#include <windows.h>
#include <wrl/client.h>

#include <memory>
#include <string>

using Microsoft::WRL::ComPtr;

struct HandleCloser {
    void operator()(HANDLE h) const {
        if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
};
using UniqueHandle = std::unique_ptr<void, HandleCloser>;

inline bool SamePath(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

inline std::wstring FileName(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

// The form of a path that Windows accepts beyond 260 characters. Shorter paths stay as they are.
inline std::wstring LongPath(const std::wstring& path) {
    if (path.size() < 240 || path.starts_with(L"\\\\?\\")) return path;
    return path.starts_with(L"\\\\") ? L"\\\\?\\UNC\\" + path.substr(2) : L"\\\\?\\" + path;
}

inline bool FileExists(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(LongPath(path).c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

// Whether battery settings make sense on this PC.
inline bool HasBattery() {
    SYSTEM_POWER_STATUS power{};
    // 128: no battery. 255: unknown.
    return GetSystemPowerStatus(&power) && !(power.BatteryFlag & 128);
}

std::wstring Widen(const std::string& utf8);
std::string Narrow(const std::wstring& text);
std::wstring ExePath();

// Messages posted to the hidden controller window.
constexpr UINT WM_APP_PLAYER = WM_APP + 1;       // wParam: player id
constexpr UINT WM_APP_DEVICE_LOST = WM_APP + 2;
constexpr UINT WM_APP_TRAY = WM_APP + 3;
constexpr UINT WM_APP_SHOW = WM_APP + 4;         // A second launch asks for the window.
constexpr UINT WM_APP_UPDATE = WM_APP + 5;       // lParam: UpdateResult*, owned by the receiver
constexpr UINT WM_APP_OPTIMIZED = WM_APP + 6;    // wParam: Optimizer::Result
