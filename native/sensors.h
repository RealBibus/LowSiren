#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>
#include <cstdint>
#include <string>

struct TempReading
{
    bool ok = false;
    int degrees = 0;
    std::wstring label;
    std::wstring source;
};

// Reads the CPU temperature from the built-in MSR sensor (Intel via WinRing0)
// and falls back to HWiNFO64's VSB registry block.
class SensorReader
{
public:
    SensorReader() = default;
    ~SensorReader() { Close(); }

    SensorReader(const SensorReader&) = delete;
    SensorReader& operator=(const SensorReader&) = delete;

    TempReading Read(bool elevated, std::wstring* errorOut = nullptr);
    void Close();

private:
    bool TryReadBuiltIn(TempReading& out, std::wstring& error);
    bool TryReadHwinfo(TempReading& out, std::wstring& error);
    bool OpenRing0(std::wstring& error);
    void CloseRing0();
    bool ReadMsr(uint32_t index, uint64_t& value);
    bool InitCpu(std::wstring& error);

    bool _ringOpen = false;
    bool _cpuInit = false;
    bool _isIntel = false;
    bool _hasPackageSensor = false;
    double _tjMax = 100.0;
    HANDLE _device = INVALID_HANDLE_VALUE;
    SC_HANDLE _service = nullptr;
    std::wstring _sysPath;

    std::wstring _hwinfoIndex;
    std::wstring _hwinfoLabel;
};
