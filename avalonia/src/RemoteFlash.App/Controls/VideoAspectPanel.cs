using Avalonia;
using Avalonia.Controls;

namespace RemoteFlash.App.Controls;

// Keeps the native video surface at the decoded picture's aspect ratio instead
// of stretching it across the whole session page. The remaining area is the
// letterbox the pointer mapping already assumes.
public sealed class VideoAspectPanel : Decorator
{
    public static readonly StyledProperty<double> AspectRatioProperty =
        AvaloniaProperty.Register<VideoAspectPanel, double>(nameof(AspectRatio), 16.0 / 9.0);

    static VideoAspectPanel()
    {
        AffectsMeasure<VideoAspectPanel>(AspectRatioProperty);
    }

    public double AspectRatio
    {
        get => GetValue(AspectRatioProperty);
        set => SetValue(AspectRatioProperty, value);
    }

    protected override Size MeasureOverride(Size availableSize)
    {
        Child?.Measure(availableSize);
        // Fill the viewport; ArrangeOverride centers the picture inside it.
        return new Size(
            double.IsInfinity(availableSize.Width) ? Child?.DesiredSize.Width ?? 0 : availableSize.Width,
            double.IsInfinity(availableSize.Height) ? Child?.DesiredSize.Height ?? 0 : availableSize.Height);
    }

    protected override Size ArrangeOverride(Size finalSize)
    {
        if (Child is not { } child)
            return finalSize;

        var ratio = double.IsFinite(AspectRatio) && AspectRatio > 0 ? AspectRatio : 16.0 / 9.0;
        var width = finalSize.Width;
        var height = finalSize.Height;
        var pictureWidth = width;
        var pictureHeight = pictureWidth / ratio;
        if (pictureHeight > height)
        {
            pictureHeight = height;
            pictureWidth = pictureHeight * ratio;
        }

        child.Arrange(new Rect(
            (width - pictureWidth) / 2,
            (height - pictureHeight) / 2,
            Math.Max(0, pictureWidth),
            Math.Max(0, pictureHeight)));
        return finalSize;
    }
}
