using System;
using System.Linq;
using System.Security.Principal;
using System.Threading;
using System.Threading.Tasks;
using HidSharp;

namespace LowSiren;

public enum TemperatureSourceMode
{
    Auto,
    HWiNFO,
    BuiltIn
}

public sealed class LowSirenController : IDisposable
{
    // Protocol / hardware constants (from the open-source Upsiren Walrus Assassin 90/120 project)
    public const int VendorId = 0x5131;
    public const int ProductId = 0x2007;
    public const int MinTemp = 0;
    public const int MaxTemp = 115;
    public const double DefaultRefreshSeconds = 2.0;
    public const int HidReportSize = 65; // 1 report id byte + 64-byte payload

    private readonly object _sync = new();
    private readonly HwinfoTemperatureSource _hwinfo = new();
    private readonly BuiltInTemperatureSource _builtIn = new();

    private CancellationTokenSource? _cts;
    private Task? _loopTask;
    private HidDevice? _device;
    private HidStream? _stream;
    private bool _disposed;

    /// <summary>True when the process happens to run with administrator rights.</summary>
    public static bool IsElevated { get; } = CheckElevated();

    public bool IsRunning { get { lock (_sync) return _cts != null; } }
    public double RefreshSeconds { get; set; } = DefaultRefreshSeconds;

    public TemperatureSourceMode PreferredSource { get; set; } = TemperatureSourceMode.Auto;

    public event Action<ControllerStatus>? StatusChanged;

    public void Start()
    {
        lock (_sync)
        {
            if (_cts != null) return;
            _cts = new CancellationTokenSource();
            var token = _cts.Token;
            _loopTask = Task.Run(() => LoopAsync(token), token);
        }
        Publish(new ControllerStatus { Message = "Controller started.", IsRunning = true });
    }

    public async Task StopAsync()
    {
        CancellationTokenSource? cts;
        Task? loop;
        lock (_sync)
        {
            cts = _cts;
            loop = _loopTask;
            _cts = null;
            _loopTask = null;
        }
        if (cts == null)
        {
            TurnOffDisplay();
            CloseDevice();
            return;
        }

        try { cts.Cancel(); } catch { }
        if (loop != null)
        {
            try { await loop.ConfigureAwait(false); } catch { }
        }
        cts.Dispose();
        TurnOffDisplay();
        CloseDevice();
        Publish(new ControllerStatus { Message = "Controller stopped.", IsRunning = false });
    }

    /// <summary>
    /// Best-effort blank frame so the panel does not keep the last temperature on screen.
    /// </summary>
    public void TurnOffDisplay()
    {
        try
        {
            if (_stream == null && !TryOpenDevice(out _)) return;
            var blank = new byte[HidReportSize];
            for (var i = 0; i < 3; i++)
            {
                _stream!.Write(blank);
                Thread.Sleep(40);
            }
        }
        catch
        {
            // The panel may be unplugged; nothing else to do.
        }
    }

    private async Task LoopAsync(CancellationToken token)
    {
        while (!token.IsCancellationRequested)
        {
            Publish(Tick());
            try
            {
                await Task.Delay(TimeSpan.FromSeconds(Math.Max(0.5, RefreshSeconds)), token).ConfigureAwait(false);
            }
            catch (OperationCanceledException)
            {
                break;
            }
        }
    }

    private ControllerStatus Tick()
    {
        var reading = ReadCpuTemp(out var error);
        if (reading == null)
        {
            return new ControllerStatus
            {
                IsRunning = true,
                DeviceConnected = _stream != null,
                Message = error ?? "Searching for a CPU temperature source...",
                LastUpdate = DateTime.Now
            };
        }

        var temp = reading.Value.Degrees;
        var sent = TrySendTemperature(temp, out var sendError);
        return new ControllerStatus
        {
            IsRunning = true,
            DeviceConnected = sent,
            TemperatureC = temp,
            SensorLabel = reading.Value.Label,
            Source = reading.Value.Source,
            Message = sent ? $"Sent {temp} °C to the cooler display." : (sendError ?? "Failed to send temperature."),
            LastUpdate = DateTime.Now,
            LastSentOk = sent
        };
    }

    private TemperatureReading? ReadCpuTemp(out string? error)
    {
        error = null;

        switch (PreferredSource)
        {
            case TemperatureSourceMode.HWiNFO:
            {
                var reading = _hwinfo.Read();
                error = _hwinfo.LastError;
                return reading;
            }
            case TemperatureSourceMode.BuiltIn:
            {
                var reading = _builtIn.Read();
                error = _builtIn.LastError;
                return reading;
            }
            default:
            {
                // Built-in MSR sensor needs elevation and gives the real CPU temperature.
                if (IsElevated)
                {
                    var builtIn = _builtIn.Read();
                    if (builtIn != null) return builtIn;
                }

                // HWiNFO64 VSB works without any administrator rights.
                var hwinfo = _hwinfo.Read();
                if (hwinfo != null) return hwinfo;

                error = IsElevated
                    ? JoinErrors(_builtIn.LastError, _hwinfo.LastError)
                    : _hwinfo.LastError;
                if (string.IsNullOrWhiteSpace(error))
                    error = "No CPU temperature source available.";
                return null;
            }
        }
    }

    private static string? JoinErrors(string? first, string? second)
    {
        if (string.IsNullOrWhiteSpace(first)) return second;
        if (string.IsNullOrWhiteSpace(second)) return first;
        return first + " " + second;
    }

    private static bool CheckElevated()
    {
        if (!OperatingSystem.IsWindows()) return false;
        try
        {
            using var identity = WindowsIdentity.GetCurrent();
            return new WindowsPrincipal(identity).IsInRole(WindowsBuiltInRole.Administrator);
        }
        catch
        {
            return false;
        }
    }

    private static byte[] BuildPacket(int temp)
    {
        // 65-byte HID report: [reportId=0x00] + [64-byte payload], payload[1] = temperature.
        var packet = new byte[HidReportSize];
        packet[0] = 0x00;
        packet[2] = (byte)temp;
        return packet;
    }

    private bool TrySendTemperature(int temp, out string? error)
    {
        error = null;
        try
        {
            if (_stream == null && !TryOpenDevice(out error)) return false;

            _stream!.Write(BuildPacket(temp));
            return true;
        }
        catch (Exception ex)
        {
            error = "USB write failed: " + ex.Message + " (will retry).";
            CloseDevice();
            if (TryOpenDevice(out _))
            {
                try
                {
                    _stream!.Write(BuildPacket(temp));
                    error = null;
                    return true;
                }
                catch (Exception ex2)
                {
                    error = "USB reconnect failed: " + ex2.Message;
                    CloseDevice();
                }
            }
            return false;
        }
    }

    private bool TryOpenDevice(out string? error)
    {
        error = null;
        try
        {
            CloseDevice();
            _device = DeviceList.Local.GetHidDevices(VendorId, ProductId).FirstOrDefault();
            if (_device == null)
            {
                error = $"Upsiren cooler not found (VID 0x{VendorId:X4}, PID 0x{ProductId:X4}). Check the USB header connection.";
                return false;
            }

            if (!_device.TryOpen(out var stream))
            {
                error = "Could not open the USB device. Close or uninstall the official Upsiren software.";
                _device = null;
                return false;
            }

            _stream = stream;
            _stream.ReadTimeout = 1000;
            _stream.WriteTimeout = 1000;
            return true;
        }
        catch (Exception ex)
        {
            error = "USB open error: " + ex.Message;
            CloseDevice();
            return false;
        }
    }

    private void CloseDevice()
    {
        try { _stream?.Dispose(); } catch { }
        _stream = null;
        _device = null;
    }

    private void Publish(ControllerStatus status)
    {
        try { StatusChanged?.Invoke(status); } catch { }
    }

    public static DeviceInfo GetDeviceInfo()
    {
        var dev = DeviceList.Local.GetHidDevices(VendorId, ProductId).FirstOrDefault();
        if (dev == null) return new DeviceInfo { Present = false };

        return new DeviceInfo
        {
            Present = true,
            ProductName = Safe(() => dev.GetProductName()),
            Manufacturer = Safe(() => dev.GetManufacturer()),
            MaxOutputReportLength = dev.GetMaxOutputReportLength(),
            MaxInputReportLength = dev.GetMaxInputReportLength(),
            DevicePath = dev.DevicePath
        };
    }

    private static string Safe(Func<string> f)
    {
        try { return f(); } catch { return ""; }
    }

    public void Dispose()
    {
        if (_disposed) return;
        _disposed = true;
        try { StopAsync().GetAwaiter().GetResult(); } catch { }
        _builtIn.Dispose();
    }
}

public sealed class ControllerStatus
{
    public bool IsRunning { get; set; }
    public bool DeviceConnected { get; set; }
    public int? TemperatureC { get; set; }
    public string? SensorLabel { get; set; }
    public string? Source { get; set; }
    public string Message { get; set; } = "";
    public DateTime LastUpdate { get; set; }
    public bool LastSentOk { get; set; }
}

public sealed class DeviceInfo
{
    public bool Present { get; set; }
    public string ProductName { get; set; } = "";
    public string Manufacturer { get; set; } = "";
    public int MaxOutputReportLength { get; set; }
    public int MaxInputReportLength { get; set; }
    public string DevicePath { get; set; } = "";
}
