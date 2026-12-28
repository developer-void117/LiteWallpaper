#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <cwchar>
#include <string>
#include <vector>

#include "app.h"
#include "install.h"
#include "log.h"
#include "optimizer.h"
#include "util.h"

std::wstring Widen(const std::string& utf8) {
    std::wstring out(static_cast<size_t>(MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                                                             nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(),
                        static_cast<int>(out.size()));
    return out;
}

std::string Narrow(const std::wstring& text) {
    std::string out(static_cast<size_t>(WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                                            nullptr, 0, nullptr, nullptr)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(),
                        static_cast<int>(out.size()), nullptr, nullptr);
    return out;
}

std::wstring ExePath() {
    static const std::wstring path = [] {
        std::wstring buffer(32768, L'\0');
        buffer.resize(GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size())));
        buffer.shrink_to_fit();
        return buffer;
    }();
    return path;
}

namespace {

std::vector<std::wstring> Arguments() {
    int count = 0;
    wchar_t** args = CommandLineToArgvW(GetCommandLineW(), &count);
    std::vector<std::wstring> result;
    for (int i = 1; args && i < count; ++i) result.emplace_back(args[i]);
    LocalFree(args);
    return result;
}

// Asks a running copy to close and waits until it has.
void StopRunningCopy(const wchar_t* controller = kControllerClass) {
    HWND running = FindWindowW(controller, nullptr);
    if (!running) return;
    DWORD id = 0;
    GetWindowThreadProcessId(running, &id);
    UniqueHandle process(OpenProcess(SYNCHRONIZE, FALSE, id));
    PostMessageW(running, WM_CLOSE, 0, 0);
    if (process) WaitForSingleObject(process.get(), 10000);
}

int Ask(const wchar_t* title, const wchar_t* text, const std::vector<TASKDIALOG_BUTTON>& buttons) {
    TASKDIALOGCONFIG config{sizeof(config)};
    config.dwFlags = TDF_USE_COMMAND_LINKS | TDF_ALLOW_DIALOG_CANCELLATION;
    config.pszWindowTitle = L"Livescape";
    config.pszMainInstruction = title;
    config.pszContent = text;
    config.pButtons = buttons.data();
    config.cButtons = static_cast<UINT>(buttons.size());
    config.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    int choice = IDCANCEL;
    Ok(TaskDialogIndirect(&config, &choice, nullptr, nullptr), L"TaskDialog");
    return choice;
}

int Main(HINSTANCE instance) {
    const std::vector<std::wstring> args = Arguments();
    const auto has = [&](const wchar_t* name) { return std::find(args.begin(), args.end(), name) != args.end(); };

    if (!args.empty() && args[0] == L"--optimize") return RunOptimizer({args.begin() + 1, args.end()});
    if (has(L"--exit")) {
        StopRunningCopy();
        return 0;
    }
    if (has(L"--uninstall")) {
        const int choice = Ask(L"Uninstall Livescape?",
                               L"This removes the app, its shortcuts and its settings. Your videos are kept.",
                               {{IDYES, L"Uninstall"}});
        if (choice == IDYES) {
            StopRunningCopy();
            Uninstall();
        }
        return 0;
    }
    for (size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i] != L"--wait-for") continue;
        // The previous copy is closing after an update or install.
        UniqueHandle old(OpenProcess(SYNCHRONIZE, FALSE, wcstoul(args[i + 1].c_str(), nullptr, 10)));
        if (old) WaitForSingleObject(old.get(), 10000);
        DeleteOldVersion();
        DeleteOldInstall();
        // Explorer remembers the old file's icon for the shortcuts and taskbar until told.
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    }

    if (RunningOldInstall()) {  // The old app has just updated itself to this one.
        StopRunningCopy(OLD_APP_ID L".Controller");
        StopRunningCopy();
        std::wstring error;
        if (ReplaceOldInstall(error) && StartInstalledCopy(has(L"--background"))) return 0;
        CopyOldSettings();
        Log(L"Could not move over from the old name; running from here");
    }

    if (!RunningInstalledCopy() && !has(L"--portable") && !has(L"--background")) {
        const int choice = Ask(L"Install Livescape?",
                               L"Installing adds a Desktop and Start menu shortcut. It does not need administrator "
                               L"rights, and you can uninstall it from Windows Settings.",
                               {{IDYES, L"Install"}, {IDNO, L"Run once without installing"}});
        if (choice == IDCANCEL) return 0;
        if (choice == IDYES) {
            StopRunningCopy();
            std::wstring error;
            const bool replaces = OldInstallExists();
            if (replaces) StopRunningCopy(OLD_APP_ID L".Controller");
            const bool installed = replaces ? ReplaceOldInstall(error) : Install(error);
            if (!error.empty()) MessageBoxW(nullptr, error.c_str(), L"Livescape", MB_OK | MB_ICONWARNING);
            if (installed) StartInstalledCopy();
            return installed ? 0 : 1;
        }
    }

    UniqueHandle mutex(CreateMutexW(nullptr, TRUE, L"Local\\" APP_ID L".Instance"));
    if (!mutex) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND running = FindWindowW(kControllerClass, nullptr)) {
            DWORD id = 0;
            GetWindowThreadProcessId(running, &id);
            AllowSetForegroundWindow(id);
            PostMessageW(running, WM_APP_SHOW, 0, 0);
        }
        return 0;
    }

    Log(L"Livescape " APP_VERSION L" started");
    int result = 1;
    {
        App app;
        if (app.Start(instance, has(L"--background"))) {
            result = app.Run();
        } else {
            Log(L"Startup failed: %lu", GetLastError());
        }
    }
    Log(L"Livescape stopped");
    return result;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) return 1;
    const int result = Main(instance);
    CoUninitialize();
    return result;
}
