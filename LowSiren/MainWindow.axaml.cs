using System;
using System.Collections.Generic;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Input;
using Avalonia.Media;
using Avalonia.Media.Transformation;
using Avalonia.Platform;
using Avalonia.Threading;
using Microsoft.Win32;

namespace LowSiren;

public partial class MainWindow : Window
{
    private static readonly Color MutedColor = Color.Parse("#9A9AA2");

    private readonly LowSirenController _controller = new();
    private readonly IpcServer _ipc = new();
    private readonly SolidColorBrush _tempBrush = new(MutedColor);
    private readonly SolidColorBrush _statusBrush = new(Color.Parse("#8A93A3"));
    private readonly Dictionary<TextBlock, int> _textAnimGen = new();

    private TrayIcon? _tray;
    private bool _exiting;
    private bool _startupHandled;
    private int _visibilityVersion;

    // Smooth temperature / color animation state
    private DispatcherTimer? _animTimer;
    private double? _targetTemp;
    private double _shownTemp;
    private bool _hasShownTemp;
    private double _targetDim = 1.0;
    private double _shownDim = 1.0;
    private bool _dimInitialized;
    private int _lastDisplayedTemp = int.MinValue;
    private int? _minTemp;
    private int? _maxTemp;
    private string? _lastTrayTip;

    public MainWindow()
    {
        InitializeComponent();

        TempValue.Foreground = _tempBrush;
        TempUnit.Foreground = _tempBrush;
        StatusDot.Fill = _statusBrush;

        Card.Opacity = 0;
        Card.RenderTransform = TransformOperations.Parse("scale(0.94)");

        LoadCpuName();
        AutostartToggle.IsChecked = ScheduledTask.IsInstalled();

        _controller.StatusChanged += OnStatusChanged;
        CreateTrayIcon();

        _ipc.ShowRequested += () => Dispatcher.UIThread.Post(ShowFromTray);
        _ipc.Start();

        _controller.Start();

        PointerPressed += (_, e) =>
        {
            if (e.GetCurrentPoint(this).Properties.IsLeftButtonPressed)
                BeginMoveDrag(e);
        };

        Opened += OnOpened;
        Closing += OnClosing;
        Closed += OnClosed;
    }

    private void LoadCpuName()
    {
        try
        {
            using var key = Registry.LocalMachine.OpenSubKey(
                @"HARDWARE\DESCRIPTION\System\CentralProcessor\0");
            var name = (key?.GetValue("ProcessorNameString") as string)?.Trim();
            if (!string.IsNullOrWhiteSpace(name))
                CpuNameText.Text = name;
        }
        catch
        {
            // CPU name is optional information.
        }
    }

    private void OnOpened(object? sender, EventArgs e)
    {
        if (_startupHandled)
        {
            PlayShowAnimation();
            return;
        }
        _startupHandled = true;

        var handle = TryGetPlatformHandle()?.Handle ?? IntPtr.Zero;
        WindowEffects.ApplyRoundedCorners(handle);

        var args = Environment.GetCommandLineArgs();
        if (args.Any(a => string.Equals(a, "--minimized", StringComparison.OrdinalIgnoreCase) ||
                          string.Equals(a, "--hidden", StringComparison.OrdinalIgnoreCase)))
        {
            Card.Opacity = 0;
            Hide();
            return;
        }

        PlayShowAnimation();
    }

    private void OnClosing(object? sender, WindowClosingEventArgs e)
    {
        if (_exiting) return;

        e.Cancel = true;
        HideToTray();
    }

    private void OnClosed(object? sender, EventArgs e)
    {
        _controller.StatusChanged -= OnStatusChanged;
        _animTimer?.Stop();
        _controller.Dispose();
        _ipc.Dispose();
        _tray?.Dispose();
        _tray = null;
    }

    private void CreateTrayIcon()
    {
        try
        {
            _tray = new TrayIcon
            {
                Icon = new WindowIcon(AssetLoader.Open(new Uri("avares://LowSiren/Assets/icon.png"))),
                ToolTipText = "LowSiren",
                IsVisible = true
            };

            var menu = new NativeMenu();

            var open = new NativeMenuItem("Open LowSiren");
            open.Click += (_, __) => ShowFromTray();

            var exit = new NativeMenuItem("Exit");
            exit.Click += (_, __) => ExitApplication();

            menu.Items.Add(open);
            menu.Items.Add(exit);
            _tray.Menu = menu;
            _tray.Clicked += (_, __) => ShowFromTray();
        }
        catch
        {
            // Tray unavailable: the window still works normally.
        }
    }

    private void ShowFromTray()
    {
        ++_visibilityVersion;

        Card.Opacity = 0;
        Card.RenderTransform = TransformOperations.Parse("scale(0.94)");

        Show();
        WindowState = WindowState.Normal;
        Activate();

        PlayShowAnimation();
    }

    private void PlayShowAnimation()
    {
        var version = _visibilityVersion;
        Dispatcher.UIThread.Post(() =>
        {
            if (version != _visibilityVersion && !IsVisible) return;
            Card.Opacity = 1;
            Card.RenderTransform = TransformOperations.Parse("scale(1)");
        }, DispatcherPriority.Render);
    }

    private void HideToTray()
    {
        var version = ++_visibilityVersion;
        Card.Opacity = 0;
        Card.RenderTransform = TransformOperations.Parse("scale(0.96)");

        DispatcherTimer.RunOnce(() =>
        {
            if (version == _visibilityVersion)
            {
                Hide();
                DispatcherTimer.RunOnce(WindowEffects.TrimWorkingSet, TimeSpan.FromSeconds(2));
            }
        }, TimeSpan.FromMilliseconds(140));
    }

    private void ExitApplication()
    {
        if (_exiting) return;
        _exiting = true;

        try { _controller.Dispose(); } catch { }
        _tray?.Dispose();
        _tray = null;

        if (Application.Current?.ApplicationLifetime is IClassicDesktopStyleApplicationLifetime desktop)
            desktop.Shutdown();
        else
            Close();
    }

    private void OnAutostartTogglePressed(object? sender, PointerPressedEventArgs e)
    {
        e.Handled = true;

        var wanted = !AutostartToggle.IsChecked;
        AutostartToggle.IsChecked = wanted;

        var ok = wanted ? ScheduledTask.Install() : ScheduledTask.Delete();
        if (!ok)
            AutostartToggle.IsChecked = ScheduledTask.IsInstalled();
    }

    private void OnStatusChanged(ControllerStatus status)
        => Dispatcher.UIThread.Post(() => ApplyStatus(status));

    private void ApplyStatus(ControllerStatus status)
    {
        var hasTemp = status.TemperatureC is int temp;

        if (hasTemp)
        {
            var value = status.TemperatureC!.Value;
            if (_minTemp == null || value < _minTemp) _minTemp = value;
            if (_maxTemp == null || value > _maxTemp) _maxTemp = value;

            _targetTemp = value;
            if (!_hasShownTemp)
            {
                _shownTemp = value;
                _hasShownTemp = true;
                _lastDisplayedTemp = int.MinValue;
            }
            UpdateDisplayedTemp();
        }
        else
        {
            _targetTemp = null;
            _hasShownTemp = false;
            _lastDisplayedTemp = int.MinValue;
            Ring.Temperature = null;
            TempValue.Text = "—";
            _tempBrush.Color = MutedColor;
        }

        _targetDim = status.LastSentOk ? 1.0 : 0.45;
        if (!_dimInitialized)
        {
            _dimInitialized = true;
            _shownDim = _targetDim;
            Ring.Dim = _shownDim;
            if (hasTemp) UpdateDisplayedColor();
        }

        var needsTempAnim = hasTemp && Math.Abs((_targetTemp ?? _shownTemp) - _shownTemp) > 0.08;
        var needsDimAnim = Math.Abs(_targetDim - _shownDim) > 0.01;
        if (needsTempAnim || needsDimAnim)
            EnsureAnimator();

        ApplyStatusTexts(status, hasTemp);

        var tip = hasTemp ? $"LowSiren · {status.TemperatureC} °C" : "LowSiren";
        if (!string.Equals(tip, _lastTrayTip, StringComparison.Ordinal))
        {
            _lastTrayTip = tip;
            if (_tray != null) _tray.ToolTipText = tip;
        }
    }

    private void ApplyStatusTexts(ControllerStatus status, bool hasTemp)
    {
        string statusText;
        Color dotColor;
        if (hasTemp && status.LastSentOk)
        {
            statusText = "Отправлено на кулер";
            dotColor = Color.Parse("#6EE7B7");
        }
        else if (hasTemp)
        {
            statusText = "Кулер не отвечает";
            dotColor = Color.Parse("#FFB86B");
        }
        else
        {
            statusText = "Нет датчика температуры";
            dotColor = Color.Parse("#8A93A3");
        }

        AnimateText(StatusText, statusText);
        _statusBrush.Color = dotColor;

        AnimateText(SensorText, string.IsNullOrWhiteSpace(status.SensorLabel) ? "—" : status.SensorLabel!);
        AnimateText(SourceText, FormatSource(status.Source));

        if (_minTemp.HasValue && _maxTemp.HasValue)
            AnimateText(RangeText, $"{_minTemp}° / {_maxTemp}°");

        UpdatedText.Text = status.LastUpdate == default
            ? "—"
            : status.LastUpdate.ToString("HH:mm:ss");
    }

    private static string FormatSource(string? source)
    {
        return source switch
        {
            null or "" => "—",
            "built-in sensor" => "встроенный датчик",
            "HWiNFO64" => "HWiNFO64",
            _ => source
        };
    }

    private void AnimateText(TextBlock block, string text)
    {
        if (block.Text == text) return;

        if (!IsVisible)
        {
            block.Text = text;
            block.Opacity = 1;
            return;
        }

        var gen = _textAnimGen.TryGetValue(block, out var current) ? current + 1 : 1;
        _textAnimGen[block] = gen;
        block.Opacity = 0;

        DispatcherTimer.RunOnce(() =>
        {
            if (_textAnimGen.TryGetValue(block, out var latest) && latest == gen)
            {
                block.Text = text;
                block.Opacity = 1;
            }
        }, TimeSpan.FromMilliseconds(150));
    }

    private void EnsureAnimator()
    {
        if (_animTimer == null)
        {
            _animTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(33) };
            _animTimer.Tick += OnAnimTick;
        }
        if (!_animTimer.IsEnabled)
            _animTimer.Start();
    }

    private void OnAnimTick(object? sender, EventArgs e)
    {
        var active = false;

        if (_targetTemp is double target && _hasShownTemp)
        {
            var diff = target - _shownTemp;
            if (Math.Abs(diff) < 0.06)
            {
                _shownTemp = target;
            }
            else
            {
                _shownTemp += diff * 0.16;
                active = true;
            }
            UpdateDisplayedTemp();
        }

        var dimDiff = _targetDim - _shownDim;
        if (Math.Abs(dimDiff) < 0.005)
        {
            _shownDim = _targetDim;
        }
        else
        {
            _shownDim += dimDiff * 0.2;
            active = true;
        }
        Ring.Dim = _shownDim;

        if (!active)
            _animTimer?.Stop();
    }

    private void UpdateDisplayedTemp()
    {
        var rounded = (int)Math.Round(_shownTemp);
        if (rounded != _lastDisplayedTemp)
        {
            _lastDisplayedTemp = rounded;
            TempValue.Text = rounded.ToString();
        }

        Ring.Temperature = _shownTemp;
        UpdateDisplayedColor();
    }

    private void UpdateDisplayedColor()
    {
        if (!_hasShownTemp) return;

        var baseColor = TempRing.ColorForTemperature(_shownTemp);
        var alpha = (byte)Math.Clamp(Math.Round(255 * (0.55 + 0.45 * _shownDim)), 0, 255);
        _tempBrush.Color = Color.FromArgb(alpha, baseColor.R, baseColor.G, baseColor.B);
    }
}
