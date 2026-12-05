namespace RemoteFlash.App.Services;

// Platform-injected protection for credentials that are written to
// control.json. Android uses the Keystore (AES-GCM); the desktop head leaves
// this unset, so secrets are kept in memory only. A missing protector must
// drop a secret instead of ever storing it in the clear.
public interface ISecretStore
{
    string? Protect(string plaintext);

    string? Unprotect(string blob);
}

public static class SecretStore
{
    public static ISecretStore? Current { get; set; }

    public static string? Protect(string plaintext) =>
        string.IsNullOrEmpty(plaintext) ? null : Current?.Protect(plaintext);

    public static string? Unprotect(string? blob) =>
        string.IsNullOrEmpty(blob) ? null : Current?.Unprotect(blob);
}
