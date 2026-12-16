using System;
using System.Linq;
using Avalonia;

namespace LowSiren;

internal sealed class Program
{
    [STAThread]
    public static void Main(string[] args)
    {
        LegacyCleanup.RemoveRunEntries();

        var isSetup = args.Any(a => string.Equals(a, "--setup-task", StringComparison.OrdinalIgnoreCase));
        var startMinimized = args.Any(a => string.Equals(a, "--minimized", StringComparison.OrdinalIgnoreCase) ||
                                           string.Equals(a, "--hidden", StringComparison.OrdinalIgnoreCase));

        // Already running (usually the elevated instance from the logon task): just show it.
        if (IpcClient.TryShowExisting())
            return;

        if (!Elevation.IsElevated && !isSetup)
        {
            // If the scheduled task already exists, try to start it without UAC.
            if (ScheduledTask.IsInstalled() && ScheduledTask.TryRun() && IpcClient.TryShowExisting(4000))
                return;

            // One-time UAC prompt: install the elevated logon task and start elevated from now on.
            if (ScheduledTask.RelaunchElevated(startMinimized))
                return;
        }
        else if (isSetup && Elevation.IsElevated)
        {
            ScheduledTask.Install();
        }

        BuildAvaloniaApp().StartWithClassicDesktopLifetime(args);
    }

    public static AppBuilder BuildAvaloniaApp()
        => AppBuilder.Configure<App>()
            .UsePlatformDetect()
            .WithInterFont()
            .LogToTrace();
}
