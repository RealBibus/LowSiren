using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Media;

namespace LowSiren;

/// <summary>
/// Temperature ring whose arc length and color follow the temperature smoothly.
/// </summary>
public sealed class TempRing : Control
{
    private static readonly Color Mint = Color.Parse("#6EE7B7");
    private static readonly Color Warm = Color.Parse("#F2D38A");
    private static readonly Color Hot = Color.Parse("#FFB86B");
    private static readonly Color Critical = Color.Parse("#FF7A7A");

    public static readonly StyledProperty<double?> TemperatureProperty =
        AvaloniaProperty.Register<TempRing, double?>(nameof(Temperature));

    public static readonly StyledProperty<double> DimProperty =
        AvaloniaProperty.Register<TempRing, double>(nameof(Dim), 1.0);

    static TempRing()
    {
        AffectsRender<TempRing>(TemperatureProperty, DimProperty);
    }

    public double? Temperature
    {
        get => GetValue(TemperatureProperty);
        set => SetValue(TemperatureProperty, value);
    }

    /// <summary>1.0 = bright (data sent), lower values dim the ring.</summary>
    public double Dim
    {
        get => GetValue(DimProperty);
        set => SetValue(DimProperty, value);
    }

    public override void Render(DrawingContext context)
    {
        var size = Math.Min(Bounds.Width, Bounds.Height);
        if (size <= 0) return;

        var center = new Point(Bounds.Width / 2, Bounds.Height / 2);
        var thickness = Math.Max(8, size * 0.052);
        var radius = size / 2 - thickness - 6;
        if (radius <= 0) return;

        var track = new Pen(new SolidColorBrush(Color.Parse("#33FFFFFF")), thickness, lineCap: PenLineCap.Round);
        context.DrawEllipse(null, track, center, radius, radius);

        if (Temperature is not double temp)
            return;

        var fraction = Math.Clamp(temp / LowSirenController.MaxTemp, 0.02, 1.0);
        var dim = Math.Clamp(Dim, 0.0, 1.0);
        var baseColor = ColorForTemperature(temp);
        var alpha = (byte)Math.Clamp(Math.Round(255 * dim), 0, 255);
        var color = Color.FromArgb(alpha, baseColor.R, baseColor.G, baseColor.B);

        var sweep = fraction * Math.PI * 2;
        var start = new Point(center.X, center.Y - radius);

        if (sweep >= Math.PI * 2 - 0.001)
        {
            var fullPen = new Pen(new SolidColorBrush(color), thickness, lineCap: PenLineCap.Round);
            context.DrawEllipse(null, fullPen, center, radius, radius);
            return;
        }

        var end = new Point(
            center.X + radius * Math.Sin(sweep),
            center.Y - radius * Math.Cos(sweep));

        var geometry = new StreamGeometry();
        using (var ctx = geometry.Open())
        {
            ctx.BeginFigure(start, false);
            ctx.ArcTo(end, new Size(radius, radius), 0, sweep > Math.PI, SweepDirection.Clockwise);
        }

        var glowAlpha = (byte)Math.Clamp(Math.Round(55 * dim), 0, 255);
        var glowColor = Color.FromArgb(glowAlpha, baseColor.R, baseColor.G, baseColor.B);
        var glowPen = new Pen(new SolidColorBrush(glowColor), thickness * 2.3, lineCap: PenLineCap.Round);
        context.DrawGeometry(null, glowPen, geometry);

        var pen = new Pen(new SolidColorBrush(color), thickness, lineCap: PenLineCap.Round);
        context.DrawGeometry(null, pen, geometry);
    }

    public static Color ColorForTemperature(double temp)
    {
        if (temp <= 40) return Mint;
        if (temp <= 65) return Lerp(Mint, Warm, (temp - 40) / 25.0);
        if (temp <= 82) return Lerp(Warm, Hot, (temp - 65) / 17.0);
        if (temp <= 95) return Lerp(Hot, Critical, (temp - 82) / 13.0);
        return Critical;
    }

    private static Color Lerp(Color a, Color b, double t)
    {
        t = Math.Clamp(t, 0.0, 1.0);
        return Color.FromArgb(
            255,
            (byte)Math.Round(a.R + (b.R - a.R) * t),
            (byte)Math.Round(a.G + (b.G - a.G) * t),
            (byte)Math.Round(a.B + (b.B - a.B) * t));
    }
}
