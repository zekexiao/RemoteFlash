import socket, struct, subprocess, time, sys, os, tempfile

def frame(rec: bytes) -> bytes:
    return struct.pack('<H', len(rec)) + rec

def read_record(s: socket.socket) -> bytes:
    hdr = s.recv(2)
    while len(hdr) < 2:
        more = s.recv(2 - len(hdr))
        if not more: raise EOFError('eof in header')
        hdr += more
    (n,) = struct.unpack('<H', hdr)
    data = b''
    while len(data) < n:
        more = s.recv(n - len(data))
        if not more: raise EOFError('eof in body')
        data += more
    return data

MAGIC = b'TFR3'
REGISTER, LOOKUP, REPLY, PAIROFFER, BIND = 1, 3, 4, 9, 10
id9 = b'123456789'
key = bytes(range(32))

def reg(conn): return frame(MAGIC + bytes([REGISTER]) + id9 + key)
def lookup(): return frame(MAGIC + bytes([LOOKUP]) + id9)
def bind(tok): return frame(MAGIC + bytes([BIND]) + tok)

# Optional argument: the directory holding the relay binaries (CTest passes
# it); defaults to the win-release preset output.
here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
bin_ = sys.argv[1] if len(sys.argv) > 1 else os.path.join(here, 'build', 'win-release', 'bin')
exe = '.exe' if os.name == 'nt' else ''
state_file = os.path.join(tempfile.gettempdir(), 'rf-relay-tcp-e2e.state')
try:
    os.remove(state_file)
except OSError:
    pass
master_exe = os.path.join(bin_, 'master', 'remoteflash_master' + exe)
if not os.path.exists(master_exe):
    master_exe = os.path.join(bin_, 'remoteflash_master' + exe)
master = subprocess.Popen([master_exe,
                           '--state-file', state_file, '--admin-addr', ''],
                          stdout=subprocess.DEVNULL)
fwd = subprocess.Popen([os.path.join(bin_, 'remoteflash_forwarder' + exe), '--master', '127.0.0.1',
                        '--advertise-ip', '127.0.0.1'], stdout=subprocess.DEVNULL)
try:
    time.sleep(1.0)
    host = socket.create_connection(('127.0.0.1', 47810), timeout=5)
    host.sendall(reg(host))
    ack = read_record(host)
    assert ack[:5] == MAGIC + bytes([2]) and ack[5] == 0, ack.hex()
    print('tcp register ok')

    # forwarder registered to master via TCP within its 5s heartbeat
    t0 = time.time()
    while time.time() - t0 < 8:
        time.sleep(0.3)
        cli = socket.create_connection(('127.0.0.1', 47810), timeout=5)
        cli.sendall(lookup())
        r = read_record(cli)
        if r[4] == REPLY and r[5] == 0:
            break
        cli.close()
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
    f1 = socket.create_connection(('127.0.0.1', 47811), timeout=5)
    f1.sendall(bind(token))
    f2 = socket.create_connection(('127.0.0.1', 47811), timeout=5)
    f2.sendall(bind(token))
    f1.sendall(frame(b'\x01hello-through-relay'))
    got = read_record(f2)
    assert got == b'\x01hello-through-relay', got
    f2.sendall(frame(b'\x02back-again'))
    got = read_record(f1)
    assert got == b'\x02back-again', got
    print('tcp forwarding works both ways')

    # third connection with the same token must be rejected (closed)
    f3 = socket.create_connection(('127.0.0.1', 47811), timeout=5)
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
finally:
    master.terminate(); fwd.terminate()
