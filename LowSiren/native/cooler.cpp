#include "cooler.h"

#include <setupapi.h>
#include <hidsdi.h>
#include <vector>

namespace
{
constexpr USHORT kVendorId = 0x5131;
constexpr USHORT kProductId = 0x2007;
constexpr int kReportSize = 65;
} // namespace

bool Cooler::Open()
{
    Close();

    GUID hidGuid{};
    HidD_GetHidGuid(&hidGuid);
    HDEVINFO set = SetupDiGetClassDevsW(&hidGuid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return false;

    SP_DEVICE_INTERFACE_DATA interfaceData{};
    interfaceData.cbSize = sizeof(interfaceData);
    for (DWORD index = 0; SetupDiEnumDeviceInterfaces(set, nullptr, &hidGuid, index, &interfaceData); ++index)
    {
        DWORD required = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &interfaceData, nullptr, 0, &required, nullptr);
        if (required == 0) continue;

        std::vector<BYTE> buffer(required);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buffer.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (!SetupDiGetDeviceInterfaceDetailW(set, &interfaceData, detail, required, nullptr, nullptr))
            continue;

        HANDLE handle = CreateFileW(detail->DevicePath, GENERIC_READ | GENERIC_WRITE,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE) continue;

        HIDD_ATTRIBUTES attributes{};
        attributes.Size = sizeof(attributes);
        if (HidD_GetAttributes(handle, &attributes) && attributes.VendorID == kVendorId &&
            attributes.ProductID == kProductId)
        {
            _handle = handle;
            break;
        }
        CloseHandle(handle);
    }

    SetupDiDestroyDeviceInfoList(set);
    return _handle != INVALID_HANDLE_VALUE;
}

bool Cooler::WritePacket(int temperatureC, bool blank)
{
    if (_handle == INVALID_HANDLE_VALUE) return false;

    BYTE packet[kReportSize] = {};
    packet[0] = 0x00;
    if (!blank) packet[2] = (BYTE)temperatureC;

    DWORD written = 0;
    if (WriteFile(_handle, packet, kReportSize, &written, nullptr) && written > 0)
        return true;

    // Some HID stacks prefer the explicit output-report call.
    if (HidD_SetOutputReport(_handle, packet, kReportSize))
        return true;

    return false;
}

bool Cooler::Send(int temperatureC)
{
    if (_handle == INVALID_HANDLE_VALUE && !Open()) return false;
    if (WritePacket(temperatureC, false)) return true;

    Close();
    if (!Open()) return false;
    if (WritePacket(temperatureC, false)) return true;

    Close();
    return false;
}

void Cooler::TurnOffDisplay()
{
    if (_handle == INVALID_HANDLE_VALUE && !Open()) return;
    for (int i = 0; i < 3; ++i)
    {
        WritePacket(0, true);
        Sleep(40);
    }
}

void Cooler::Close()
{
    if (_handle != INVALID_HANDLE_VALUE)
    {
        CloseHandle(_handle);
        _handle = INVALID_HANDLE_VALUE;
    }
}
