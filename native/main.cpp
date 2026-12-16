#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>
#include <shellapi.h>
#include <objbase.h>

#include <string>
#include <vector>

#include "app.h"
#include "system.h"

namespace
{
std::vector<std::wstring> ParseArgs()
{
    std::vector<std::wstring> result;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return result;
    for (int i = 1; i < argc; ++i) result.emplace_back(argv[i]);
    LocalFree(argv);
    return result;
}

bool HasFlag(const std::vector<std::wstring>& args, const wchar_t* flag)
{
    for (const auto& arg : args)
    {
        if (_wcsicmp(arg.c_str(), flag) == 0) return true;
    }
    return false;
}
} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int)
{
    WSADATA wsa{};
    bool wsaStarted = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;

    int exitCode = 0;
    {
        LegacyCleanup();

        std::vector<std::wstring> args = ParseArgs();
        bool isSetup = HasFlag(args, L"--setup-task");
        bool startMinimized = HasFlag(args, L"--minimized") || HasFlag(args, L"--hidden");
        bool standalone = HasFlag(args, L"--standalone");

        // Elevation helpers used by the in-window autostart toggle.
        if (HasFlag(args, L"--task-install"))
        {
            exitCode = TaskInstall() ? 0 : 1;
            if (wsaStarted) WSACleanup();
            return exitCode;
        }
        if (HasFlag(args, L"--task-remove"))
        {
            exitCode = TaskDelete() ? 0 : 1;
            if (wsaStarted) WSACleanup();
            return exitCode;
        }

        if (!standalone)
        {
            // Already running (usually the elevated instance from the logon task): just show it.
            if (IpcTryShowExisting(0))
            {
                if (wsaStarted) WSACleanup();
                return 0;
            }

            if (!IsElevated() && !isSetup)
            {
                // If the scheduled task already exists, try to start it without UAC.
                if (TaskIsInstalled() && TaskTryRun() && IpcTryShowExisting(4000))
                {
                    if (wsaStarted) WSACleanup();
                    return 0;
                }

                // One-time UAC prompt: install the elevated logon task and start elevated from now on.
                std::wstring elevateArgs = startMinimized ? L"--setup-task --minimized" : L"--setup-task";
                if (RelaunchElevated(elevateArgs))
                {
                    if (wsaStarted) WSACleanup();
                    return 0;
                }
                // UAC cancelled: keep running non-elevated (HWiNFO fallback only).
            }
            else if (isSetup && IsElevated())
            {
                TaskInstall();
            }
        }

        DebugLog(L"main: standalone=%d setup=%d minimized=%d elevated=%d", (int)standalone, (int)isSetup,
                 (int)startMinimized, (int)IsElevated());
        App app;
        if (app.Init(instance, startMinimized))
        {
            DebugLog(L"main: entering message loop");
            exitCode = app.Run();
            DebugLog(L"main: loop exited %d", exitCode);
        }
        else
        {
            DebugLog(L"main: init failed");
            exitCode = 1;
        }
    }

    if (wsaStarted) WSACleanup();
    return exitCode;
}
