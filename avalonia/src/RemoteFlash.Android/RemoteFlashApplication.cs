using Android.App;
using Android.Runtime;
using Avalonia;
using Avalonia.Android;
using RemoteFlash.App;
using App = RemoteFlash.App.App;

namespace RemoteFlash.Android;

// Avalonia 12 moved app initialization from the activity to an Application
// subclass. The video host factory must be registered before the first
// activity creates its view tree.
[Application]
public class RemoteFlashApplication : AvaloniaAndroidApplication<App>
{
    protected RemoteFlashApplication(nint javaReference, JniHandleOwnership transfer)
        : base(javaReference, transfer)
    {
    }

    protected override AppBuilder CustomizeAppBuilder(AppBuilder builder)
    {
        VideoHostFactory.Create = session => new AndroidVideoHost(session);
        return base.CustomizeAppBuilder(builder);
    }
}
