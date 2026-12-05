using Avalonia;
using Avalonia.Controls;
using Avalonia.Media;

namespace RemoteFlash.App.Controls;

// Draws the remote pointer over the video. Cursor position is normalized over
// the decoded picture, so the overlay recomputes the same letterbox rect the
// input mapper uses. Shapes are a small vocabulary from the wire protocol;
// unknown cursors fall back to the arrow.
public sealed class CursorOverlay : Control
{
    private static readonly IBrush Fill = Brushes.White;
    private static readonly IPen Outline = new Pen(Brushes.Black, 1.4);
    private static readonly IPen Accent = new Pen(Brushes.White, 2.0);
    private double _x = 0.5;
    private double _y = 0.5;
    private bool _visible;
    private int _shape;
    private int _videoWidth;
    private int _videoHeight;

    public void Update(double x, double y, bool visible, int shape, int videoWidth, int videoHeight)
    {
        _x = x;
        _y = y;
        _visible = visible;
        _shape = shape;
        _videoWidth = videoWidth;
        _videoHeight = videoHeight;
        InvalidateVisual();
    }

    public override void Render(DrawingContext context)
    {
        base.Render(context);
        if (!_visible || Bounds.Width <= 0 || Bounds.Height <= 0)
            return;

        var ratio = _videoWidth > 0 && _videoHeight > 0
            ? (double)_videoWidth / _videoHeight
            : Bounds.Width / Math.Max(1, Bounds.Height);
        var pictureWidth = Bounds.Width;
        var pictureHeight = pictureWidth / ratio;
        if (pictureHeight > Bounds.Height)
        {
            pictureHeight = Bounds.Height;
            pictureWidth = pictureHeight * ratio;
        }

        var x = (Bounds.Width - pictureWidth) / 2 + _x * pictureWidth;
        var y = (Bounds.Height - pictureHeight) / 2 + _y * pictureHeight;

        using (context.PushTransform(Matrix.CreateTranslation(x, y)))
            DrawShape(context, _shape switch
            {
                >= 0 and <= 13 => _shape,
                _ => 0,
            });
    }

    private static void DrawShape(DrawingContext context, int shape)
    {
        switch (shape)
        {
        case 1: // IBeam
            context.DrawLine(Accent, new Point(0, -9), new Point(0, 9));
            context.DrawLine(Accent, new Point(-4, -9), new Point(4, -9));
            context.DrawLine(Accent, new Point(-4, 9), new Point(4, 9));
            break;
        case 2: // Wait
            context.DrawEllipse(null, Accent, new Point(0, 0), 7, 7);
            context.DrawLine(Accent, new Point(0, 0), new Point(0, -4));
            context.DrawLine(Accent, new Point(0, 0), new Point(3, 1));
            break;
        case 3: // Cross
            context.DrawLine(Accent, new Point(-8, 0), new Point(8, 0));
            context.DrawLine(Accent, new Point(0, -8), new Point(0, 8));
            break;
        case 4: // Hand
            DrawArrow(context, 1.0);
            context.DrawLine(Accent, new Point(12, 2), new Point(12, 8));
            context.DrawLine(Accent, new Point(15, 2), new Point(15, 8));
            context.DrawLine(Accent, new Point(18, 3), new Point(18, 8));
            break;
        case 5: // No
            context.DrawEllipse(null, Accent, new Point(0, 0), 8, 8);
            context.DrawLine(Accent, new Point(-6, 6), new Point(6, -6));
            break;
        case 6: // SizeAll
            context.DrawLine(Accent, new Point(-9, 0), new Point(9, 0));
            context.DrawLine(Accent, new Point(0, -9), new Point(0, 9));
            DrawArrowHead(context, new Point(9, 0), 0);
            DrawArrowHead(context, new Point(-9, 0), Math.PI);
            DrawArrowHead(context, new Point(0, 9), Math.PI / 2);
            DrawArrowHead(context, new Point(0, -9), -Math.PI / 2);
            break;
        case 7: // SizeNS
            context.DrawLine(Accent, new Point(0, -10), new Point(0, 10));
            DrawArrowHead(context, new Point(0, 10), Math.PI / 2);
            DrawArrowHead(context, new Point(0, -10), -Math.PI / 2);
            break;
        case 8: // SizeWE
            context.DrawLine(Accent, new Point(-10, 0), new Point(10, 0));
            DrawArrowHead(context, new Point(10, 0), 0);
            DrawArrowHead(context, new Point(-10, 0), Math.PI);
            break;
        case 9: // SizeNWSE
            context.DrawLine(Accent, new Point(-8, -8), new Point(8, 8));
            DrawArrowHead(context, new Point(8, 8), Math.PI / 4);
            DrawArrowHead(context, new Point(-8, -8), Math.PI + Math.PI / 4);
            break;
        case 10: // SizeNESW
            context.DrawLine(Accent, new Point(8, -8), new Point(-8, 8));
            DrawArrowHead(context, new Point(-8, 8), Math.PI - Math.PI / 4);
            DrawArrowHead(context, new Point(8, -8), -Math.PI / 4);
            break;
        case 11: // AppStarting
            DrawArrow(context, 1.0);
            context.DrawEllipse(null, Accent, new Point(14, -8), 4, 4);
            break;
        case 12: // Help
            DrawArrow(context, 1.0);
            context.DrawEllipse(null, Accent, new Point(14, -8), 4, 4);
            context.DrawLine(Accent, new Point(12, -10), new Point(16, -6));
            break;
        case 13: // UpArrow
            DrawArrowHead(context, new Point(0, -10), -Math.PI / 2);
            context.DrawLine(Accent, new Point(0, -10), new Point(0, 8));
            break;
        default:
            DrawArrow(context, 1.0);
            break;
        }
    }

    private static void DrawArrow(DrawingContext context, double scale)
    {
        var geometry = new StreamGeometry();
        using (var path = geometry.Open())
        {
            path.BeginFigure(new Point(0, 0), true);
            path.LineTo(new Point(0, 17 * scale));
            path.LineTo(new Point(4.5 * scale, 12.5 * scale));
            path.LineTo(new Point(7.5 * scale, 19 * scale));
            path.LineTo(new Point(10 * scale, 17.7 * scale));
            path.LineTo(new Point(7.2 * scale, 11.5 * scale));
            path.LineTo(new Point(13 * scale, 11.5 * scale));
            path.EndFigure(true);
        }

        context.DrawGeometry(Fill, Outline, geometry);
    }

    private static void DrawArrowHead(DrawingContext context, Point tip, double angle)
    {
        const double size = 4;
        var left = new Point(
            tip.X - Math.Cos(angle - 0.5) * size,
            tip.Y - Math.Sin(angle - 0.5) * size);
        var right = new Point(
            tip.X - Math.Cos(angle + 0.5) * size,
            tip.Y - Math.Sin(angle + 0.5) * size);
        context.DrawLine(Accent, tip, left);
        context.DrawLine(Accent, tip, right);
    }
}
