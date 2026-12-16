#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>
#include <string>

void DebugLog(const wchar_t* format, ...);
std::wstring GetExePath();
std::wstring GetExeDir();
std::wstring GetTempDir();
bool IsElevated();
void LegacyCleanup();
std::wstring ReadCpuName();

bool TaskIsInstalled();
bool TaskTryRun();
bool TaskInstall();
bool TaskDelete();
bool RelaunchElevated(const std::wstring& args);
bool RunElevatedAndWait(const std::wstring& args, DWORD waitMs, DWORD* exitCode = nullptr);

bool IpcTryShowExisting(int waitMs);

class IpcServer
{
public:
    bool Start(HWND notifyWindow, UINT notifyMessage);
    void Stop();

private:
    static DWORD WINAPI ThreadProc(LPVOID param);
    void AcceptLoop();

    HWND _hwnd = nullptr;
    UINT _msg = 0;
    SOCKET _listen = INVALID_SOCKET;
    HANDLE _thread = nullptr;
};
