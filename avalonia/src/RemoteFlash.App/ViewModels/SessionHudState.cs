namespace RemoteFlash.App.ViewModels;

public enum MetricLevel { Good, Warn, Bad }

public sealed record SessionHudState(
    string Target,
    string StatusText,
    ConnectionPhase Phase,
    bool Connected,
    string PathLabel,
    string QualityLabel,
    string ResolutionText,
    string FpsText,
    string BitrateText,
    string RttText,
    string DecodeText,
    string LossText,
    MetricLevel RttLevel,
    MetricLevel LossLevel,
    string HostSummary)
{
    public bool IsPending => Phase == ConnectionPhase.Pending;
    public bool IsConnected => Phase == ConnectionPhase.Connected;
    public bool IsError => Phase == ConnectionPhase.Error;
    public bool HasPath => PathLabel.Length > 0;
    public bool HasResolution => ResolutionText.Length > 0;
    public bool HasHostSummary => HostSummary.Length > 0;
    public bool IsRttWarn => RttLevel == MetricLevel.Warn;
    public bool IsRttBad => RttLevel == MetricLevel.Bad;
    public bool IsLossWarn => LossLevel == MetricLevel.Warn;
    public bool IsLossBad => LossLevel == MetricLevel.Bad;
    public bool ShowStatusText =>
        !string.IsNullOrEmpty(StatusText) &&
        (!Connected || IsError || !string.Equals(StatusText, Strings.Connected, StringComparison.Ordinal));

    public static SessionHudState Empty { get; } = new(
        "", "", ConnectionPhase.Idle, false, "", "", "", "0", "0.0M", "-", "0.0ms", "0.0%",
        MetricLevel.Good, MetricLevel.Good, "");
}
