using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using LibreHardwareMonitor.Hardware;
using Microsoft.Win32;

namespace LowSiren;

public readonly record struct TemperatureReading(int Degrees, string Label, string Source);

/// <summary>
/// Reads CPU temperature from HWiNFO64's VSB registry block (no administrator rights required).
/// </summary>
public sealed class HwinfoTemperatureSource
{
    public const string RegistryPath = @"SOFTWARE\HWiNFO64\VSB";

    private static readonly string[] PreferredLabels =
    {
        "cpu package",
        "cpu die (average)",
        "cpu (tctl/tdie)",
        "cpu die",
        "core (tctl/tdie)",
        "cpu temperature",
        "package"
    };

    private string? _index;
    private string? _label;
    private string? _lastError;

    public string? LastError => _lastError;
    public IReadOnlyList<string> Labels { get; private set; } = Array.Empty<string>();

    public TemperatureReading? Read()
    {
        _lastError = null;
        try
        {
            using var key = Registry.CurrentUser.OpenSubKey(RegistryPath, false);
            if (key == null)
            {
                Reset();
                Labels = Array.Empty<string>();
                _lastError = "HWiNFO64 is not running, or Shared Memory Support is disabled (VSB registry key not found).";
                return null;
            }

            if (_index == null)
            {
                Labels = ScanLabels(key);
                _index = FindSensorIndex(key);
                if (_index != null)
                    _label = (key.GetValue("Label" + _index) as string)?.Trim();
            }

            if (_index == null)
            {
                _lastError = "No CPU temperature sensor in HWiNFO64. Enable “CPU Package” or “CPU Die (average)” in HWiNFO Gadgets.";
                return null;
            }

            var raw = key.GetValue("ValueRaw" + _index) ?? key.GetValue("Value" + _index);
            if (raw == null)
            {
                Reset();
                _lastError = "HWiNFO64 sensor value is missing; rescanning.";
                return null;
            }

            var text = Convert.ToString(raw, CultureInfo.InvariantCulture)?.Trim() ?? string.Empty;
            var numeric = new string(text
                .TakeWhile(ch => char.IsDigit(ch) || ch is '-' or '+' or '.' or ',')
                .ToArray());

            if ((!double.TryParse(numeric, NumberStyles.Float, CultureInfo.InvariantCulture, out var value) &&
                 !double.TryParse(numeric, NumberStyles.Float, CultureInfo.CurrentCulture, out value)))
            {
                Reset();
                _lastError = "Could not parse the HWiNFO64 sensor value.";
                return null;
            }

            var temp = (int)Math.Round(value);
            if (temp < LowSirenController.MinTemp || temp > LowSirenController.MaxTemp)
            {
                _lastError = $"HWiNFO64 reading {temp} °C is outside the valid range.";
                return null;
            }

            return new TemperatureReading(temp, _label ?? "CPU", "HWiNFO64");
        }
        catch (Exception ex)
        {
            Reset();
            _lastError = "HWiNFO64 registry error: " + ex.Message;
            return null;
        }
    }

    private static IReadOnlyList<string> ScanLabels(RegistryKey key)
    {
        var labels = new List<string>();
        foreach (var name in key.GetValueNames())
        {
            if (!name.StartsWith("Label", StringComparison.OrdinalIgnoreCase)) continue;
            var label = key.GetValue(name)?.ToString()?.Trim();
            if (!string.IsNullOrWhiteSpace(label)) labels.Add(label);
        }
        return labels;
    }

    private static string? FindSensorIndex(RegistryKey key)
    {
        var candidates = new List<(string Index, int Score)>();

        foreach (var name in key.GetValueNames())
        {
            if (!name.StartsWith("Label", StringComparison.OrdinalIgnoreCase)) continue;

            var index = name.Substring("Label".Length).Trim();
            var label = key.GetValue(name)?.ToString()?.Trim() ?? string.Empty;
            var lower = label.ToLowerInvariant();

            var score = -1;
            for (var i = 0; i < PreferredLabels.Length; i++)
            {
                if (!lower.Contains(PreferredLabels[i])) continue;
                score = PreferredLabels.Length - i;
                break;
            }

            if (score < 0 && lower.Contains("cpu") &&
                (lower.Contains("temp") || lower.Contains("package") || lower.Contains("die")))
            {
                score = 1;
            }

            if (score > 0) candidates.Add((index, score));
        }

        return candidates.OrderByDescending(c => c.Score).Select(c => c.Index).FirstOrDefault();
    }

    private void Reset()
    {
        _index = null;
        _label = null;
    }
}

/// <summary>
/// Reads CPU temperature directly through LibreHardwareMonitor. Requires administrator rights.
/// </summary>
public sealed class BuiltInTemperatureSource : IDisposable
{
    private Computer? _computer;
    private IHardware? _cpu;
    private string? _lastError;

    public string? LastError => _lastError;

    public TemperatureReading? Read()
    {
        _lastError = null;

        if (!OperatingSystem.IsWindows())
        {
            _lastError = "The built-in sensor is Windows-only.";
            return null;
        }

        if (!LowSirenController.IsElevated)
        {
            _lastError = "The built-in MSR sensor requires elevation.";
            return null;
        }

        try
        {
            if (_computer == null)
            {
                _computer = new Computer
                {
                    IsCpuEnabled = true,
                    IsGpuEnabled = false,
                    IsMemoryEnabled = false,
                    IsMotherboardEnabled = false,
                    IsControllerEnabled = false,
                    IsNetworkEnabled = false,
                    IsStorageEnabled = false
                };
                _computer.Open();
            }

            _cpu ??= _computer.Hardware.FirstOrDefault(h => h.HardwareType == HardwareType.Cpu);
            if (_cpu == null)
            {
                _lastError = "The built-in sensor did not detect a CPU.";
                return null;
            }

            _cpu.Update();

            var sensors = _cpu.Sensors
                .Where(s => s.SensorType == SensorType.Temperature && s.Value is > 0 and < 120)
                .ToList();

            if (sensors.Count == 0)
            {
                _lastError = "The built-in sensor returned no CPU temperature. Windows Memory Integrity may be blocking the driver.";
                return null;
            }

            var best = sensors.FirstOrDefault(s => s.Name.Contains("CPU Package", StringComparison.OrdinalIgnoreCase))
                       ?? sensors.FirstOrDefault(s => s.Name.Contains("Core Average", StringComparison.OrdinalIgnoreCase))
                       ?? sensors.FirstOrDefault(s => s.Name.Contains("Core Max", StringComparison.OrdinalIgnoreCase))
                       ?? sensors.OrderByDescending(s => s.Value).First();

            var temp = (int)Math.Round(best.Value!.Value);
            if (temp < LowSirenController.MinTemp || temp > LowSirenController.MaxTemp)
            {
                _lastError = $"Built-in sensor reading {temp} °C is outside the valid range.";
                return null;
            }

            return new TemperatureReading(temp, best.Name, "built-in sensor");
        }
        catch (Exception ex)
        {
            _lastError = "Built-in sensor: " + ex.Message;
            Dispose();
            return null;
        }
    }

    public void Dispose()
    {
        try { _computer?.Close(); } catch { }
        _computer = null;
        _cpu = null;
    }
}
