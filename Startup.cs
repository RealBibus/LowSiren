using System;
using System.Diagnostics;
using System.IO;
using System.Net;
using System.Net.Sockets;
using System.Security.Principal;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using Microsoft.Win32;

namespace LowSiren;

internal static class LegacyCleanup
{
    public static void RemoveRunEntries()
    {
        try
        {
            using var key = Registry.CurrentUser.OpenSubKey(
                @"Software\Microsoft\Windows\CurrentVersion\Run", true);
            key?.DeleteValue("LowSiren", false);
            key?.DeleteValue("UpsirenControl", false);
        }
        catch
        {
            // Best effort.
        }
    }
}

internal static class Elevation
{
    public static bool IsElevated { get; } = Check();

    private static bool Check()
    {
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
}

/// <summary>
/// Creates a Task Scheduler entry that starts LowSiren elevated at sign-in,
/// so the built-in CPU sensor works without a UAC prompt on every launch.
/// </summary>
internal static class ScheduledTask
{
    public const string TaskName = "LowSiren";

    public static bool IsInstalled() => Run("/query /tn \"" + TaskName + "\"", 4000);

    public static bool TryRun() => Run("/run /tn \"" + TaskName + "\"", 4000);

    public static bool Install()
    {
        var exe = Environment.ProcessPath;
        if (string.IsNullOrWhiteSpace(exe) || !File.Exists(exe)) return false;

        var args = "/create /tn \"" + TaskName + "\" /tr \"\\\"" + exe +
                   "\\\" --minimized\" /sc onlogon /rl highest /f";
        return Run(args, 10000);
    }

    public static bool Delete() => Run("/delete /tn \"" + TaskName + "\" /f", 6000);

    private static bool Run(string arguments, int timeoutMs)
    {
        try
        {
            var psi = new ProcessStartInfo("schtasks.exe", arguments)
            {
                CreateNoWindow = true,
                UseShellExecute = false,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                WindowStyle = ProcessWindowStyle.Hidden
            };

            using var process = Process.Start(psi);
            if (process == null) return false;

            if (!process.WaitForExit(timeoutMs))
            {
                try { process.Kill(true); } catch { }
                return false;
            }
            return process.ExitCode == 0;
        }
        catch
        {
            return false;
        }
    }

    public static bool RelaunchElevated(bool minimized)
    {
        try
        {
            var exe = Environment.ProcessPath;
            if (string.IsNullOrWhiteSpace(exe) || !File.Exists(exe)) return false;

            var psi = new ProcessStartInfo(exe)
            {
                UseShellExecute = true,
                Verb = "runas",
                Arguments = minimized ? "--setup-task --minimized" : "--setup-task"
            };
            Process.Start(psi);
            return true;
        }
        catch
        {
            // User cancelled the UAC prompt.
            return false;
        }
    }
}

/// <summary>
/// Loopback IPC: lets a normal (non-elevated) launch show the already running elevated instance.
/// </summary>
internal sealed class IpcServer : IDisposable
{
    public const int Port = 49731;

    private readonly TcpListener _listener = new(IPAddress.Loopback, Port);
    private readonly CancellationTokenSource _cts = new();

    public event Action? ShowRequested;

    public void Start()
    {
        try
        {
            _listener.Start();
            _ = Task.Run(AcceptLoop);
        }
        catch
        {
            // Port busy or unavailable; the app still works.
        }
    }

    private async Task AcceptLoop()
    {
        while (!_cts.IsCancellationRequested)
        {
            try
            {
                using var client = await _listener.AcceptTcpClientAsync(_cts.Token).ConfigureAwait(false);
                using var reader = new StreamReader(client.GetStream(), Encoding.UTF8);
                var line = await reader.ReadLineAsync().ConfigureAwait(false);
                if (string.Equals(line, "SHOW", StringComparison.Ordinal))
                    ShowRequested?.Invoke();
            }
            catch (OperationCanceledException)
            {
                break;
            }
            catch
            {
                // Ignore malformed client connections.
            }
        }
    }

    public void Dispose()
    {
        try { _cts.Cancel(); } catch { }
        try { _listener.Stop(); } catch { }
        _cts.Dispose();
    }
}

internal static class IpcClient
{
    public static bool TryShowExisting(int waitMs = 0)
    {
        var deadline = Environment.TickCount64 + Math.Max(0, waitMs);
        do
        {
            if (TrySendOnce()) return true;
            if (waitMs <= 0) break;
            Thread.Sleep(150);
        }
        while (Environment.TickCount64 < deadline);
        return false;
    }

    private static bool TrySendOnce()
    {
        try
        {
            using var client = new TcpClient();
            var connect = client.ConnectAsync(IPAddress.Loopback, IpcServer.Port);
            if (!connect.Wait(350)) return false;

            using var stream = client.GetStream();
            var bytes = Encoding.UTF8.GetBytes("SHOW\n");
            stream.Write(bytes, 0, bytes.Length);
            stream.Flush();
            return true;
        }
        catch
        {
            return false;
        }
    }
}
