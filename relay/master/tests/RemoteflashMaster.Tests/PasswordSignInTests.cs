using Xunit;

namespace Remoteflash.Master.Tests;

public sealed class PasswordSignInTests
{
    private static string State(OidcStart start)
    {
        const string prefix = "/v1/signin?state=";
        Assert.StartsWith(prefix, start.Url);
        return start.Url[prefix.Length..];
    }

    private static string WrongConfirmation(string confirmation) =>
        confirmation == new string('0', 12) ? new string('1', 12) : new string('0', 12);

    [Fact]
    public void StartCreatesPendingFlow()
    {
        var signin = new PasswordSignIn();
        var start = signin.Start();

        Assert.Equal(43, start.Poll.Length);
        Assert.Equal(12, start.Confirmation.Length);
        string state = State(start);
        Assert.Equal(43, state.Length);
        Assert.True(signin.Pending(state));
        Assert.Null(signin.Consume(start.Poll));
        Assert.True(signin.Pending(state));
    }

    [Fact]
    public void WrongConfirmationDoesNotAuthenticateAndLeavesFlowUsable()
    {
        var signin = new PasswordSignIn();
        var start = signin.Start();
        string state = State(start);
        int calls = 0;

        Assert.Throws<AccountException>(() => signin.Approve(state, WrongConfirmation(start.Confirmation), () =>
        {
            calls++;
            return "user";
        }));
        Assert.Equal(0, calls);
        Assert.True(signin.Pending(state));

        signin.Approve(state, start.Confirmation, () =>
        {
            calls++;
            return "user";
        });
        Assert.Equal(1, calls);
        Assert.Equal("user", signin.Consume(start.Poll));
    }

    [Fact]
    public void AuthenticationFailureLeavesFlowUsable()
    {
        var signin = new PasswordSignIn();
        var start = signin.Start();
        string state = State(start);

        Assert.Throws<InvalidOperationException>(() =>
            signin.Approve(state, start.Confirmation, () => throw new InvalidOperationException()));
        Assert.True(signin.Pending(state));
        Assert.Null(signin.Consume(start.Poll));

        signin.Approve(state, start.Confirmation, () => "user");
        Assert.Equal("user", signin.Consume(start.Poll));
    }

    [Fact]
    public void ApprovedFlowIsConsumedExactlyOnceAndStateCannotBeReused()
    {
        var signin = new PasswordSignIn();
        var start = signin.Start();
        string state = State(start);

        signin.Approve(state, start.Confirmation, () => "user");
        Assert.False(signin.Pending(state));
        Assert.Equal("user", signin.Consume(start.Poll));
        Assert.Throws<AccountException>(() => signin.Consume(start.Poll));
        Assert.Throws<AccountException>(() => signin.Approve(state, start.Confirmation, () => "user"));
    }

    [Fact]
    public void UnknownStateAndPollAreInvalid()
    {
        var signin = new PasswordSignIn();
        string unknown = new('a', 43);

        Assert.False(signin.Pending(unknown));
        Assert.Throws<AccountException>(() => signin.Approve(unknown, new string('0', 12), () => "user"));
        Assert.Throws<AccountException>(() => signin.Consume(unknown));
    }
}
