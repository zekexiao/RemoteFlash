using System.Collections;
using System.Globalization;
using System.Resources;
using System.Text;
using System.Text.Json;
using RemoteFlash.App.Services;
using Xunit;

namespace RemoteFlash.App.Tests;

public sealed class LocalizationTests
{
    [Theory]
    [InlineData(AppLanguage.System, "zh-CN", "zh-Hans")]
    [InlineData(AppLanguage.System, "zh-TW", "zh-Hans")]
    [InlineData(AppLanguage.System, "en-US", "en")]
    [InlineData(AppLanguage.System, "de-DE", "en")]
    [InlineData(AppLanguage.English, "zh-CN", "en")]
    [InlineData(AppLanguage.SimplifiedChinese, "en-US", "zh-Hans")]
    [InlineData((AppLanguage)99, "zh-CN", "zh-Hans")]
    public void ResolvesSupportedCulture(AppLanguage language, string system, string expected) =>
        Assert.Equal(expected, AppLocalization.ResolveCulture(language, CultureInfo.GetCultureInfo(system)).Name);

    [Fact]
    public void LanguagePreferenceDefaultsToSystemAndRoundTrips()
    {
        var context = ControlSettingsJsonContext.Default.ControlSettings;
        Assert.Equal(AppLanguage.System, JsonSerializer.Deserialize("{}", context)!.Language);

        var settings = new ControlSettings { Language = AppLanguage.SimplifiedChinese };
        var json = JsonSerializer.Serialize(settings, context);
        Assert.Equal(settings.Language, JsonSerializer.Deserialize(json, context)!.Language);
    }

    [Fact]
    public void BothResourceSetsCoverEveryKeyAndKeepFormatArguments()
    {
        var manager = new ResourceManager(typeof(Strings));
        var english = manager.GetResourceSet(CultureInfo.InvariantCulture, true, false)!
            .Cast<DictionaryEntry>().ToDictionary(entry => (string)entry.Key, entry => (string)entry.Value!);
        var chinese = manager.GetResourceSet(CultureInfo.GetCultureInfo("zh-Hans"), true, false)!
            .Cast<DictionaryEntry>().ToDictionary(entry => (string)entry.Key, entry => (string)entry.Value!);

        Assert.Equal(english.Keys.Order(), chinese.Keys.Order());
        Assert.Equal(typeof(Strings).GetProperties().Select(property => property.Name).Order(), english.Keys.Order());
        Assert.Equal("Language", english[nameof(Strings.Language)]);
        Assert.Equal("语言", chinese[nameof(Strings.Language)]);
        Assert.Equal("Use proxy for the app", english[nameof(Strings.UseProxyForApp)]);
        Assert.Equal("软件使用代理", chinese[nameof(Strings.UseProxyForApp)]);
        Assert.Equal("Use proxy for updates", english[nameof(Strings.UseProxyForUpdates)]);
        Assert.Equal("更新使用代理", chinese[nameof(Strings.UseProxyForUpdates)]);
        foreach (var (name, text) in english)
        {
            Assert.False(string.IsNullOrWhiteSpace(chinese[name]), name);
            Assert.Equal(CompositeFormat.Parse(text).MinimumArgumentCount,
                CompositeFormat.Parse(chinese[name]).MinimumArgumentCount);
        }
    }

    [Fact]
    public void ConnectionLabelsNameTheLanAndTheTwoServicesInBothLanguages()
    {
        var manager = new ResourceManager(typeof(Strings));
        var chinese = CultureInfo.GetCultureInfo("zh-Hans");
        var labels = new (string Key, string English, string Chinese)[]
        {
            (nameof(Strings.JoinAServer), "Join a server", "加入服务器"),
            (nameof(Strings.LocalDirectIp), "LAN connection", "局域网连接"),
            (nameof(Strings.ConnectionModeForward), "Relay service", "中继服务"),
            (nameof(Strings.ConnectionModeEnterprise), "Enterprise service", "企业服务"),
            (nameof(Strings.ConnectViaRelayService), "Connect via relay service", "通过中继服务连接"),
            (nameof(Strings.ConnectViaEnterpriseService), "Connect via enterprise service", "通过企业服务连接"),
        };
        foreach (var (key, english, zh) in labels)
        {
            Assert.Equal(english, manager.GetString(key, CultureInfo.InvariantCulture));
            Assert.Equal(zh, manager.GetString(key, chinese));
        }
    }

    [Fact]
    public void KnownAccountErrorsUseLocalStringsAndUnknownMessagesPassThrough()
    {
        Assert.Equal(Strings.AccountBadCredentials, AccountApi.ErrorMessage("bad_credentials", "server text", 401));
        Assert.Equal("server text", AccountApi.ErrorMessage("custom", "server text", 400));
        Assert.Equal(Strings.Format(Strings.AccountServerReturnedHTTP, 503), AccountApi.ErrorMessage("", "", 503));
    }
}
