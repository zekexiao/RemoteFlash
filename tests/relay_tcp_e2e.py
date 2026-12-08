import subprocess
import time

from relay_test_support import (
    DEFAULT_FORWARDER_PORT as FORWARDER_PORT, DEFAULT_MASTER_PORT as MASTER_PORT,
    connect, frame, read_record, relay_fixture, start_forwarder, start_master,
)

MAGIC = b'TFR3'
REGISTER, REGISTER_ACK, LOOKUP, REPLY, PAIROFFER, BIND = 1, 2, 3, 4, 9, 10
ID = b'123456789'
KEY = bytes(range(32))


def bind(token):
    return frame(MAGIC + bytes([BIND]) + token)


def main():
    with relay_fixture("relay-tcp") as (bin_dir, temp, stack):
        start_master(stack, bin_dir, temp, stderr=None)
        start_forwarder(stack, bin_dir, stderr=None)

        host = stack.enter_context(connect(MASTER_PORT))
        host.sendall(frame(MAGIC + bytes([REGISTER]) + ID + KEY))
        ack = read_record(host)
        assert ack[:5] == MAGIC + bytes([REGISTER_ACK]) and ack[5] == 0, ack.hex()
        print('tcp register ok')

        # Wait for the forwarder's TCP announcement before pairing.
        lookup = frame(MAGIC + bytes([LOOKUP]) + ID)
        deadline = time.monotonic() + 8
        while time.monotonic() < deadline:
            cli = stack.enter_context(connect(MASTER_PORT))
            cli.sendall(lookup)
            r = read_record(cli)
            if r[4] == REPLY and r[5] == 0:
                break
            cli.close()
            time.sleep(0.3)
        else:
            raise SystemExit('lookup never succeeded (no tcp forwarder?)')
        assert r[:5] == MAGIC + bytes([REPLY]) and r[5] == 0
        token = r[6:22]
        print('lookup ok, token', token.hex()[:16], '...')

        # host receives the PairOffer push on its registration connection
        offer = read_record(host)
        assert offer[4] == PAIROFFER and offer[5:21] == token, offer.hex()
        print('pair offer pushed on tcp registration channel')

        # two outbound connections to the forwarder, Bind then echo
        f1 = stack.enter_context(connect(FORWARDER_PORT))
        f1.sendall(bind(token))
        f2 = stack.enter_context(connect(FORWARDER_PORT))
        f2.sendall(bind(token))
        f1.sendall(frame(b'\x01hello-through-relay'))
        got = read_record(f2)
        assert got == b'\x01hello-through-relay', got
        f2.sendall(frame(b'\x02back-again'))
        got = read_record(f1)
        assert got == b'\x02back-again', got
        print('tcp forwarding works both ways')

        # third connection with the same token must be rejected (closed)
        f3 = stack.enter_context(connect(FORWARDER_PORT))
        f3.sendall(bind(token))
        try:
            data = f3.recv(10)
            assert data == b'', 'third conn not closed'
            print('third connection rejected')
        except socket.timeout:
            raise SystemExit('third connection was not rejected')

        # closing one side must close the other
        f1.close()
        data = f2.recv(10)
        assert data == b'', 'peer not closed'
        print('paired teardown works')
        print('RELAY TCP E2E PASS')


if __name__ == '__main__':
    main()
