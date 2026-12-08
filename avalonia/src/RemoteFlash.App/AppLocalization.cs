using System.Globalization;

namespace RemoteFlash.App;

public enum AppLanguage
{
    System = 0,
    SimplifiedChinese = 1,
    English = 2,
}

internal static class AppLocalization
{
    internal static CultureInfo Culture { get; private set; } =
        ResolveCulture(AppLanguage.System, CultureInfo.CurrentUICulture);

    internal static void Configure(AppLanguage language) =>
        Culture = ResolveCulture(language, CultureInfo.CurrentUICulture);

    internal static AppLanguage Normalize(AppLanguage language) =>
        Enum.IsDefined(language) ? language : AppLanguage.System;

    internal static CultureInfo ResolveCulture(AppLanguage language, CultureInfo systemCulture) =>
        CultureInfo.GetCultureInfo(Normalize(language) switch
        {
            AppLanguage.SimplifiedChinese => "zh-Hans",
            AppLanguage.English => "en",
            _ => systemCulture.TwoLetterISOLanguageName == "zh" ? "zh-Hans" : "en",
        });
}
