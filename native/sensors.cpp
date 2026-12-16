#include "sensors.h"
#include "system.h"

#include <cpuid.h>
#include <cmath>
#include <cstdio>
#include <cwctype>
#include <vector>

namespace
{
constexpr uint32_t kIoctlGetRefCount = 0x9C402004; // CTL_CODE(40000, 0x801, METHOD_BUFFERED, ANY)
constexpr uint32_t kIoctlReadMsr = 0x9C402084;    // CTL_CODE(40000, 0x821, METHOD_BUFFERED, ANY)
constexpr wchar_t kServiceName[] = L"LowSirenRing0";
constexpr wchar_t kDevicePath[] = L"\\\\.\\WinRing0_1_2_0";

constexpr uint32_t kMsrTempTarget = 0x01A2;
constexpr uint32_t kMsrPackageThermStatus = 0x01B1;
constexpr uint32_t kMsrCoreThermStatus = 0x019C;

std::wstring SysErrorText(DWORD code)
{
    wchar_t* buffer = nullptr;
    DWORD len = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                   FORMAT_MESSAGE_IGNORE_INSERTS,
                               nullptr, code, 0, reinterpret_cast<wchar_t*>(&buffer), 0, nullptr);
    std::wstring result = len && buffer ? std::wstring(buffer, len) : L"error " + std::to_wstring(code);
    if (buffer) LocalFree(buffer);
    while (!result.empty() && (result.back() == L'\r' || result.back() == L'\n' || result.back() == L' '))
        result.pop_back();
    return result;
}

bool WriteBinaryFile(const std::wstring& path, const void* data, DWORD size)
{
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    BOOL ok = WriteFile(file, data, size, &written, nullptr);
    CloseHandle(file);
    return ok && written == size;
}

// Extracts the bundled WinRing0x64.sys from the executable resources.
bool ExtractDriver(const std::wstring& path, std::wstring& error)
{
    HMODULE module = GetModuleHandleW(nullptr);
    HRSRC res = FindResourceW(module, MAKEINTRESOURCEW(102), RT_RCDATA);
    if (!res)
    {
        error = L"driver resource missing";
        return false;
    }
    DWORD size = SizeofResource(module, res);
    HGLOBAL loaded = LoadResource(module, res);
    const void* data = loaded ? LockResource(loaded) : nullptr;
    if (!data || size == 0 || !WriteBinaryFile(path, data, size))
    {
        error = L"could not extract WinRing0x64.sys";
        return false;
    }
    return true;
}
} // namespace

bool SensorReader::ReadMsr(uint32_t index, uint64_t& value)
{
    if (_device == INVALID_HANDLE_VALUE) return false;
    value = 0;
    DWORD bytes = 0;
    BOOL ok = DeviceIoControl(_device, kIoctlReadMsr, &index, sizeof(index), &value, sizeof(value), &bytes, nullptr);
    return ok && bytes == sizeof(value);
}

bool SensorReader::OpenRing0(std::wstring& error)
{
    if (_ringOpen) return true;

    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_CREATE_SERVICE);
    if (!scm)
    {
        error = L"OpenSCManager: " + SysErrorText(GetLastError());
        DebugLog(L"ring0: %s", error.c_str());
        return false;
    }
    DebugLog(L"ring0: SCM opened");

    _service = OpenServiceW(scm, kServiceName, SERVICE_START | SERVICE_STOP | DELETE | SERVICE_QUERY_STATUS);
    if (!_service)
    {
        _sysPath = GetExeDir() + L"\\WinRing0x64.sys";
        if (GetFileAttributesW(_sysPath.c_str()) == INVALID_FILE_ATTRIBUTES)
        {
            std::wstring extractError;
            if (!ExtractDriver(_sysPath, extractError))
            {
                _sysPath = GetTempDir() + L"\\LowSirenRing0.sys";
                if (GetFileAttributesW(_sysPath.c_str()) == INVALID_FILE_ATTRIBUTES && !ExtractDriver(_sysPath, extractError))
                {
                    CloseServiceHandle(scm);
                    error = extractError;
                    return false;
                }
            }
        }

        _service = CreateServiceW(scm, kServiceName, kServiceName,
                                  SERVICE_START | SERVICE_STOP | DELETE | SERVICE_QUERY_STATUS,
                                  SERVICE_KERNEL_DRIVER, SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL,
                                  _sysPath.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr);
        if (!_service)
        {
            DWORD err = GetLastError();
            // Maybe a stale service exists and can be opened differently.
            _service = OpenServiceW(scm, kServiceName, SERVICE_START | SERVICE_STOP | DELETE | SERVICE_QUERY_STATUS);
            if (!_service)
            {
                CloseServiceHandle(scm);
                error = L"CreateService: " + SysErrorText(err);
                DebugLog(L"ring0: %s", error.c_str());
                return false;
            }
        }
    }
    CloseServiceHandle(scm);

    if (!StartServiceW(_service, 0, nullptr))
    {
        DWORD err = GetLastError();
        DebugLog(L"ring0: StartService failed %lu", err);
        // 1056 = already running, 183 = the driver object/device already exists. Both mean
        // WinRing0 is loaded (for example by an older LowSiren/LibreHardwareMonitor run),
        // so opening the device below is still the right move.
        if (err != ERROR_SERVICE_ALREADY_RUNNING && err != ERROR_ALREADY_EXISTS)
        {
            error = L"StartService: " + SysErrorText(err);
            // Delete stale service so a later attempt can recreate it.
            DeleteService(_service);
            CloseServiceHandle(_service);
            _service = nullptr;
            return false;
        }
    }

    _device = CreateFileW(kDevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                          nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (_device == INVALID_HANDLE_VALUE)
    {
        error = L"WinRing0 device: " + SysErrorText(GetLastError());
        DebugLog(L"ring0: %s", error.c_str());
        ControlService(_service, SERVICE_CONTROL_STOP, nullptr);
        DeleteService(_service);
        CloseServiceHandle(_service);
        _service = nullptr;
        return false;
    }

    DebugLog(L"ring0: device opened");
    _ringOpen = true;
    return true;
}

void SensorReader::CloseRing0()
{
    if (_device != INVALID_HANDLE_VALUE)
    {
        uint32_t refCount = 0;
        DWORD bytes = 0;
        DeviceIoControl(_device, kIoctlGetRefCount, nullptr, 0, &refCount, sizeof(refCount), &bytes, nullptr);
        CloseHandle(_device);
        _device = INVALID_HANDLE_VALUE;
        if (_service && refCount <= 1)
        {
            SERVICE_STATUS status{};
            ControlService(_service, SERVICE_CONTROL_STOP, &status);
            DeleteService(_service);
        }
    }
    if (_service)
    {
        CloseServiceHandle(_service);
        _service = nullptr;
    }
    _ringOpen = false;
}

bool SensorReader::InitCpu(std::wstring& error)
{
    if (_cpuInit) return _isIntel;
    _cpuInit = true;

    unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
    if (!__get_cpuid(0, &eax, &ebx, &ecx, &edx))
    {
        error = L"CPUID unavailable";
        return false;
    }
    _isIntel = (ebx == 0x756E6547 && edx == 0x49656E69 && ecx == 0x6C65746E); // GenuineIntel
    if (!_isIntel)
    {
        error = L"built-in MSR sensor supports Intel CPUs; install HWiNFO64 for this CPU";
        return false;
    }

    unsigned int f1[4] = {};
    __get_cpuid(1, &f1[0], &f1[1], &f1[2], &f1[3]);
    unsigned int f6[4] = {};
    bool hasLeaf6 = __get_cpuid(6, &f6[0], &f6[1], &f6[2], &f6[3]) != 0;
    _hasPackageSensor = hasLeaf6 && (f6[0] & 0x40) != 0;
    if (!_hasPackageSensor)
    {
        // Be permissive: some virtualized CPUID leaves hide the bit while the MSR still works.
        _hasPackageSensor = true;
    }

    uint64_t value = 0;
    if (ReadMsr(kMsrTempTarget, value))
    {
        unsigned tj = (unsigned)((value >> 16) & 0xFF);
        if (tj >= 50 && tj <= 125) _tjMax = tj;
    }
    return true;
}

bool SensorReader::TryReadBuiltIn(TempReading& out, std::wstring& error)
{
    if (!OpenRing0(error)) return false;
    if (!InitCpu(error)) return false;

    uint64_t value = 0;
    bool pkgOk = ReadMsr(kMsrPackageThermStatus, value);
    DebugLog(L"ring0: pkg msr ok=%d value=0x%llX tjmax=%.0f", (int)pkgOk, (unsigned long long)value, _tjMax);
    if (_hasPackageSensor && pkgOk && (value & 0x80000000ULL) != 0)
    {
        double delta = (double)((value >> 16) & 0x7F);
        int temp = (int)std::lround(_tjMax - delta);
        if (temp >= -10 && temp <= 115)
        {
            out.ok = true;
            out.degrees = temp;
            out.label = L"CPU Package";
            out.source = L"built-in sensor";
            return true;
        }
    }

    // Fallback: core digital thermal sensor on the current logical CPU.
    uint64_t affinity = SetThreadAffinityMask(GetCurrentThread(), 1);
    bool readOk = ReadMsr(kMsrCoreThermStatus, value) && (value & 0x80000000ULL) != 0;
    if (affinity) SetThreadAffinityMask(GetCurrentThread(), affinity);
    if (readOk)
    {
        double delta = (double)((value >> 16) & 0x7F);
        int temp = (int)std::lround(_tjMax - delta);
        if (temp >= -10 && temp <= 115)
        {
            out.ok = true;
            out.degrees = temp;
            out.label = L"CPU Core";
            out.source = L"built-in sensor";
            return true;
        }
    }

    error = L"built-in sensor returned no valid temperature";
    return false;
}

namespace
{
std::wstring ToLower(std::wstring s)
{
    for (auto& ch : s) ch = (wchar_t)towlower(ch);
    return s;
}

std::wstring RegString(HKEY key, const wchar_t* name, bool& found, DWORD* typeOut = nullptr)
{
    found = false;
    DWORD type = 0, size = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &size) != ERROR_SUCCESS) return {};
    if (type == REG_DWORD)
    {
        DWORD value = 0;
        DWORD len = sizeof(value);
        if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(&value), &len) == ERROR_SUCCESS)
        {
            found = true;
            if (typeOut) *typeOut = type;
            return std::to_wstring(value);
        }
        return {};
    }
    if (type != REG_SZ && type != REG_EXPAND_SZ) return {};
    if (size < sizeof(wchar_t)) return {};
    std::wstring buffer(size / sizeof(wchar_t), L'\0');
    DWORD len = size;
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(buffer.data()), &len) != ERROR_SUCCESS)
        return {};
    while (!buffer.empty() && buffer.back() == L'\0') buffer.pop_back();
    found = true;
    if (typeOut) *typeOut = type;
    return buffer;
}

bool ParseLeadingNumber(const std::wstring& raw, double& value)
{
    size_t start = 0;
    while (start < raw.size() && iswspace(raw[start])) ++start;
    std::wstring text = raw.substr(start);
    for (auto& ch : text)
    {
        if (ch == L',') ch = L'.';
        else if (!(iswdigit(ch) || ch == L'+' || ch == L'-' || ch == L'.')) break;
    }
    if (text.empty()) return false;
    wchar_t* end = nullptr;
    value = wcstod(text.c_str(), &end);
    return end != text.c_str();
}
} // namespace

bool SensorReader::TryReadHwinfo(TempReading& out, std::wstring& error)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"SOFTWARE\\HWiNFO64\\VSB", 0, KEY_READ, &key) != ERROR_SUCCESS)
    {
        _hwinfoIndex.clear();
        _hwinfoLabel.clear();
        error = L"HWiNFO64 not running";
        return false;
    }

    if (_hwinfoIndex.empty())
    {
        static const wchar_t* preferred[] = {
            L"cpu package", L"cpu die (average)", L"cpu (tctl/tdie)", L"cpu die",
            L"core (tctl/tdie)", L"cpu temperature", L"package"
        };
        int bestScore = -1;
        std::wstring bestIndex, bestLabel;
        for (DWORD i = 0;; ++i)
        {
            wchar_t name[256];
            DWORD nameLen = 256;
            LSTATUS st = RegEnumValueW(key, i, name, &nameLen, nullptr, nullptr, nullptr, nullptr);
            if (st == ERROR_NO_MORE_ITEMS) break;
            if (st != ERROR_SUCCESS) continue;
            if (_wcsnicmp(name, L"Label", 5) != 0) continue;

            bool found = false;
            std::wstring label = RegString(key, name, found);
            if (!found || label.empty()) continue;
            while (!label.empty() && iswspace(label.front())) label.erase(label.begin());
            while (!label.empty() && iswspace(label.back())) label.pop_back();
            std::wstring lower = ToLower(label);
            int score = -1;
            for (int p = 0; p < (int)(sizeof(preferred) / sizeof(preferred[0])); ++p)
            {
                if (lower.find(preferred[p]) != std::wstring::npos)
                {
                    score = (int)(sizeof(preferred) / sizeof(preferred[0])) - p;
                    break;
                }
            }
            if (score < 0 && lower.find(L"cpu") != std::wstring::npos &&
                (lower.find(L"temp") != std::wstring::npos || lower.find(L"package") != std::wstring::npos ||
                 lower.find(L"die") != std::wstring::npos))
            {
                score = 1;
            }
            if (score > bestScore)
            {
                bestScore = score;
                bestIndex = name + 5;
                bestLabel = label;
            }
        }
        if (bestScore > 0)
        {
            _hwinfoIndex = bestIndex;
            _hwinfoLabel = bestLabel;
        }
    }

    if (_hwinfoIndex.empty())
    {
        RegCloseKey(key);
        error = L"no CPU temperature sensor in HWiNFO64";
        return false;
    }

    bool gotAny = false;
    double rawValue = 0;
    bool rawOk = false;
    {
        bool found = false;
        std::wstring raw = RegString(key, (L"ValueRaw" + _hwinfoIndex).c_str(), found);
        if (found && ParseLeadingNumber(raw, rawValue)) rawOk = true;
        if (!rawOk)
        {
            std::wstring formatted = RegString(key, (L"Value" + _hwinfoIndex).c_str(), found);
            if (found && ParseLeadingNumber(formatted, rawValue)) rawOk = true;
        }
    }
    RegCloseKey(key);

    if (!rawOk)
    {
        _hwinfoIndex.clear();
        error = L"HWiNFO64 sensor value missing";
        return false;
    }

    // ValueRaw may be degrees, tenths of a degree, or milli-degrees depending on sensor/version.
    double candidates[3] = { rawValue, rawValue / 10.0, rawValue / 1000.0 };
    for (int i = 0; i < 3; ++i)
    {
        double v = candidates[i];
        if (v >= -10.0 && v <= 115.0)
        {
            out.ok = true;
            out.degrees = (int)std::lround(v);
            out.label = _hwinfoLabel.empty() ? L"CPU" : _hwinfoLabel;
            out.source = L"HWiNFO64";
            gotAny = true;
            break;
        }
    }
    if (!gotAny)
    {
        _hwinfoIndex.clear();
        error = L"HWiNFO64 reading out of range";
        return false;
    }
    return true;
}

TempReading SensorReader::Read(bool elevated, std::wstring* errorOut)
{
    TempReading result;
    std::wstring builtInError, hwinfoError;

    if (!elevated)
    {
        DebugLog(L"sensors: not elevated, skipping built-in");
    }
    else if (TryReadBuiltIn(result, builtInError))
    {
        DebugLog(L"sensors: built-in %d C (%s)", result.degrees, result.label.c_str());
        if (errorOut) errorOut->clear();
        return result;
    }
    else
    {
        DebugLog(L"sensors: built-in failed: %s", builtInError.c_str());
    }

    if (TryReadHwinfo(result, hwinfoError))
    {
        DebugLog(L"sensors: hwinfo %d C (%s)", result.degrees, result.label.c_str());
        if (errorOut) errorOut->clear();
        return result;
    }
    DebugLog(L"sensors: hwinfo failed: %s", hwinfoError.c_str());

    if (errorOut)
    {
        *errorOut = elevated ? (builtInError + (hwinfoError.empty() ? L"" : L" / " + hwinfoError)) : hwinfoError;
    }
    return result;
}

void SensorReader::Close()
{
    CloseRing0();
    _hwinfoIndex.clear();
    _hwinfoLabel.clear();
    _cpuInit = false;
}
