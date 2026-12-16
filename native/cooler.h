#pragma once
#include <windows.h>

// Upsiren Walrus Assassin 90/120 cooler HID interface (VID 0x5131, PID 0x2007).
class Cooler
{
public:
    Cooler() = default;
    ~Cooler() { Close(); }

    Cooler(const Cooler&) = delete;
    Cooler& operator=(const Cooler&) = delete;

    bool Send(int temperatureC);
    void TurnOffDisplay();
    void Close();
    bool IsOpen() const { return _handle != INVALID_HANDLE_VALUE; }

private:
    bool Open();
    bool WritePacket(int temperatureC, bool blank);

    HANDLE _handle = INVALID_HANDLE_VALUE;
};
