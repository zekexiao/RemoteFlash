import os
import socket
import subprocess
import sys
import tempfile
import time
from contextlib import ExitStack

from relay_test_support import frame, read_record, stop_process, wait_port

MAGIC = b'TFR3'
REGISTER, REGISTER_ACK, LOOKUP, REPLY, PAIROFFER, BIND = 1, 2, 3, 4, 9, 10
ID = b'123456789'
KEY = bytes(range(32))
MASTER_PORT = 47810
FORWARDER_PORT = 47811


def connect(port):
    return socket.create_connection(('127.0.0.1', port), timeout=5)


def bind(token):
    return frame(MAGIC + bytes([BIND]) + token)


def main():
    # Optional argument: the directory holding the relay binaries (CTest passes
    # it); defaults to the win-release preset output.
    here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    bin_dir = sys.argv[1] if len(sys.argv) > 1 else os.path.join(here, 'build', 'win-release', 'bin')
    exe = '.exe' if os.name == 'nt' else ''
    master_exe = os.path.join(bin_dir, 'master', 'remoteflash_master' + exe)
    if not os.path.exists(master_exe):
        master_exe = os.path.join(bin_dir, 'remoteflash_master' + exe)

    with tempfile.TemporaryDirectory(prefix='rf-relay-tcp-') as temp, ExitStack() as stack:
        master = subprocess.Popen(
            [master_exe, '--state-file', os.path.join(temp, 'master.state'), '--admin-addr', ''],
            stdout=subprocess.DEVNULL,
        )
        stack.callback(stop_process, master)
        wait_port(MASTER_PORT, master)
        fwd = subprocess.Popen(
            [os.path.join(bin_dir, 'remoteflash_forwarder' + exe), '--master', '127.0.0.1',
             '--advertise-ip', '127.0.0.1'],
            stdout=subprocess.DEVNULL,
        )
        stack.callback(stop_process, fwd)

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
