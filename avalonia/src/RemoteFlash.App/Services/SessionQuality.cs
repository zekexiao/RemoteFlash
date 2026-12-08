namespace RemoteFlash.App.Services;

public readonly record struct MediaQualityConfig(int BitrateMbps, int Fps, int Codec, int Chroma);

// Client-side media quality presets plus a custom profile where bitrate,
// frame rate, codec and chroma are adjusted individually.
public static class SessionQuality
{
    public const int PresetCount = 5;
    public const int CustomIndex = PresetCount;
    public const int OptionCount = PresetCount + 1;
    public const int MaxCustomBitrateMbps = 100;

    public static readonly int[] BitrateMenuValues = [0, 2, 4, 8, 12, 20, 35, 50, 80, 100];
    public static readonly int[] FpsValues = [0, 30, 60, 90, 120, 144, 240];
    public static readonly int[] ChromaValues = [-1, 0, 1, 2];
    public static readonly int[] CodecValues = [-1, 0, 1];

    // Bitrate, fps, codec and chroma are client requirements: 0 / -1 mean "no
    // requirement" and the host resolves them against its hardware. Fastest uses
    // gray chroma so the encoder spends almost nothing on color.
    private static readonly MediaQualityConfig[] Presets =
    [
        new(2, 30, -1, 0),    // DataSaver
        new(8, 60, -1, -1),   // Balanced
        new(0, 0, -1, -1),    // Original
        new(8, 60, -1, 1),    // HighQuality (4:4:4)
        new(8, 60, -1, 2),    // Fastest (Gray)
    ];

    public static MediaQualityConfig Preset(int index) =>
        Presets[Math.Clamp(index, 0, PresetCount - 1)];

    public static MediaQualityConfig Resolve(int qualityIndex, int customBitrateMbps, int customFps,
                                             int customCodec, int customChroma)
    {
        var clamped = Math.Clamp(qualityIndex, 0, CustomIndex);
        if (clamped < PresetCount)
            return Presets[clamped];
        return new MediaQualityConfig(
            ClampBitrate(customBitrateMbps),
            NormalizeFps(customFps),
            NormalizeCodec(customCodec),
            NormalizeChroma(customChroma));
    }

    public static int ClampBitrate(int mbps) => Math.Clamp(mbps, 0, MaxCustomBitrateMbps);

    public static int FpsIndexFor(int fps)
    {
        if (fps <= 0)
            return 0;
        var best = 1;
        var bestDiff = Math.Abs(FpsValues[1] - fps);
        for (var i = 2; i < FpsValues.Length; ++i)
        {
            var diff = Math.Abs(FpsValues[i] - fps);
            if (diff < bestDiff)
            {
                best = i;
                bestDiff = diff;
            }
        }
        return best;
    }

    public static int NormalizeFps(int fps) => FpsValues[FpsIndexFor(fps)];

    public static int ChromaIndexFor(int chroma)
    {
        var idx = Array.IndexOf(ChromaValues, chroma);
        return idx >= 0 ? idx : 0;
    }

    public static int NormalizeChroma(int chroma) => ChromaValues[ChromaIndexFor(chroma)];

    public static int CodecIndexFor(int codec)
    {
        var idx = Array.IndexOf(CodecValues, codec);
        return idx >= 0 ? idx : 0;
    }

    public static int NormalizeCodec(int codec) => CodecValues[CodecIndexFor(codec)];
}
