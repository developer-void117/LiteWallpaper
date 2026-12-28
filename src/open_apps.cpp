#include "open_apps.h"

#include <dwmapi.h>

#include <algorithm>
#include <type_traits>

#include "util.h"

namespace {

std::wstring PathOf(HWND window) {
    DWORD id = 0;
    GetWindowThreadProcessId(window, &id);
    const UniqueHandle process(id ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id) : nullptr);
    wchar_t path[1024];
    DWORD length = ARRAYSIZE(path);
    return process && QueryFullProcessImageNameW(process.get(), 0, path, &length) ? std::wstring(path, length)
                                                                                 : std::wstring{};
}

// A window someone would see as part of an app, rather than a helper or an overlay.
bool IsAppWindow(HWND window) {
    if (!IsWindowVisible(window) || (GetWindowLongPtrW(window, GWL_EXSTYLE) & (WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT))) {
        return false;
    }
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return false;
    RECT r{};
    return GetWindowRect(window, &r) && !IsRectEmpty(&r);
}

// The description stored in the exe, such as "Google Chrome".
std::wstring Description(const std::wstring& path) {
    DWORD unused = 0;
    const DWORD bytes = GetFileVersionInfoSizeW(path.c_str(), &unused);
    std::vector<BYTE> data(bytes);
    struct Language {
        WORD language, codePage;
    }* languages = nullptr;
    UINT length = 0;
    if (!bytes || !GetFileVersionInfoW(path.c_str(), 0, bytes, data.data()) ||
        !VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&languages), &length) ||
        length < sizeof(Language)) {
        return {};
    }
    wchar_t key[64];
    swprintf_s(key, L"\\StringFileInfo\\%04x%04x\\FileDescription", languages->language, languages->codePage);
    wchar_t* text = nullptr;
    if (!VerQueryValueW(data.data(), key, reinterpret_cast<void**>(&text), &length) || !length) return {};
    std::wstring name(text, wcsnlen(text, length));
    while (!name.empty() && name.back() == L' ') name.pop_back();
    return name;
}

template <typename F>
void ForEachWindow(F&& visit) {
    EnumWindows(
        [](HWND window, LPARAM param) -> BOOL {
            (*reinterpret_cast<std::remove_reference_t<F>*>(param))(window);
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&visit));
}

}  // namespace

std::wstring AppOf(HWND window) { return FileName(PathOf(window)); }

std::wstring AppTitle(const std::wstring& exe) {
    const size_t dot = exe.find_last_of(L'.');
    return dot && dot != std::wstring::npos ? exe.substr(0, dot) : exe;
}

bool CanPauseFor(const std::wstring& exe) {
    // The frame host owns the windows of every Store app, so it cannot stand for one of them.
    for (const wchar_t* shell : {L"explorer.exe", L"ApplicationFrameHost.exe"}) {
        if (SamePath(exe, shell)) return false;
    }
    return !exe.empty() && !SamePath(exe, FileName(ExePath()));
}

std::vector<OpenApp> ListOpenApps() {
    std::vector<OpenApp> apps;
    ForEachWindow([&](HWND window) {
        if (!IsAppWindow(window) || !GetWindowTextLengthW(window)) return;
        const std::wstring path = PathOf(window), exe = FileName(path);
        if (!CanPauseFor(exe) ||
            std::any_of(apps.begin(), apps.end(), [&](const OpenApp& a) { return SamePath(a.exe, exe); })) {
            return;
        }
        std::wstring name = Description(path);
        apps.push_back({exe, name.empty() ? exe : std::move(name)});
    });
    std::sort(apps.begin(), apps.end(), [](const OpenApp& a, const OpenApp& b) {
        return CompareStringOrdinal(a.name.c_str(), -1, b.name.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    });
    return apps;
}

std::vector<HWND> FindAppWindows(const std::vector<std::wstring>& exes) {
    std::vector<HWND> found;
    if (exes.empty()) return found;
    ForEachWindow([&](HWND window) {
        if (!IsAppWindow(window) || IsIconic(window)) return;
        const std::wstring exe = AppOf(window);
        if (std::any_of(exes.begin(), exes.end(), [&](const std::wstring& e) { return SamePath(e, exe); })) {
            found.push_back(window);
        }
    });
    return found;
}
