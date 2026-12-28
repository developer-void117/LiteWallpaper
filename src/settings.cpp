#include "settings.h"

#include <shlobj.h>

#include <fstream>
#include <iterator>

#include "json.h"
#include "log.h"
#include "util.h"

namespace {
constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kApprovedKey[] =  // Where Task Manager keeps what was switched off.
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
constexpr wchar_t kRunValue[] = APP_ID;
constexpr const wchar_t* kFitNames[] = {L"fill", L"fit", L"stretch"};
constexpr const wchar_t* kPowerNames[] = {L"original", L"balanced", L"lowest"};

std::filesystem::path SettingsPath() { return DataDir() / L"settings.json"; }

std::wstring RunCommand(const std::wstring& exe) { return L"\"" + exe + L"\" --background"; }

bool HasStartEntry() {
    return RegGetValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, RRF_RT_REG_SZ, nullptr, nullptr, nullptr) ==
           ERROR_SUCCESS;
}

LSTATUS WriteStartEntry(const std::wstring& exe) {
    const std::wstring command = RunCommand(exe);
    return RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, REG_SZ, command.c_str(),
                           static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
}

bool IsUnusedOldDefault(const std::wstring& folder) {
    PWSTR videos = nullptr;
    std::wstring old;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Videos, 0, nullptr, &videos))) {
        old = std::wstring(videos) + L"\\LiteWallpaper";
    }
    CoTaskMemFree(videos);
    std::error_code ec;
    return SamePath(folder, old) && (!std::filesystem::exists(folder, ec) || std::filesystem::is_empty(folder, ec));
}
}  // namespace

Settings Settings::Load() {
    Settings s;
    const std::wstring path = SettingsPath().wstring();
    if (!FileExists(path)) return s;
    std::ifstream file(SettingsPath(), std::ios::binary);
    for (int i = 0; !file && i < 5; ++i) {  // A backup or virus scan can hold it for a moment.
        Sleep(100);
        file.clear();
        file.open(SettingsPath(), std::ios::binary);
    }
    const std::string text{std::istreambuf_iterator<char>(file), {}};
    file.close();
    const auto json = Json::Parse(text);
    if (!json || json->type != Json::Type::Object) {
        // Kept, because the next change writes a new file.
        const bool kept = CopyFileW(path.c_str(), (DataDir() / L"settings.damaged.json").c_str(), FALSE);
        Log(L"settings.json could not be read; using defaults (%s)", kept ? L"kept a copy" : L"no copy");
        s.damaged = true;
        return s;
    }
    s.video = json->Text(L"video");
    if (const Json* monitors = json->Find(L"monitors")) {
        for (const auto& [id, value] : monitors->members) {
            if (value.type == Json::Type::String) s.perMonitor[id] = value.string;
        }
    }
    const std::wstring fit = json->Text(L"fit");
    for (int i = 0; i < 3; ++i) {
        if (fit == kFitNames[i]) s.fit = static_cast<Fit>(i);
    }
    const std::wstring power = json->Text(L"power");
    for (int i = 0; i < 3; ++i) {
        if (power == kPowerNames[i]) s.power = static_cast<Power>(i);
    }
    s.pauseOnBattery = json->Flag(L"pauseOnBattery", true);
    s.pauseWhenCovered = json->Flag(L"pauseWhenCovered", true);
    s.shortcut = json->Flag(L"shortcut", true);
    const auto list = [&](const wchar_t* name, std::vector<std::wstring>& out) {
        const Json* values = json->Find(name);
        if (!values) return;
        for (const Json& value : values->items) {
            if (value.type == Json::Type::String && !value.string.empty()) out.push_back(value.string);
        }
    };
    list(L"pauseApps", s.pauseApps);
    list(L"hidden", s.hidden);
    s.trayHintShown = json->Flag(L"trayHintShown", false);
    s.folder = json->Text(L"folder");
    // Versions before 0.2.2 picked a folder by themselves. Forget it if it was never used.
    if (!json->Find(L"version") && IsUnusedOldDefault(s.folder)) s.folder.clear();
    return s;
}

bool Settings::Save() const {
    if (DataDir().empty()) return false;
    const auto flag = [](bool b) { return b ? L"true" : L"false"; };
    std::wstring out = L"{\n  \"version\": 2,\n  \"video\": " + JsonQuote(video) + L",\n  \"monitors\": {";
    const wchar_t* separator = L"\n";
    for (const auto& [id, path] : perMonitor) {
        out += separator + (L"    " + JsonQuote(id)) + L": " + JsonQuote(path);
        separator = L",\n";
    }
    out += perMonitor.empty() ? L"}" : L"\n  }";
    out += std::wstring(L",\n  \"fit\": ") + JsonQuote(kFitNames[static_cast<int>(fit)]);
    out += std::wstring(L",\n  \"power\": ") + JsonQuote(kPowerNames[static_cast<int>(power)]);
    out += std::wstring(L",\n  \"pauseOnBattery\": ") + flag(pauseOnBattery);
    out += std::wstring(L",\n  \"pauseWhenCovered\": ") + flag(pauseWhenCovered);
    out += std::wstring(L",\n  \"shortcut\": ") + flag(shortcut);
    const auto list = [&](const wchar_t* name, const std::vector<std::wstring>& values) {
        out += std::wstring(L",\n  \"") + name + L"\": [";
        for (size_t i = 0; i < values.size(); ++i) out += (i ? L", " : L"") + JsonQuote(values[i]);
        out += L"]";
    };
    list(L"pauseApps", pauseApps);
    list(L"hidden", hidden);
    out += std::wstring(L",\n  \"trayHintShown\": ") + flag(trayHintShown);
    out += L",\n  \"folder\": " + JsonQuote(folder) + L"\n}\n";

    // Written beside the real file and swapped in, so a crash cannot leave half a file.
    const auto temp = DataDir() / L"settings.json.tmp";
    {
        const UniqueHandle file(CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                            FILE_ATTRIBUTE_NORMAL, nullptr));
        const std::string utf8 = Narrow(out);
        DWORD written = 0;
        // Flushed, so a power cut after the swap cannot leave an empty file either.
        if (file.get() == INVALID_HANDLE_VALUE ||
            !WriteFile(file.get(), utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr) ||
            written != utf8.size() || !FlushFileBuffers(file.get())) {
            Log(L"Writing settings failed: %lu", GetLastError());
            return false;
        }
    }
    if (!MoveFileExW(temp.c_str(), SettingsPath().c_str(), MOVEFILE_REPLACE_EXISTING)) {
        Log(L"Replacing settings.json failed: %lu", GetLastError());
        return false;
    }
    return true;
}

std::wstring Settings::VideoFor(const std::wstring& monitorId) const {
    const auto it = perMonitor.find(monitorId);
    return it != perMonitor.end() ? it->second : video;
}

bool StartsWithWindows() {
    if (!HasStartEntry()) return false;
    BYTE state[64]{};
    DWORD size = sizeof(state);
    // An odd first byte means switched off. No value means it was never touched.
    return RegGetValueW(HKEY_CURRENT_USER, kApprovedKey, kRunValue, RRF_RT_REG_BINARY, nullptr, state, &size) !=
               ERROR_SUCCESS || !(state[0] & 1);
}

bool SetStartWithWindows(bool enabled) {
    LSTATUS status;
    if (enabled) {
        status = WriteStartEntry(ExePath());
    } else {
        status = RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunValue);
        if (status == ERROR_FILE_NOT_FOUND) status = ERROR_SUCCESS;
    }
    // Without this, an entry that Task Manager switched off would stay off.
    if (status == ERROR_SUCCESS) RegDeleteKeyValueW(HKEY_CURRENT_USER, kApprovedKey, kRunValue);
    if (status != ERROR_SUCCESS) Log(L"Changing the startup entry failed: %ld", status);
    return status == ERROR_SUCCESS;
}

void PointStartEntryAt(const std::wstring& exe) {
    if (HasStartEntry()) WriteStartEntry(exe);
}

void RefreshStartEntry() {
    wchar_t current[1024];
    DWORD bytes = sizeof(current);
    if (RegGetValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, RRF_RT_REG_SZ, nullptr, current, &bytes) !=
        ERROR_SUCCESS) {
        return;
    }
    // Only if that file is gone: another copy must not take over the installed one's entry.
    const std::wstring command = current;
    const size_t end = command.find(L'"', 1);
    const std::wstring exe = command.starts_with(L'"') && end != std::wstring::npos ? command.substr(1, end - 1) : command;
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) PointStartEntryAt(ExePath());
}
