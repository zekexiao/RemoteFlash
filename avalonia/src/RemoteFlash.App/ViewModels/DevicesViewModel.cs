using System.Collections.ObjectModel;
using System.Globalization;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using RemoteFlash.App.Services;
using RemoteFlash.Native;

namespace RemoteFlash.App.ViewModels;

public sealed partial class DevicesViewModel : ObservableObject
{
    internal DevicesViewModel(MainViewModel main) => Main = main;

    public MainViewModel Main { get; }

    internal void LoadSettings()
    {
        foreach (var device in Main.Settings.Devices)
            Devices.Add(device);
        foreach (var recent in Main.Settings.Recents)
            Recents.Add(recent);
    }

    internal void ObserveCollections()
    {
        Devices.CollectionChanged += (_, _) => RefreshDeviceEntries();
        Recents.CollectionChanged += (_, _) => RefreshDeviceEntries();
        AccountDevices.CollectionChanged += (_, _) => RefreshDeviceEntries();
        RefreshDeviceEntries();
    }

    internal void NotifyRelayChanged() => OnPropertyChanged(nameof(DeviceFilterPlaceholder));

    public ObservableCollection<ManagedDevice> Devices { get; } = [];
    public ObservableCollection<RecentConnection> Recents { get; } = [];
    public ObservableCollection<AccountDevice> AccountDevices { get; } = [];

    // Device editor. The user picks the reachability explicitly: a 9-digit
    // device ID goes through the relay, an address is dialled directly.
    [ObservableProperty] private string _newDeviceId = "";
    [ObservableProperty] private string _newDevicePort = "47800";
    [ObservableProperty] private string _newDeviceName = "";
    [ObservableProperty] private string _newDeviceGroup = "";
    [ObservableProperty] private bool _newDeviceByDeviceId;

    public bool NewDeviceByAddress
    {
        get => !NewDeviceByDeviceId;
        set
        {
            if (value)
                NewDeviceByDeviceId = false;
        }
    }

    public bool NewDevicePortVisible => !NewDeviceByDeviceId;
    public string NewDeviceLabel => NewDeviceByDeviceId ? Strings.DeviceID : Strings.HostAddress;
    public string NewDevicePlaceholder => NewDeviceByDeviceId ? "123456789" : "192.168.1.20";

    partial void OnNewDeviceByDeviceIdChanged(bool value)
    {
        OnPropertyChanged(nameof(NewDeviceByAddress));
        OnPropertyChanged(nameof(NewDevicePortVisible));
        OnPropertyChanged(nameof(NewDeviceLabel));
        OnPropertyChanged(nameof(NewDevicePlaceholder));
        if (value)
            NewDevicePort = NewDevicePort.Length == 0 ? "47800" : NewDevicePort;
    }

    // Unified device list (account devices, saved devices and recents) with a
    // text filter. DeviceEntries is the filtered view the page binds to.
    [ObservableProperty] private string _deviceFilter = "";
    [ObservableProperty] private string _deviceError = "";
    [ObservableProperty] private bool _addPanelOpen;
    [ObservableProperty] private string _notice = "";
    [ObservableProperty] private DeviceEntry? _selectedDevice;
    [ObservableProperty] private bool _deviceDetailOpen;
    private int _deviceCount;

    // The detail pane is a fixed second column on desktop and nearly the whole
    // page on phones, where the list has no room to stay visible beside it.
    public double DeviceDetailWidth => Main.IsAndroid ? 340 : 400;

    public ObservableCollection<DeviceEntry> DeviceEntries { get; } = [];

    public bool HasDevices => DeviceEntries.Count > 0;
    public bool HasAnyDevices => _deviceCount > 0;
    public bool NoMatches => _deviceCount > 0 && DeviceEntries.Count == 0;
    public string DeviceCountText => _deviceCount == 0 ? "" : _deviceCount.ToString(CultureInfo.InvariantCulture);

    public string AddDeviceHelp =>
        Strings.DeviceConnectionHelp;

    public string DevicesEmptyHelp =>
        Strings.AddDeviceHelp;

    public string DeviceFilterPlaceholder => Main.Preferences.RelayEnabled
        ? Strings.SearchByNameDeviceIDAddressOr
        : Strings.SearchByNameAddressOrGroup;

    // ------------------------------------------------------------------
    // Credentials and account control plane
    // ------------------------------------------------------------------

    internal static string TargetKey(ConnectionProfile profile) =>
        !string.IsNullOrEmpty(profile.DeviceId) ? profile.DeviceId : $"{profile.Host}:{profile.Port}";

    internal string? CachedPassword(string target) =>
        SecretStore.Unprotect(Main.Settings.PasswordBlobs.GetValueOrDefault(target));

    internal void CachePassword(string target, string password)
    {
        if (!Main.Preferences.RememberPasswords || string.IsNullOrEmpty(password))
        {
            Main.Settings.PasswordBlobs.Remove(target);
            RefreshDeviceEntries();
            return;
        }
        // Without a protector the password cannot be stored at all; leave any
        // existing ciphertext alone instead of dropping it.
        if (!SecretStore.Available)
            return;
        var blob = SecretStore.Protect(password);
        if (blob is not null)
            Main.Settings.PasswordBlobs[target] = blob;
        RefreshDeviceEntries();
    }

    // ------------------------------------------------------------------
    // Unified device list
    // ------------------------------------------------------------------

    // Account devices, saved devices and recent connections all describe "a
    // computer I connect to". One list keeps the connect action in one place,
    // most recently used first, and hides which storage a row came from.
    internal void RefreshDeviceEntries()
    {
        var lastSeen = new Dictionary<string, DateTime>(StringComparer.Ordinal);
        foreach (var recent in Recents)
            lastSeen[recent.Target] = recent.LastSeen;

        var ordered = new List<(DateTime Seen, DeviceEntry Entry)>();
        var seen = new HashSet<string>(StringComparer.Ordinal);

        // Account devices are device-ID rows. They need both a relay and an
        // account-enabled master; otherwise they cannot be reached.
        if (Main.Preferences.ShowAccountDevices)
        {
            foreach (var account in AccountDevices)
            {
                if (account.DeviceId.Length == 0 || !seen.Add(account.DeviceId))
                    continue;
                ordered.Add((lastSeen.GetValueOrDefault(account.DeviceId), new DeviceEntry
                {
                    Key = account.DeviceId,
                    Title = account.Name.Length > 0 ? account.Name : Strings.Format(Strings.DeviceLabel, account.DeviceId),
                    Subtitle = account.DeviceId,
                    Source = account.Owner ? Strings.AccountDevice : Strings.SharedWithYou,
                    LastSeenText = DescribeLastSeen(lastSeen.GetValueOrDefault(account.DeviceId)),
                    HasSavedPassword = Main.Settings.PasswordBlobs.ContainsKey(account.DeviceId),
                    DeviceId = account.DeviceId,
                    Account = account,
                }));
            }
        }

        foreach (var device in Devices)
        {
            var key = device.Key;
            if (key.Length == 0 || !seen.Add(key))
                continue;
            var byId = device.Id.Length > 0;
            if (byId && !Main.Preferences.RelayEnabled)
                continue;
            ordered.Add((lastSeen.GetValueOrDefault(key), new DeviceEntry
            {
                Key = key,
                Title = device.Name.Length > 0
                    ? device.Name
                    : byId ? Strings.Format(Strings.DeviceLabel, device.Id) : device.Host,
                Subtitle = byId ? device.Id : $"{device.Host}:{device.Port}",
                Source = device.Group.Length > 0 ? device.Group : Strings.Saved,
                LastSeenText = DescribeLastSeen(lastSeen.GetValueOrDefault(key)),
                HasSavedPassword = Main.Settings.PasswordBlobs.ContainsKey(key),
                DeviceId = device.Id,
                Host = device.Host,
                PortText = device.Port.ToString(CultureInfo.InvariantCulture),
                Saved = device,
            }));
        }

        foreach (var recent in Recents)
        {
            if (recent.Target.Length == 0 || !seen.Add(recent.Target))
                continue;
            var byId = recent.DeviceId.Length > 0;
            if (byId && !Main.Preferences.RelayEnabled)
                continue;
            ordered.Add((recent.LastSeen, new DeviceEntry
            {
                Key = recent.Target,
                Title = byId ? Strings.Format(Strings.DeviceLabel, recent.DeviceId) : recent.Host,
                Subtitle = byId ? recent.DeviceId : Strings.Format(Strings.DirectIpPort, recent.Port),
                Source = Strings.RecentConnections,
                LastSeenText = DescribeLastSeen(recent.LastSeen),
                HasSavedPassword = Main.Settings.PasswordBlobs.ContainsKey(recent.Target),
                DeviceId = recent.DeviceId,
                Host = recent.Host,
                PortText = recent.Port.ToString(CultureInfo.InvariantCulture),
                Recent = recent,
            }));
        }

        var filter = DeviceFilter.Trim();
        _deviceCount = ordered.Count;
        DeviceEntries.Clear();
        foreach (var (_, entry) in ordered
                     .OrderByDescending(item => item.Seen == default ? DateTime.MinValue : item.Seen))
        {
            if (filter.Length > 0 &&
                !entry.Title.Contains(filter, StringComparison.OrdinalIgnoreCase) &&
                !entry.Subtitle.Contains(filter, StringComparison.OrdinalIgnoreCase) &&
                !entry.Source.Contains(filter, StringComparison.OrdinalIgnoreCase))
                continue;
            DeviceEntries.Add(entry);
        }

        OnPropertyChanged(nameof(HasDevices));
        OnPropertyChanged(nameof(HasAnyDevices));
        OnPropertyChanged(nameof(NoMatches));
        OnPropertyChanged(nameof(DeviceCountText));
    }

    private static string DescribeLastSeen(DateTime when)
    {
        if (when == default)
            return "";
        var span = DateTime.Now - when;
        if (span < TimeSpan.FromMinutes(1))
            return Strings.ConnectedJustNow;
        if (span < TimeSpan.FromHours(1))
            return Strings.Format(Strings.ConnectedMinutesAgo, (int)span.TotalMinutes);
        if (span < TimeSpan.FromDays(1))
            return Strings.Format(Strings.ConnectedHoursAgo, (int)span.TotalHours);
        if (span < TimeSpan.FromDays(2))
            return Strings.ConnectedYesterday;
        return Strings.Format(Strings.ConnectedOnDate, when.ToString("MM-dd", CultureInfo.CurrentCulture));
    }

    partial void OnDeviceFilterChanged(string value) => RefreshDeviceEntries();

    // Selecting a row opens the detail pane; the mode buttons then feed the
    // same password prompt the inline Connect button uses. Selecting another
    // row only swaps SelectedDevice, so the pane stays put.
    public void OpenDeviceDetail(DeviceEntry? entry)
    {
        if (entry is null)
            return;
        SelectedDevice = entry;
        DeviceDetailOpen = true;
    }

    public void CloseDeviceDetail() => DeviceDetailOpen = false;

    [RelayCommand]
    private void DeleteEntry(DeviceEntry? entry)
    {
        if (entry is null)
            return;
        if (SelectedDevice == entry)
            DeviceDetailOpen = false;
        if (entry.Saved is { } device)
        {
            DeleteDevice(device);
        }
        else if (entry.Recent is { } recent)
        {
            // A recent-only row is just a remembered connection: dropping it also
            // drops the cached password so the row does not come back with a
            // password attached.
            Recents.Remove(recent);
            Main.Settings.PasswordBlobs.Remove(recent.Target);
            Main.Preferences.SaveSettings();
            RefreshDeviceEntries();
        }
        else
        {
            return;
        }
        Notice = Strings.Format(Strings.RemovedDevice, entry.Title);
    }

    [RelayCommand]
    private void ForgetEntryPassword(DeviceEntry? entry)
    {
        if (entry is null || entry.Key.Length == 0)
            return;
        if (SelectedDevice == entry)
            DeviceDetailOpen = false;
        Main.Settings.PasswordBlobs.Remove(entry.Key);
        Main.Preferences.SaveSettings();
        Notice = Strings.Format(Strings.ClearedDevicePassword, entry.Title);
        RefreshDeviceEntries();
    }

    // ------------------------------------------------------------------
    // Devices and recent connections
    // ------------------------------------------------------------------

    [RelayCommand]
    private void AddDevice()
    {
        var targetText = NewDeviceId.Trim();
        var name = NewDeviceName.Trim();
        var group = NewDeviceGroup.Trim();
        if (targetText.Length == 0)
        {
            DeviceError = NewDeviceByDeviceId
                ? Strings.EnterTheDigitDeviceID
                : Strings.LocalHostAddressHint;
            return;
        }

        if (NewDeviceByDeviceId)
        {
            if (!Main.Preferences.RelayEnabled)
            {
                DeviceError = Strings.RelayRequiredForDeviceId;
                return;
            }
            if (!ConnectionTarget.ValidDeviceId(targetText))
            {
                DeviceError = Strings.DeviceIDsMustBeDigits;
                return;
            }
            var existing = Devices.FirstOrDefault(d => d.Id == targetText);
            if (existing is null)
                Devices.Add(new ManagedDevice { Id = targetText, Name = name, Group = group });
            else
            {
                existing.Name = name;
                existing.Group = group;
                RefreshDeviceEntries();
            }
            Notice = Strings.Format(Strings.AddedDevice, targetText);
            FinishAddingDevice();
            return;
        }

        if (!TryParseLanTarget(targetText, out var host, out var explicitPort))
        {
            DeviceError = Strings.SpacesInHostAddress;
            return;
        }
        var portText = explicitPort > 0 ? explicitPort.ToString(CultureInfo.InvariantCulture) : NewDevicePort;
        if (!int.TryParse(portText, out var port) || port is < 1 or > 65535)
        {
            DeviceError = Strings.InvalidPort;
            return;
        }
        var device = Devices.FirstOrDefault(d => d.Id.Length == 0 &&
                                                 string.Equals(d.Host, host, StringComparison.OrdinalIgnoreCase) &&
                                                 d.Port == port);
        if (device is null)
            Devices.Add(new ManagedDevice { Host = host, Port = port, Name = name, Group = group });
        else
        {
            device.Name = name;
            device.Group = group;
            RefreshDeviceEntries();
        }
        Notice = Strings.Format(Strings.AddedDeviceWithPort, host, port);
        FinishAddingDevice();
    }

    // Accepts "192.168.1.20" or "192.168.1.20:47800"; a bare IPv6 literal keeps
    // its colons and takes the port from the dedicated field.
    private static bool TryParseLanTarget(string text, out string host, out int port)
    {
        host = text;
        port = 0;
        if (text.Any(char.IsWhiteSpace))
            return false;
        var colon = text.LastIndexOf(':');
        if (colon > 0 && text.IndexOf(':') == colon)
        {
            if (!int.TryParse(text[(colon + 1)..], out var parsed))
                return false;
            host = text[..colon];
            port = parsed;
        }
        return host.Length > 0;
    }

    private void FinishAddingDevice()
    {
        NewDeviceId = "";
        NewDeviceName = "";
        NewDeviceGroup = "";
        DeviceError = "";
        AddPanelOpen = false;
        Main.Preferences.SaveSettings();
    }

    [RelayCommand]
    private void DeleteDevice(ManagedDevice? device)
    {
        if (device is null)
            return;
        Devices.Remove(device);
        Main.Settings.PasswordBlobs.Remove(device.Key);
        Main.Preferences.SaveSettings();
        RefreshDeviceEntries();
    }

    [RelayCommand]
    private void ClearRecents()
    {
        Recents.Clear();
        Main.Preferences.SaveSettings();
        RefreshDeviceEntries();
        Main.RemoteSession.Status = Strings.ClearedRecentConnections;
    }

    internal void RecordRecent(ConnectionProfile profile)
    {
        var target = !string.IsNullOrEmpty(profile.DeviceId) ? profile.DeviceId : $"{profile.Host}:{profile.Port}";
        var existing = Recents.FirstOrDefault(r => string.Equals(r.Target, target, StringComparison.Ordinal));
        if (existing is not null)
            Recents.Remove(existing);
        Recents.Insert(0, new RecentConnection
        {
            Target = target,
            Host = profile.Host,
            Port = profile.Port,
            DeviceId = profile.DeviceId,
            LastSeen = DateTime.Now,
        });
        while (Recents.Count > 20)
            Recents.RemoveAt(Recents.Count - 1);
        Main.Preferences.SaveSettings();
    }
}
