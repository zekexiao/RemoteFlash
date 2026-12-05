namespace RemoteFlash.App.Services;

// Platform-injected protection for credentials that are written to
// control.json. Android installs its Keystore implementation in
// RemoteFlashApplication (before the shared view model loads settings) and the
// desktop head installs DPAPI in Program.Main. A missing protector must drop a
// secret instead of ever storing it in the clear, and callers must not
// overwrite existing ciphertext while no protector is available.
public interface ISecretStore
{
    string? Protect(string plaintext);

    string? Unprotect(string blob);
}

public static class SecretStore
{
    public static ISecretStore? Current { get; set; }

    // False until the platform head installs its protector. Saving while this
    // is false would replace still-valid ciphertext with empty strings.
    public static bool Available => Current is not null;

    public static string? Protect(string plaintext) =>
        string.IsNullOrEmpty(plaintext) ? null : Current?.Protect(plaintext);

    public static string? Unprotect(string? blob) =>
        string.IsNullOrEmpty(blob) ? null : Current?.Unprotect(blob);
}
