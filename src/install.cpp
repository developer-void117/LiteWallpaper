#include "install.h"

#include <shlobj.h>

#include "log.h"
#include "optimizer.h"
#include "settings.h"
#include "util.h"

namespace fs = std::filesystem;

namespace {

constexpr wchar_t kOldUninstallKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\" OLD_APP_ID;
constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kApprovedKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
constexpr wchar_t kUninstallKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\" APP_ID;

fs::path KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR text = nullptr;
    fs::path result;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &text))) result = text;
    CoTaskMemFree(text);
    return result;
}

fs::path InstallDir(const wchar_t* id = APP_ID) {
    const fs::path base = KnownFolder(FOLDERID_LocalAppData);
    return base.empty() ? fs::path{} : base / L"Programs" / id;
}

fs::path InstalledExe() { return InstallDir() / APP_ID L".exe"; }
fs::path OldExe() { return InstallDir(OLD_APP_ID) / OLD_APP_ID L".exe"; }

fs::path ShortcutIn(REFKNOWNFOLDERID id, const wchar_t* name = APP_ID) {
    const fs::path folder = KnownFolder(id);
    return folder.empty() ? fs::path{} : folder / (std::wstring(name) + L".lnk");
}

bool CreateShortcut(const fs::path& link, const fs::path& target) {
    ComPtr<IShellLinkW> shell;
    ComPtr<IPersistFile> file;
    return !link.empty() &&
           Ok(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&shell)), L"ShellLink") &&
           Ok(shell->SetPath(target.c_str()), L"SetPath") &&
           Ok(shell->SetWorkingDirectory(target.parent_path().c_str()), L"SetWorkingDirectory") &&
           Ok(shell->SetDescription(L"Live wallpaper"), L"SetDescription") && Ok(shell.As(&file), L"IPersistFile") &&
           Ok(file->Save(link.c_str(), TRUE), L"Saving the shortcut");
}

void SetValue(const wchar_t* name, const std::wstring& text) {
    RegSetKeyValueW(HKEY_CURRENT_USER, kUninstallKey, name, REG_SZ, text.c_str(),
                    static_cast<DWORD>((text.size() + 1) * sizeof(wchar_t)));
}

bool Launch(const std::wstring& exe, std::wstring command, DWORD flags) {
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, flags, nullptr, nullptr, &si, &pi)) {
        Log(L"Starting %s failed: %lu", exe.c_str(), GetLastError());
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

}  // namespace

bool RunningInstalledCopy() { return SamePath(ExePath(), InstalledExe().wstring()); }

bool Install(std::wstring& error) {
    const fs::path target = InstalledExe();
    std::error_code ec;
    fs::create_directories(target.parent_path(), ec);
    if (!CopyFileW(ExePath().c_str(), target.c_str(), FALSE)) {
        Log(L"Installing failed: %lu", GetLastError());
        error = L"The app could not be copied to " + target.parent_path().wstring() + L".";
        return false;
    }
    // The user already agreed to run this file; do not ask again for the copy.
    DeleteFileW((target.wstring() + L":Zone.Identifier").c_str());

    // It may have been turned on in a copy that ran without installing.
    PointStartEntryAt(target.wstring());

    CreateShortcut(ShortcutIn(FOLDERID_Programs), target);
    if (!CreateShortcut(ShortcutIn(FOLDERID_Desktop), target)) {
        error = L"The app was installed, but the Desktop shortcut could not be created. Open it from the Start menu.";
    }

    SetValue(L"DisplayName", APP_ID);
    SetValue(L"DisplayIcon", target.wstring());
    SetValue(L"Publisher", L"developer-void117");
    SetValue(L"InstallLocation", target.parent_path().wstring());
    SetValue(L"UninstallString", L"\"" + target.wstring() + L"\" --uninstall");
    const DWORD one = 1;
    RegSetKeyValueW(HKEY_CURRENT_USER, kUninstallKey, L"NoModify", REG_DWORD, &one, sizeof(one));
    RegSetKeyValueW(HKEY_CURRENT_USER, kUninstallKey, L"NoRepair", REG_DWORD, &one, sizeof(one));
    Log(L"Installed to %s", target.c_str());
    return true;
}

bool OldInstallExists() {
    std::error_code ec;
    return fs::exists(OldExe(), ec);
}

bool RunningOldInstall() { return SamePath(ExePath(), OldExe().wstring()); }

bool ReplaceOldInstall(std::wstring& error) {
    std::error_code ec;
    const fs::path base = KnownFolder(FOLDERID_LocalAppData);
    if (base.empty()) return false;
    const auto exists = [](const wchar_t* key, const wchar_t* value) {
        return RegGetValueW(HKEY_CURRENT_USER, key, value, RRF_RT_ANY, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
    };

    // A renamed shortcut keeps its place on the desktop. Install then points it at the new file.
    const fs::path oldDesktop = ShortcutIn(FOLDERID_Desktop, OLD_APP_ID);
    const bool hadDesktop = fs::exists(oldDesktop, ec);
    if (hadDesktop) MoveFileExW(oldDesktop.c_str(), ShortcutIn(FOLDERID_Desktop).c_str(), MOVEFILE_REPLACE_EXISTING);
    if (!Install(error)) {
        if (hadDesktop) MoveFileExW(ShortcutIn(FOLDERID_Desktop).c_str(), oldDesktop.c_str(), 0);
        return false;
    }
    if (!hadDesktop) fs::remove(ShortcutIn(FOLDERID_Desktop), ec);

    // Settings, pictures and smaller copies. Never over something that is already there.
    const fs::path from = base / OLD_APP_ID, to = DataDir();
    if (!to.empty()) {
        for (const wchar_t* name : {L"settings.json", L"thumbnails", L"optimized"}) {
            if (fs::exists(from / name, ec) && !fs::exists(to / name, ec)) {
                fs::rename(from / name, to / name, ec);
                if (ec) Log(L"Moving %s failed: %d", name, ec.value());
            }
        }
        // Only if the settings made it, so nothing the user chose can be lost.
        if (!fs::exists(from / L"settings.json", ec)) {
            for (const wchar_t* name : {L"settings.json.tmp", L"log.txt", L"log.old.txt"}) fs::remove(from / name, ec);
            fs::remove(from, ec);  // Fails harmlessly if anything else is in it.
        }
    }

    if (exists(kRunKey, OLD_APP_ID)) {
        const std::wstring command = L"\"" + InstalledExe().wstring() + L"\" --background";
        RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, APP_ID, REG_SZ, command.c_str(),
                        static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
        // Whether it was switched off in Task Manager.
        BYTE state[64];
        DWORD size = sizeof(state);
        if (RegGetValueW(HKEY_CURRENT_USER, kApprovedKey, OLD_APP_ID, RRF_RT_REG_BINARY, nullptr, state, &size) ==
            ERROR_SUCCESS) {
            RegSetKeyValueW(HKEY_CURRENT_USER, kApprovedKey, APP_ID, REG_BINARY, state, size);
        }
        RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, OLD_APP_ID);
        RegDeleteKeyValueW(HKEY_CURRENT_USER, kApprovedKey, OLD_APP_ID);
    }
    fs::remove(ShortcutIn(FOLDERID_Programs, OLD_APP_ID), ec);
    RegDeleteTreeW(HKEY_CURRENT_USER, kOldUninstallKey);
    Log(L"Moved over from %s", OLD_APP_ID);
    return true;
}

void CopyOldSettings() {
    const fs::path base = KnownFolder(FOLDERID_LocalAppData);
    if (base.empty() || DataDir().empty()) return;
    std::error_code ec;
    fs::copy_file(base / OLD_APP_ID / L"settings.json", DataDir() / L"settings.json", fs::copy_options::skip_existing, ec);
}

void DeleteOldInstall() {
    // Its entry in Settings > Apps is gone once everything has been moved over.
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kOldUninstallKey, 0, KEY_READ, &key) == ERROR_SUCCESS) {
        RegCloseKey(key);
        return;
    }
    std::error_code ec;
    if (!RunningInstalledCopy() || !fs::exists(InstallDir(OLD_APP_ID), ec)) return;
    // Started from the old copy, so that may be the current folder, which Windows will not remove.
    SetCurrentDirectoryW(InstallDir().c_str());
    for (const wchar_t* end : {L"", L".old", L".new"}) fs::remove(OldExe().wstring() + end, ec);
    fs::remove(InstallDir(OLD_APP_ID), ec);
}

bool StartInstalledCopy(bool background) {
    const std::wstring exe = InstalledExe().wstring();
    return Launch(exe, L"\"" + exe + L"\" --wait-for " + std::to_wstring(GetCurrentProcessId()) +
                           (background ? L" --background" : L""), 0);
}

void Uninstall() {
    SetStartWithWindows(false);
    DeleteFileW(ShortcutIn(FOLDERID_Desktop).c_str());
    DeleteFileW(ShortcutIn(FOLDERID_Programs).c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, kUninstallKey);

    // Only names this app creates, so nothing else can be lost.
    if (const fs::path data = DataDir(); !data.empty()) {
        std::error_code ec;
        fs::remove_all(data / L"thumbnails", ec);
        RemoveOptimized();
        for (const wchar_t* name : {L"settings.json", L"settings.json.tmp", L"settings.damaged.json", L"log.txt",
                                    L"log.old.txt"}) {
            fs::remove(data / name, ec);
        }
        fs::remove(data, ec);
    }

    // A running exe cannot delete itself, so cmd does it a moment later.
    if (!RunningInstalledCopy()) return;
    const std::wstring exe = InstalledExe().wstring();
    wchar_t system[MAX_PATH];
    GetSystemDirectoryW(system, MAX_PATH);
    const std::wstring cmd = std::wstring(system) + L"\\cmd.exe";
    SetCurrentDirectoryW(system);
    Launch(cmd,
           L"cmd.exe /d /c \"ping -n 3 127.0.0.1 >nul & del /q \"" + exe + L"\" \"" + exe + L".old\" & rmdir \"" +
               InstallDir().wstring() + L"\"\"",
           CREATE_NO_WINDOW);
}
