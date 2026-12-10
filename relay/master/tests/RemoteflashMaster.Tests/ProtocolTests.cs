using System.Buffers.Binary;
using System.Security.Cryptography;
using System.Text;
using Org.BouncyCastle.Crypto.Parameters;
using Org.BouncyCastle.Crypto.Signers;
using Xunit;

namespace Remoteflash.Master.Tests;

public static class TestKeys
{
    public static byte[] HostKey()
    {
        byte[] key = new byte[Wire.IdentityKeySize];
        for (int i = 0; i < key.Length; i++)
        {
            key[i] = (byte)i;
        }
        return key;
    }

    public static (Ed25519PrivateKeyParameters Private, byte[] Public) Generate()
    {
        var privateKey = new Ed25519PrivateKeyParameters(RandomNumberGenerator.GetBytes(32), 0);
        return (privateKey, privateKey.GeneratePublicKey().GetEncoded());
    }

    public static byte[] Sign(Ed25519PrivateKeyParameters privateKey, ReadOnlySpan<byte> data)
    {
        var signer = new Ed25519Signer();
        signer.Init(true, privateKey);
        byte[] buffer = data.ToArray();
        signer.BlockUpdate(buffer, 0, buffer.Length);
        return signer.GenerateSignature();
    }

    public static bool Verify(byte[] publicKey, ReadOnlySpan<byte> data, ReadOnlySpan<byte> signature)
    {
        var verifier = new Ed25519Signer();
        verifier.Init(false, new Ed25519PublicKeyParameters(publicKey, 0));
        byte[] buffer = data.ToArray();
        verifier.BlockUpdate(buffer, 0, buffer.Length);
        return verifier.VerifySignature(signature.ToArray());
    }

    public static byte[] BuildCert(string id, byte[] hostKey, byte[] tenant, Ed25519PrivateKeyParameters privateKey)
    {
        ulong now = Protocol.NowSeconds();
        byte[] output = new byte[Wire.DeviceCertSize];
        output[0] = Wire.DeviceCertType;
        Encoding.ASCII.GetBytes(id, output.AsSpan(1, Wire.IdSize));
        hostKey.CopyTo(output.AsSpan(1 + Wire.IdSize));
        tenant.CopyTo(output.AsSpan(1 + Wire.IdSize + Wire.IdentityKeySize));
        int offset = 1 + Wire.IdSize + Wire.IdentityKeySize + 16;
        BinaryPrimitives.WriteUInt64LittleEndian(output.AsSpan(offset), now);
        BinaryPrimitives.WriteUInt64LittleEndian(output.AsSpan(offset + 8), now + 3600);
        BinaryPrimitives.WriteUInt16LittleEndian(output.AsSpan(offset + 16), 30);
        Sign(privateKey, output.AsSpan(0, Wire.DeviceCertSignedSize))
            .CopyTo(output.AsSpan(Wire.DeviceCertSignedSize));
        return output;
    }

    public static byte[] BuildTicket(string id, byte[] tenant, Ed25519PrivateKeyParameters privateKey)
    {
        ulong now = Protocol.NowSeconds();
        byte[] output = new byte[Wire.SessionTicketSize];
        output[0] = Wire.SessionTicketType;
        Encoding.ASCII.GetBytes(id, output.AsSpan(1, Wire.IdSize));
        tenant.CopyTo(output.AsSpan(1 + Wire.IdSize + 16));
        int offset = 1 + Wire.IdSize + 32;
        BinaryPrimitives.WriteUInt64LittleEndian(output.AsSpan(offset), now);
        BinaryPrimitives.WriteUInt64LittleEndian(output.AsSpan(offset + 8), now + 600);
        BinaryPrimitives.WriteUInt16LittleEndian(output.AsSpan(offset + 16), 30);
        Encoding.ASCII.GetBytes("0123456789abcdef", output.AsSpan(offset + 22));
        Sign(privateKey, output.AsSpan(0, Wire.SessionTicketSignedSize))
            .CopyTo(output.AsSpan(Wire.SessionTicketSignedSize));
        return output;
    }
}

public sealed class ProtocolTests
{
    [Fact]
    public void ManagedSessionGrantMatchesCppVector()
    {
        const string expected =
            "524653470666687aadf862bd776c8fc18b8e9f8e20089714856ee233b3902a591d0d5f2925b7bd55c11b781b" +
            "0ccc43aa6e57f9dadf0660e9d1d4e27e0979ee43a407d454ae000102030405060708090a0b0c0d0e0f313233" +
            "343536373839630dcd2966c4336691125448bbb25b4ff412a49c732db2c8abc1b8581bd710dd101112131415" +
            "161718191a1b1c1d1e1f0508070605040302011807060504030201202122232425262728292a2b2c2d2e2f30" +
            "3132333435363738393a3b3c3d3e3f404142434445464748494a4b4c4d4e4f";
        byte[] Range(int from, int length) => Enumerable.Range(from, length).Select(i => (byte)i).ToArray();
        byte[] bytes = SessionGrant.EncodeUnsigned(new byte[32], "deploy", "000102030405060708090a0b0c0d0e0f",
            "123456789", Range(0, 32), "101112131415161718191a1b1c1d1e1f",
            GrantPermission.View | GrantPermission.Clipboard, 0x0102030405060708, 0x0102030405060718,
            Range(32, 16), Range(48, 32));
        Assert.Equal(271, SessionGrant.Size);
        Assert.Equal(Convert.FromHexString(expected), bytes);
    }

    [Fact]
    public void WireSizesMatchTheCppHeader()
    {
        Assert.Equal(46, Wire.RegisterSize);
        Assert.Equal(14, Wire.LookupIdSize);
        Assert.Equal(6, Wire.RegisterAckSize);
        Assert.Equal(60, Wire.LookupReplyOkSize);
        Assert.Equal(92, Wire.LookupReplyOkMacSize);
        Assert.Equal(27, Wire.PairOfferSize);
        Assert.Equal(59, Wire.PairOfferMacSize);
        Assert.Equal(21, Wire.BindSize);
        Assert.Equal(53, Wire.BindMacSize);
        Assert.Equal(51, Wire.ForwarderHelloSize);
        Assert.Equal(140, Wire.DeviceCertSize);
        Assert.Equal(144, Wire.SessionTicketSize);
        Assert.Equal(15, Wire.NatReplySize);
    }

    [Fact]
    public void AccessKeyAuthRoundTrips()
    {
        byte[] key = TestKeys.HostKey();
        byte[] message = Protocol.AppendAccessKeyAuth(
            Protocol.WriteRegister("123456789", key), Wire.RegisterSize, "deployment-secret", Protocol.NowSeconds());
        Assert.Equal(Wire.RegisterSize + Wire.AuthHeaderSize + Wire.AccessKeyNonceSize + Wire.AccessKeyMacSize,
            message.Length);

        Assert.True(Protocol.TryVerifyAuth(message, Wire.RegisterSize, "deployment-secret", [], out AuthInfo info));
        Assert.Equal(AuthMode.AccessKey, info.Mode);

        Assert.False(Protocol.TryVerifyAuth(message, Wire.RegisterSize, "wrong", [], out _));

        message[20] ^= 1;
        Assert.False(Protocol.TryVerifyAuth(message, Wire.RegisterSize, "deployment-secret", [], out _));

        byte[] stale = Protocol.AppendAccessKeyAuth(Protocol.WriteRegister("123456789", key), Wire.RegisterSize,
            "deployment-secret", Protocol.NowSeconds() - Wire.AuthTimestampSkewSeconds - 10);
        Assert.False(Protocol.TryVerifyAuth(stale, Wire.RegisterSize, "deployment-secret", [], out _));
    }

    [Fact]
    public void AccountAuthRoundTrips()
    {
        (Ed25519PrivateKeyParameters privateKey, byte[] publicKey) = TestKeys.Generate();
        byte[] hostKey = TestKeys.HostKey();
        byte[] tenant = Enumerable.Range(0, 16).Select(i => (byte)(100 + i)).ToArray();
        byte[] cert = TestKeys.BuildCert("123456789", hostKey, tenant, privateKey);
        byte[] message = Protocol.AppendAccountAuth(
            Protocol.WriteRegister("123456789", hostKey), Wire.RegisterSize, cert);

        Assert.True(Protocol.TryVerifyAuth(message, Wire.RegisterSize, "", publicKey, out AuthInfo info));
        Assert.Equal(AuthMode.Account, info.Mode);
        DeviceCertificate? decoded = Protocol.DecodeDeviceCert(info.Payload);
        Assert.NotNull(decoded);
        Assert.Equal("123456789", decoded!.DeviceId);
        Assert.Equal(30, decoded.MaxBitrate);

        message[Wire.RegisterSize + Wire.AuthHeaderSize + 10] ^= 1;
        Assert.False(Protocol.TryVerifyAuth(message, Wire.RegisterSize, "", publicKey, out _));

        byte[] ticket = TestKeys.BuildTicket("123456789", tenant, privateKey);
        byte[] lookup = Protocol.AppendAccountAuth(
            Protocol.WriteLookupId("123456789"), Wire.LookupIdSize, ticket);
        Assert.True(Protocol.TryVerifyAuth(lookup, Wire.LookupIdSize, "", publicKey, out AuthInfo ticketInfo));
        SessionTicket? decodedTicket = Protocol.DecodeSessionTicket(ticketInfo.Payload);
        Assert.NotNull(decodedTicket);
        Assert.Equal("123456789", decodedTicket!.DeviceId);
        Assert.Equal(30, decodedTicket.MaxBitrate);

        Assert.Null(Protocol.DecodeDeviceCert(ticket));
        Assert.Null(Protocol.DecodeSessionTicket(cert));
    }

    [Fact]
    public void TokenAndForwarderHelloMac()
    {
        byte[] token = Encoding.ASCII.GetBytes("0123456789abcdef");
        byte[] mac = Protocol.TokenMac(token, "secret");
        Assert.True(Protocol.VerifyTokenMac(token, mac, "secret"));
        Assert.False(Protocol.VerifyTokenMac(token, mac, "other"));

        byte[] hello = new byte[Wire.ForwarderHelloSize];
        Encoding.ASCII.GetBytes(Wire.Magic, hello);
        hello[4] = (byte)MessageType.ForwarderHello;
        BinaryPrimitives.WriteUInt16BigEndian(hello.AsSpan(5), 47811);
        new byte[] { 203, 0, 113, 9 }.CopyTo(hello.AsSpan(7));
        BinaryPrimitives.WriteUInt64LittleEndian(hello.AsSpan(Wire.ForwarderHelloTimestampOffset),
            Protocol.NowSeconds());
        Protocol.ForwarderHelloMac(hello, "forwarder")
            .CopyTo(hello.AsSpan(Wire.ForwarderHelloMacOffset));
        Assert.True(Protocol.VerifyForwarderHello(hello, "forwarder"));
        hello[7] ^= 1;
        Assert.False(Protocol.VerifyForwarderHello(hello, "forwarder"));
    }

    [Fact]
    public void ForwarderHelloExtensionLayout()
    {
        Assert.Equal(87, Wire.ForwarderHelloExtMinSize);
        Assert.Equal(119, Wire.ForwarderHelloExtMaxSize);
        Assert.True(Wire.ForwarderHelloExtMaxSize < 1200);

        // Same bytes as testForwarderHelloExtension in tests/core_tests.cpp.
        byte[] hello = new byte[91];
        Encoding.ASCII.GetBytes(Wire.Magic, hello);
        hello[4] = (byte)MessageType.ForwarderHello;
        BinaryPrimitives.WriteUInt16BigEndian(hello.AsSpan(5), 0xBAC3);
        new byte[] { 203, 0, 113, 9 }.CopyTo(hello.AsSpan(7));
        BinaryPrimitives.WriteUInt64LittleEndian(hello.AsSpan(Wire.ForwarderHelloTimestampOffset),
            Protocol.NowSeconds());
        Protocol.ForwarderHelloMac(hello.AsSpan(0, Wire.ForwarderHelloSize), "forwarder")
            .CopyTo(hello.AsSpan(Wire.ForwarderHelloMacOffset));
        new byte[] { 1, 0x01, 0x02, 4, (byte)'s', (byte)'h', (byte)'-', (byte)'1' }
            .CopyTo(hello.AsSpan(Wire.ForwarderHelloSize));
        Protocol.ForwarderHelloExtMac(hello, "forwarder").CopyTo(hello.AsSpan(59));

        // Old masters read only the first 51 bytes, which still verify.
        Assert.True(Protocol.VerifyForwarderHello(hello, "forwarder"));
        Assert.True(Protocol.TryReadForwarderHelloExt(hello, "forwarder", out ushort pairs, out string region));
        Assert.Equal(0x0102, pairs);
        Assert.Equal("sh-1", region);

        Assert.False(Protocol.TryReadForwarderHelloExt(hello, "other", out _, out _));
        Assert.False(Protocol.TryReadForwarderHelloExt(hello.AsSpan(0, 90), "forwarder", out _, out _));
        Assert.False(Protocol.TryReadForwarderHelloExt(hello.AsSpan(0, Wire.ForwarderHelloSize), "forwarder",
            out _, out _));
        hello[Wire.ForwarderHelloSize + 4] = (byte)' ';
        Protocol.ForwarderHelloExtMac(hello, "forwarder").CopyTo(hello.AsSpan(59));
        Assert.False(Protocol.TryReadForwarderHelloExt(hello, "forwarder", out _, out _));
        hello[Wire.ForwarderHelloSize] = 2;
        Assert.False(Protocol.TryReadForwarderHelloExt(hello, "forwarder", out _, out _));
    }

    [Fact]
    public void LookupReplyLayout()
    {
        byte[] token = new byte[Wire.TokenSize];
        byte[] mac = new byte[Wire.RelayTokenMacSize];
        byte[] ip = [203, 0, 113, 7];
        byte[] port = [0xB8, 0x23];
        byte[] host = TestKeys.HostKey();

        byte[] reply = Protocol.WriteLookupReplyOk(token, mac, ip, port, host);
        Assert.Equal(Wire.LookupReplyOkMacSize, reply.Length);
        Assert.Equal((byte)ReplyStatus.Ok, reply[5]);
        Assert.Equal(0xB8, reply[6 + Wire.TokenSize + Wire.RelayTokenMacSize + 4]);

        byte[] legacy = Protocol.WriteLookupReplyOk(token, null, ip, port, host);
        Assert.Equal(Wire.LookupReplyOkSize, legacy.Length);
    }
}
