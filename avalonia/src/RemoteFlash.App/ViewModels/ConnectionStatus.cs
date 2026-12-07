namespace RemoteFlash.App.ViewModels;

public enum ConnectionPhase { Idle, Pending, Connected, Error }

public sealed record ConnectionStatus(string Title, string Detail, ConnectionPhase Phase)
{
    public bool IsPending => Phase == ConnectionPhase.Pending;
    public bool IsConnected => Phase == ConnectionPhase.Connected;
    public bool IsError => Phase == ConnectionPhase.Error;
}
