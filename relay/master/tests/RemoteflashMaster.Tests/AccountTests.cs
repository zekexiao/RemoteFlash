using System.Text;
using Xunit;

namespace Remoteflash.Master.Tests;

public sealed class AccountTests : IDisposable
{
    private readonly List<string> _directories = [];

    private (AccountService Service, Store Store, string Dir) NewService()
    {
        string dir = Path.Combine(Path.GetTempPath(), "rf-account-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(dir);
        _directories.Add(dir);
        Store store = Store.Open(Path.Combine(dir, "relay.db"))!;
        // Keep the tests fast; each user record stores the iteration count it
        // was hashed with, so reopening with the default still verifies.
        var service = new AccountService(dir, 3600, store) { Iterations = 1000 };
        return (service, store, dir);
    }

    public void Dispose()
    {
        foreach (string dir in _directories)
        {
            try
            {
                Directory.Delete(dir, true);
            }
            catch (IOException)
            {
            }
            catch (UnauthorizedAccessException)
            {
            }
        }
    }

    [Fact]
    public void Lifecycle()
    {
        (AccountService service, Store store, string dir) = NewService();
        try
        {
            byte[] publicKey = service.PublicKey;
            (AccountUser owner, string token) = service.Signup("Owner@Example.com", "password123");
            Assert.Equal("owner@example.com", owner.Email);
            Assert.Equal("free", owner.Plan);
            Assert.Equal(16, owner.TenantId.Length);

            Assert.Throws<AccountException>(() => service.Signup("owner@example.com", "password123"));
            Assert.Throws<AccountException>(() => service.Signup("bad", "password123"));
            Assert.Throws<AccountException>(() => service.Signup("short@example.com", "short"));
            Assert.Throws<AccountException>(() => service.Login("owner@example.com", "wrong-password"));
            Assert.True(service.UserForToken(token).Ok);
            Assert.False(service.UserForToken("nope").Ok);

            string code = service.CreateEnrollment(owner.Id, "owner pc");
            byte[] hostKey = TestKeys.HostKey();
            AccountClaim claim = service.Claim(code.ToLowerInvariant(), hostKey, "123456789");
            Assert.Equal("123456789", claim.DeviceId);
            Assert.Equal(owner.Id, claim.UserId);
            Assert.Equal("free", claim.Plan);

            byte[] cert = Convert.FromBase64String(claim.Cert);
            Assert.Equal(Wire.DeviceCertSize, cert.Length);
            Assert.True(TestKeys.Verify(publicKey,
                cert.AsSpan(0, Wire.DeviceCertSignedSize), cert.AsSpan(Wire.DeviceCertSignedSize)));
            DeviceCertificate? decoded = Protocol.DecodeDeviceCert(cert);
            Assert.NotNull(decoded);
            Assert.Equal(claim.DeviceId, decoded!.DeviceId);
            Assert.Equal(3, decoded.MaxBitrate);

            Assert.Throws<AccountException>(() => service.Claim(code, hostKey, ""));

            // The refresh credential is bound to the host key.
            byte[] badKey = (byte[])hostKey.Clone();
            badKey[0] ^= 1;
            Assert.Throws<AccountException>(() => service.RefreshCert(claim.DeviceId, claim.RefreshToken, badKey));
            AccountRefreshResult refreshed = service.RefreshCert(claim.DeviceId, claim.RefreshToken, hostKey);
            Assert.Equal(claim.DeviceId, refreshed.DeviceId);
            Assert.Equal("free", refreshed.Plan);

            List<AccountDeviceView> devices = service.DevicesFor(owner.Id);
            Assert.Single(devices);
            Assert.True(devices[0].Owner);
            Assert.Equal(claim.DeviceId, devices[0].DeviceId);

            AccountTicketResult ticketResult = service.TicketFor(owner.Id, claim.DeviceId);
            byte[] ticket = Convert.FromBase64String(ticketResult.Ticket);
            Assert.Equal(Wire.SessionTicketSize, ticket.Length);
            Assert.True(TestKeys.Verify(publicKey,
                ticket.AsSpan(0, Wire.SessionTicketSignedSize), ticket.AsSpan(Wire.SessionTicketSignedSize)));
            SessionTicket? decodedTicket = Protocol.DecodeSessionTicket(ticket);
            Assert.NotNull(decodedTicket);
            Assert.Equal(claim.DeviceId, decodedTicket!.DeviceId);
            Assert.Equal(3, decodedTicket.MaxBitrate);

            // A second account cannot read the device until it is shared.
            (AccountUser guest, string guestToken) = service.Signup("guest@example.com", "password123");
            AccountException denied = Assert.Throws<AccountException>(() => service.TicketFor(guest.Id, claim.DeviceId));
            Assert.Equal(403, denied.Status);
            service.Share(owner.Id, claim.DeviceId, "guest@example.com", "view");
            List<AccountDeviceView> shared = service.DevicesFor(guest.Id);
            Assert.Single(shared);
            Assert.False(shared[0].Owner);
            Assert.Equal("view", shared[0].Permission);
            service.TicketFor(guest.Id, claim.DeviceId);
            Assert.Throws<AccountException>(() =>
                service.Share(owner.Id, claim.DeviceId, "missing@example.com", "view"));
            Assert.Throws<AccountException>(() =>
                service.Share(owner.Id, claim.DeviceId, "guest@example.com", "admin"));

            AccountAdminSnapshot snapshot = service.AdminSnapshot();
            Assert.Equal(2, snapshot.Users.Count);
            Assert.Single(snapshot.Devices);
            AccountAdminShare sharedRow = Assert.Single(snapshot.Shares);
            Assert.Equal(claim.DeviceId, sharedRow.DeviceId);
            Assert.Equal(guest.Id, sharedRow.UserId);
            Assert.Equal("guest@example.com", sharedRow.Email);
            Assert.Equal("view", sharedRow.Permission);

            service.RemoveShare(claim.DeviceId, guest.Id);
            Assert.Empty(service.DevicesFor(guest.Id));
            Assert.Throws<AccountException>(() => service.RemoveShare(claim.DeviceId, guest.Id));

            service.SetPlan(owner.Id, "pro");
            (AccountUser planUser, bool planOk) = service.UserForToken(token);
            Assert.True(planOk);
            Assert.Equal("pro", planUser.Plan);
            AccountTicketResult proTicket = service.TicketFor(owner.Id, claim.DeviceId);
            SessionTicket? proDecoded = Protocol.DecodeSessionTicket(Convert.FromBase64String(proTicket.Ticket));
            Assert.NotNull(proDecoded);
            Assert.Equal(30, proDecoded!.MaxBitrate);

            service.SetStatus(guest.Id, "disabled");
            Assert.False(service.UserForToken(guestToken).Ok);
            Assert.Throws<AccountException>(() => service.Login("guest@example.com", "password123"));

            service.DeleteDevice(claim.DeviceId);
            Assert.Throws<AccountException>(() => service.TicketFor(owner.Id, claim.DeviceId));
            service.Logout(token);
            Assert.False(service.UserForToken(token).Ok);

            // An admin password reset also revokes existing sessions.
            Assert.Throws<AccountException>(() => service.SetPassword(owner.Id, "short"));
            (AccountUser relogin, string resetToken) = service.Login("owner@example.com", "password123");
            service.SetPassword(relogin.Id, "new-password-123");
            Assert.False(service.UserForToken(resetToken).Ok);
            Assert.Throws<AccountException>(() => service.Login("owner@example.com", "password123"));
            service.Login("owner@example.com", "new-password-123");

            // State survives a restart, and the key file is reused.
            store.Dispose();
            using Store reopened = Store.Open(Path.Combine(dir, "relay.db"))!;
            var restarted = new AccountService(dir, 3600, reopened);
            Assert.Equal(publicKey, restarted.PublicKey);
            restarted.Login("owner@example.com", "new-password-123");
            Assert.Equal(2, restarted.AdminSnapshot().Users.Count);
        }
        finally
        {
            store.Dispose();
        }
    }

    [Fact]
    public void RevocationUsesCutoffs()
    {
        (AccountService service, Store store, _) = NewService();
        try
        {
            (AccountUser owner, _) = service.Signup("revoke@example.com", "password123");
            byte[] hostKey = TestKeys.HostKey();
            string code = service.CreateEnrollment(owner.Id, "revoked pc");
            AccountClaim claim = service.Claim(code, hostKey, "223456789");
            DeviceCertificate cert = Protocol.DecodeDeviceCert(Convert.FromBase64String(claim.Cert))!;
            AccountTicketResult ticketResult = service.TicketFor(owner.Id, claim.DeviceId);
            SessionTicket ticket = Protocol.DecodeSessionTicket(Convert.FromBase64String(ticketResult.Ticket))!;

            Assert.False(service.RevokedCert(cert.DeviceId, cert.TenantId, cert.IssuedAt));
            Assert.False(service.RevokedTicket(ticket.DeviceId, ticket.UserId, ticket.TenantId, ticket.IssuedAt));

            // Deleting the device invalidates the certificate and every ticket
            // issued for it before the deletion.
            service.DeleteDevice(claim.DeviceId);
            Assert.True(service.RevokedCert(cert.DeviceId, cert.TenantId, cert.IssuedAt));
            Assert.True(service.RevokedTicket(ticket.DeviceId, ticket.UserId, ticket.TenantId, ticket.IssuedAt));

            // Re-claiming the same id issues fresh credentials.
            code = service.CreateEnrollment(owner.Id, "reclaimed pc");
            claim = service.Claim(code, hostKey, claim.DeviceId);
            cert = Protocol.DecodeDeviceCert(Convert.FromBase64String(claim.Cert))!;
            ulong later = Protocol.NowSeconds() + 2;
            Assert.False(service.RevokedCert(cert.DeviceId, cert.TenantId, later));

            ticketResult = service.TicketFor(owner.Id, claim.DeviceId);
            ticket = Protocol.DecodeSessionTicket(Convert.FromBase64String(ticketResult.Ticket))!;

            // Disabling the account invalidates outstanding tenant credentials
            // and blocks new enrolments, claims, refreshes and tickets.
            service.SetStatus(owner.Id, "disabled");
            Assert.True(service.RevokedCert(cert.DeviceId, cert.TenantId, cert.IssuedAt));
            Assert.True(service.RevokedTicket(ticket.DeviceId, ticket.UserId, ticket.TenantId, ticket.IssuedAt));
            code = service.CreateEnrollment(owner.Id, "blocked pc");
            Assert.Throws<AccountException>(() => service.Claim(code, hostKey, ""));
            Assert.Throws<AccountException>(() => service.RefreshCert(claim.DeviceId, claim.RefreshToken, hostKey));
            Assert.Throws<AccountException>(() => service.TicketFor(owner.Id, claim.DeviceId));

            // Re-enabling allows credentials issued after the cutoff but does
            // not resurrect the ones revoked above.
            service.SetStatus(owner.Id, "active");
            service.TicketFor(owner.Id, claim.DeviceId);
            later = Protocol.NowSeconds() + 2;
            Assert.False(service.RevokedTicket(ticket.DeviceId, ticket.UserId, ticket.TenantId, later));
        }
        finally
        {
            store.Dispose();
        }
    }

    [Fact]
    public void OwnerDeletionReleasesPlanSlot()
    {
        (AccountService service, Store store, _) = NewService();
        try
        {
            (AccountUser owner, _) = service.Signup("owner-delete@example.com", "password123");
            byte[] hostKey = TestKeys.HostKey();
            AccountClaim first = service.Claim(
                service.CreateEnrollment(owner.Id, "first pc"), hostKey, "323456789");
            DeviceCertificate cert = Protocol.DecodeDeviceCert(Convert.FromBase64String(first.Cert))!;

            // A shared grantee or a stranger cannot unregister someone else's
            // device; the owner can, and deletion revokes the old credentials.
            Assert.Throws<AccountException>(() =>
                service.DeleteDeviceForOwner("0123456789abcdef0123456789abcdef", first.DeviceId));
            Assert.False(service.RevokedCert(cert.DeviceId, cert.TenantId, cert.IssuedAt));
            service.DeleteDeviceForOwner(owner.Id, first.DeviceId);
            Assert.Empty(service.DevicesFor(owner.Id));
            Assert.True(service.RevokedCert(cert.DeviceId, cert.TenantId, cert.IssuedAt));

            // Free allows two devices; the deleted one no longer counts.
            service.Claim(service.CreateEnrollment(owner.Id, "second pc"), hostKey, "");
            service.Claim(service.CreateEnrollment(owner.Id, "third pc"), hostKey, "");
            Assert.Equal(2, service.DevicesFor(owner.Id).Count);
            Assert.Throws<AccountException>(() =>
                service.Claim(service.CreateEnrollment(owner.Id, "fourth pc"), hostKey, ""));
        }
        finally
        {
            store.Dispose();
        }
    }

    [Fact]
    public void VerifyCredentialsDoesNotIssueSession()
    {
        (AccountService service, Store store, _) = NewService();
        try
        {
            (AccountUser owner, _) = service.Signup("verify@example.com", "password123");
            int sessions = service.SessionCount;

            AccountUser verified = service.VerifyCredentials(" verify@example.com ", "password123");
            Assert.Equal(owner.Id, verified.Id);
            Assert.Equal(sessions, service.SessionCount);
            Assert.Throws<AccountException>(() => service.VerifyCredentials("verify@example.com", "wrong-password"));
            Assert.Equal(sessions, service.SessionCount);

            service.SetStatus(owner.Id, "disabled");
            AccountException disabled = Assert.Throws<AccountException>(() =>
                service.VerifyCredentials("verify@example.com", "password123"));
            Assert.Equal(403, disabled.Status);
        }
        finally
        {
            store.Dispose();
        }
    }

    [Fact]
    public void RejectsMalformedInput()
    {
        (AccountService service, Store store, _) = NewService();
        try
        {
            (AccountUser owner, _) = service.Signup("bad-input@example.com", "password123");
            Assert.Throws<AccountException>(() => service.Claim("", TestKeys.HostKey(), ""));
            Assert.Throws<AccountException>(() => service.Claim("ABCDEF-ABCDEF-ABCDEF", new byte[3], ""));
            Assert.Throws<AccountException>(() => service.SetPlan(owner.Id, "enterprise"));
            Assert.Throws<AccountException>(() => service.SetStatus(owner.Id, "deleted"));
            Assert.Throws<AccountException>(() => service.SetStatus("missing", "active"));
            Assert.Throws<AccountException>(() => service.DeleteDevice("999999999"));

            string code = service.CreateEnrollment(owner.Id, new string('x', 200));
            AccountClaim claim = service.Claim(code, TestKeys.HostKey(), "");
            Assert.True(Protocol.ValidId(claim.DeviceId));
            Assert.Equal(AccountService.MaxNameLength, service.DevicesFor(owner.Id)[0].Name.Length);
        }
        finally
        {
            store.Dispose();
        }
    }
}
