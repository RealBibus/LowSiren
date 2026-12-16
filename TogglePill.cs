using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Media;
using Avalonia.Threading;

namespace LowSiren;

/// <summary>
/// Small custom animated toggle pill (no theme resources needed).
/// </summary>
public sealed class TogglePill : Control
{
    private static readonly Color OffTrack = Color.Parse("#33FFFFFF");
    private static readonly Color OnTrack = Color.Parse("#6EE7B7");
    private static readonly Color Knob = Color.Parse("#F4F7FB");

    public static readonly StyledProperty<bool> IsCheckedProperty =
        AvaloniaProperty.Register<TogglePill, bool>(nameof(IsChecked));

    private double _knob; // 0 = off, 1 = on
    private double _target;
    private DispatcherTimer? _timer;

    static TogglePill()
    {
        AffectsRender<TogglePill>(IsCheckedProperty);
    }

    public bool IsChecked
    {
        get => GetValue(IsCheckedProperty);
        set => SetValue(IsCheckedProperty, value);
    }

    protected override void OnPropertyChanged(AvaloniaPropertyChangedEventArgs change)
    {
        base.OnPropertyChanged(change);
        if (change.Property == IsCheckedProperty)
        {
            _target = IsChecked ? 1.0 : 0.0;
            if (_timer == null)
            {
                _timer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(16) };
                _timer.Tick += OnTick;
                _knob = _target;
                InvalidateVisual();
                return;
            }
            if (!_timer.IsEnabled) _timer.Start();
        }
    }

    private void OnTick(object? sender, EventArgs e)
    {
        var diff = _target - _knob;
        if (Math.Abs(diff) < 0.01)
        {
            _knob = _target;
            _timer?.Stop();
        }
        else
        {
            _knob += diff * 0.24;
        }
        InvalidateVisual();
    }

    public override void Render(DrawingContext context)
    {
        var w = Bounds.Width;
        var h = Bounds.Height;
        if (w <= 0 || h <= 0) return;

        var t = Math.Clamp(_knob, 0.0, 1.0);
        var trackColor = Color.FromArgb(
            255,
            (byte)Math.Round(OffTrack.R + (OnTrack.R - OffTrack.R) * t),
            (byte)Math.Round(OffTrack.G + (OnTrack.G - OffTrack.G) * t),
            (byte)Math.Round(OffTrack.B + (OnTrack.B - OffTrack.B) * t));

        var trackBrush = new SolidColorBrush(trackColor);
        context.DrawRectangle(trackBrush, null, new Rect(0, 0, w, h), h / 2, h / 2);

        var pad = 3.0;
        var radius = (h - pad * 2) / 2;
        var left = pad + radius;
        var right = w - pad - radius;
        var cx = left + (right - left) * t;

        context.DrawEllipse(new SolidColorBrush(Knob), null, new Point(cx, h / 2), radius, radius);
    }
}
