#include "system.h"

#include <shellapi.h>
#include <sddl.h>
#include <cstdarg>
#include <cstring>
#include <cwctype>
#include <cstdio>
#include <vector>

namespace
{
constexpr int kIpcPort = 49731;
constexpr wchar_t kTaskName[] = L"LowSiren";
constexpr wchar_t kLegacyRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

bool RunHidden(const std::wstring& commandLine, DWORD timeoutMs, DWORD* exitCodeOut = nullptr)
{
    std::vector<wchar_t> mutableCommand(commandLine.begin(), commandLine.end());
    mutableCommand.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, mutableCommand.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &si, &pi))
        return false;

    DWORD wait = WaitForSingleObject(pi.hProcess, timeoutMs);
    if (wait == WAIT_TIMEOUT)
    {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 500);
    }
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (exitCodeOut) *exitCodeOut = code;
    return wait != WAIT_TIMEOUT && code == 0;
}

bool IpcTryShowOnce()
{
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return false;

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(kIpcPort);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    u_long nonBlocking = 1;
    ioctlsocket(s, FIONBIO, &nonBlocking);

    bool connected = false;
    int result = connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    if (result == 0)
    {
        connected = true;
    }
    else if (WSAGetLastError() == WSAEWOULDBLOCK)
    {
        fd_set writeSet;
        FD_ZERO(&writeSet);
        FD_SET(s, &writeSet);
        timeval timeout{0, 350000};
        if (select(0, nullptr, &writeSet, nullptr, &timeout) > 0)
        {
            int error = 0;
            int len = sizeof(error);
            if (getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &len) == 0 && error == 0)
                connected = true;
        }
    }

    if (connected)
    {
        const char message[] = "SHOW\n";
        send(s, message, (int)(sizeof(message) - 1), 0);
        closesocket(s);
        return true;
    }
    closesocket(s);
    return false;
}

bool RunTaskCommand(const std::wstring& arguments, DWORD timeoutMs)
{
    return RunHidden(L"schtasks.exe " + arguments, timeoutMs);
}

std::wstring CurrentUserSid()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};

    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<BYTE> buffer(size);
    std::wstring result;
    if (size != 0 && GetTokenInformation(token, TokenUser, buffer.data(), size, &size))
    {
        auto* user = reinterpret_cast<TOKEN_USER*>(buffer.data());
        LPWSTR text = nullptr;
        if (ConvertSidToStringSidW(user->User.Sid, &text))
        {
            result = text;
            LocalFree(text);
        }
    }
    CloseHandle(token);
    return result;
}

std::wstring XmlEscape(const std::wstring& text)
{
    std::wstring out;
    out.reserve(text.size());
    for (wchar_t ch : text)
    {
        switch (ch)
        {
        case L'&': out += L"&amp;"; break;
        case L'<': out += L"&lt;"; break;
        case L'>': out += L"&gt;"; break;
        case L'"': out += L"&quot;"; break;
        default: out += ch; break;
        }
    }
    return out;
}

bool WriteUtf16File(const std::wstring& path, const std::wstring& text)
{
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    const BYTE bom[2] = {0xFF, 0xFE};
    DWORD written = 0;
    BOOL ok = WriteFile(file, bom, 2, &written, nullptr) && written == 2;
    DWORD bytes = (DWORD)(text.size() * sizeof(wchar_t));
    if (ok)
    {
        ok = WriteFile(file, text.c_str(), bytes, &written, nullptr) && written == bytes;
    }
    CloseHandle(file);
    return ok != FALSE;
}
} // namespace

void DebugLog(const wchar_t* format, ...)
{
    static int enabled = -1;
    if (enabled < 0)
    {
        wchar_t value[8] = {};
        enabled = GetEnvironmentVariableW(L"LOWSIREN_DEBUG", value, 8) > 0 ? 1 : 0;
    }
    if (!enabled) return;

    wchar_t buffer[2048];
    va_list args;
    va_start(args, format);
    _vsnwprintf_s(buffer, _countof(buffer), _TRUNCATE, format, args);
    va_end(args);

    std::wstring line = buffer;
    line += L"\r\n";
    OutputDebugStringW(line.c_str());

    std::wstring path = GetTempDir() + L"\\LowSiren-native.log";
    HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE)
    {
        DWORD written = 0;
        WriteFile(file, line.c_str(), (DWORD)(line.size() * sizeof(wchar_t)), &written, nullptr);
        CloseHandle(file);
    }
}

std::wstring GetExePath()
{
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;)
    {
        DWORD len = GetModuleFileNameW(nullptr, buffer.data(), (DWORD)buffer.size());
        if (len == 0) return {};
        if (len < buffer.size() - 1)
        {
            buffer.resize(len);
            return buffer;
        }
        buffer.resize(buffer.size() * 2);
    }
}

std::wstring GetExeDir()
{
    std::wstring path = GetExePath();
    size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : path.substr(0, slash);
}

std::wstring GetTempDir()
{
    wchar_t buffer[MAX_PATH];
    DWORD len = GetTempPathW(MAX_PATH, buffer);
    std::wstring result(buffer, len);
    while (!result.empty() && (result.back() == L'\\' || result.back() == L'/')) result.pop_back();
    return result;
}

bool IsElevated()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elevation{};
    DWORD size = sizeof(elevation);
    BOOL ok = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size);
    CloseHandle(token);
    return ok && elevation.TokenIsElevated != 0;
}

void LegacyCleanup()
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kLegacyRunKey, 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS)
    {
        RegDeleteValueW(key, L"LowSiren");
        RegDeleteValueW(key, L"UpsirenControl");
        RegCloseKey(key);
    }
}

std::wstring ReadCpuName()
{
    wchar_t buffer[512];
    DWORD size = sizeof(buffer);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                     L"ProcessorNameString", RRF_RT_REG_SZ, nullptr, buffer, &size) != ERROR_SUCCESS)
        return {};
    std::wstring name(buffer);
    while (!name.empty() && iswspace(name.front())) name.erase(name.begin());
    while (!name.empty() && iswspace(name.back())) name.pop_back();
    return name;
}

bool TaskIsInstalled()
{
    return RunTaskCommand(L"/query /tn \"" + std::wstring(kTaskName) + L"\"", 4000);
}

bool TaskTryRun()
{
    return RunTaskCommand(L"/run /tn \"" + std::wstring(kTaskName) + L"\"", 4000);
}

bool TaskInstall()
{
    std::wstring exe = GetExePath();
    if (exe.empty()) return false;
    std::wstring sid = CurrentUserSid();
    if (sid.empty()) return false;

    // schtasks' command-line switches always create a task with "stop if the computer
    // is idle" enabled, which silently terminates the monitor. Register from XML so the
    // app can keep running for the whole session, on battery, and with no time limit.
    std::wstring xml;
    xml.reserve(2048);
    xml += L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n";
    xml += L"<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\r\n";
    xml += L"  <RegistrationInfo><URI>\\LowSiren</URI></RegistrationInfo>\r\n";
    xml += L"  <Principals><Principal id=\"Author\"><UserId>";
    xml += sid;
    xml += L"</UserId><LogonType>InteractiveToken</LogonType><RunLevel>HighestAvailable</RunLevel></Principal></Principals>\r\n";
    xml += L"  <Settings>\r\n";
    xml += L"    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>\r\n";
    xml += L"    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>\r\n";
    xml += L"    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>\r\n";
    xml += L"    <AllowHardTerminate>true</AllowHardTerminate>\r\n";
    xml += L"    <StartWhenAvailable>true</StartWhenAvailable>\r\n";
    xml += L"    <RunOnlyIfNetworkAvailable>false</RunOnlyIfNetworkAvailable>\r\n";
    xml += L"    <IdleSettings><StopOnIdleEnd>false</StopOnIdleEnd><RestartOnIdle>false</RestartOnIdle></IdleSettings>\r\n";
    xml += L"    <AllowStartOnDemand>true</AllowStartOnDemand>\r\n";
    xml += L"    <Enabled>true</Enabled>\r\n";
    xml += L"    <Hidden>false</Hidden>\r\n";
    xml += L"    <RunOnlyIfIdle>false</RunOnlyIfIdle>\r\n";
    xml += L"    <WakeToRun>false</WakeToRun>\r\n";
    xml += L"    <ExecutionTimeLimit>PT0S</ExecutionTimeLimit>\r\n";
    xml += L"    <Priority>7</Priority>\r\n";
    xml += L"  </Settings>\r\n";
    xml += L"  <Triggers><LogonTrigger><Enabled>true</Enabled><Delay>PT2S</Delay></LogonTrigger></Triggers>\r\n";
    xml += L"  <Actions Context=\"Author\"><Exec><Command>\"";
    xml += XmlEscape(exe);
    xml += L"\"</Command><Arguments>--minimized</Arguments></Exec></Actions>\r\n";
    xml += L"</Task>\r\n";

    std::wstring path = GetTempDir() + L"\\LowSirenTask.xml";
    if (!WriteUtf16File(path, xml)) return false;

    bool ok = RunTaskCommand(L"/create /tn \"" + std::wstring(kTaskName) + L"\" /xml \"" + path +
                                 L"\" /f",
                             12000);
    DeleteFileW(path.c_str());
    return ok;
}

bool TaskDelete()
{
    return RunTaskCommand(L"/delete /tn \"" + std::wstring(kTaskName) + L"\" /f", 6000);
}

bool RunElevatedAndWait(const std::wstring& args, DWORD waitMs, DWORD* exitCode)
{
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    info.lpVerb = L"runas";
    info.lpFile = GetExePath().c_str();
    info.lpParameters = args.c_str();
    info.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&info)) return false;
    if (info.hProcess)
    {
        DWORD wait = WaitForSingleObject(info.hProcess, waitMs);
        if (wait == WAIT_TIMEOUT) TerminateProcess(info.hProcess, 1);
        if (exitCode)
        {
            DWORD code = 1;
            GetExitCodeProcess(info.hProcess, &code);
            *exitCode = code;
        }
        CloseHandle(info.hProcess);
    }
    return true;
}

bool RelaunchElevated(const std::wstring& args)
{
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    info.lpVerb = L"runas";
    info.lpFile = GetExePath().c_str();
    info.lpParameters = args.c_str();
    info.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&info)) return false;
    if (info.hProcess) CloseHandle(info.hProcess);
    return true;
}

bool IpcTryShowExisting(int waitMs)
{
    ULONGLONG deadline = GetTickCount64() + (waitMs > 0 ? (ULONGLONG)waitMs : 0);
    for (;;)
    {
        if (IpcTryShowOnce()) return true;
        if (waitMs <= 0 || GetTickCount64() >= deadline) return false;
        Sleep(150);
    }
}

bool IpcServer::Start(HWND notifyWindow, UINT notifyMessage)
{
    _hwnd = notifyWindow;
    _msg = notifyMessage;

    _listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (_listen == INVALID_SOCKET) return false;

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(kIpcPort);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(_listen, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        listen(_listen, SOMAXCONN) != 0)
    {
        closesocket(_listen);
        _listen = INVALID_SOCKET;
        return false;
    }

    _thread = CreateThread(nullptr, 0, ThreadProc, this, 0, nullptr);
    if (!_thread)
    {
        closesocket(_listen);
        _listen = INVALID_SOCKET;
        return false;
    }
    return true;
}

DWORD WINAPI IpcServer::ThreadProc(LPVOID param)
{
    reinterpret_cast<IpcServer*>(param)->AcceptLoop();
    return 0;
}

void IpcServer::AcceptLoop()
{
    for (;;)
    {
        SOCKET client = accept(_listen, nullptr, nullptr);
        if (client == INVALID_SOCKET) break;
        char buffer[32] = {};
        int received = recv(client, buffer, (int)sizeof(buffer) - 1, 0);
        closesocket(client);
        if (received >= 4 && strncmp(buffer, "SHOW", 4) == 0)
        {
            HWND hwnd = _hwnd;
            if (hwnd) PostMessageW(hwnd, _msg, 0, 0);
        }
    }
}

void IpcServer::Stop()
{
    if (_listen != INVALID_SOCKET)
    {
        closesocket(_listen);
        _listen = INVALID_SOCKET;
    }
    if (_thread)
    {
        WaitForSingleObject(_thread, 1000);
        CloseHandle(_thread);
        _thread = nullptr;
    }
}
