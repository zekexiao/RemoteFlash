using System.Text.Json;
using RemoteFlash.App;
using RemoteFlash.App.Services;
using RemoteFlash.App.ViewModels;
using Xunit;

namespace RemoteFlash.App.Tests;

public sealed class SessionQualityTests
{
    [Theory]
    [InlineData(0, 2, 30, -1, 0)]    // DataSaver
    [InlineData(1, 8, 60, -1, -1)]   // Balanced
    [InlineData(2, 0, 0, -1, -1)]    // Original
    [InlineData(3, 8, 60, -1, 1)]    // HighQuality (4:4:4)
    [InlineData(4, 8, 60, -1, 2)]    // Fastest (Gray)
    public void PresetsResolveToExpectedMediaConfig(int index, int bitrate, int fps, int codec, int chroma)
    {
        var resolved = SessionQuality.Resolve(index, customBitrateMbps: 42, customFps: 144, customCodec: 1, customChroma: 1);
        Assert.Equal(new MediaQualityConfig(bitrate, fps, codec, chroma), resolved);
    }

    [Fact]
    public void CustomProfileResolvesIndividualSettingsAndClampsOutOfRangeValues()
    {
        var custom = SessionQuality.Resolve(SessionQuality.CustomIndex, customBitrateMbps: 25, customFps: 120,
            customCodec: 1, customChroma: 1);
        Assert.Equal(new MediaQualityConfig(25, 120, 1, 1), custom);

        var clamped = SessionQuality.Resolve(99, customBitrateMbps: 999, customFps: 118, customCodec: 9, customChroma: 9);
        Assert.Equal(new MediaQualityConfig(SessionQuality.MaxCustomBitrateMbps, 120, -1, -1), clamped);

        var auto = SessionQuality.Resolve(SessionQuality.CustomIndex, customBitrateMbps: -5, customFps: 0,
            customCodec: -1, customChroma: -1);
        Assert.Equal(new MediaQualityConfig(0, 0, -1, -1), auto);
    }

    [Fact]
    public void CustomQualityAndHudSettingsDefaultAndRoundTrip()
    {
        var context = ControlSettingsJsonContext.Default.ControlSettings;
        var defaults = JsonSerializer.Deserialize("{}", context)!;
        Assert.Equal(1, defaults.DefaultQuality);
        Assert.Equal(12, defaults.CustomBitrateMbps);
        Assert.Equal(60, defaults.CustomFps);
        Assert.Equal(-1, defaults.CustomCodec);
        Assert.Equal(-1, defaults.CustomChroma);
        Assert.True(defaults.ShowSessionHud);

        var custom = new ControlSettings
        {
            DefaultQuality = SessionQuality.CustomIndex,
            CustomBitrateMbps = 35,
            CustomFps = 144,
            CustomCodec = 0,
            CustomChroma = 1,
            ShowSessionHud = false,
        };
        var json = JsonSerializer.Serialize(custom, context);
        var loaded = JsonSerializer.Deserialize(json, context)!;
        Assert.Equal(SessionQuality.CustomIndex, loaded.DefaultQuality);
        Assert.Equal(35, loaded.CustomBitrateMbps);
        Assert.Equal(144, loaded.CustomFps);
        Assert.Equal(0, loaded.CustomCodec);
        Assert.Equal(1, loaded.CustomChroma);
        Assert.False(loaded.ShowSessionHud);
    }

    [Fact]
    public void HudShowsActionFeedbackWhileConnectedButHidesDefaultConnectedText()
    {
        var connected = SessionHudState.Empty with
        {
            StatusText = Strings.Connected,
            Phase = ConnectionPhase.Connected,
            Connected = true,
        };
        Assert.False(connected.ShowStatusText);

        var feedback = connected with { StatusText = Strings.NoTextOnTheLocalClipboard };
        Assert.True(feedback.ShowStatusText);
    }
}
