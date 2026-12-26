"""Loopback integration tests. Each mode uses independent temporary data."""
import socket
import struct
import subprocess
import sys
import tempfile
import time
from contextlib import contextmanager, ExitStack
from pathlib import Path


class Peer:
    def __init__(self, addr, small=False):
        self.sock = socket.socket()
        self.sock.settimeout(10)
        if small:
            self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 8192)
        self.sock.connect(addr)
        self.reader = self.sock.makefile("rb")

    def close(self):
        self.reader.close()
        self.sock.close()

    def send(self, data):
        self.sock.sendall(data)

    def expect(self, value):
        data = self.reader.readline()
        assert data == value + b"\n", (data[:80], value[:80])

    def check(self, cmd, value):
        self.send(cmd + b"\n")
        self.expect(value)

    def stats(self):
        self.send(b"STATS\n")
        return dict(pair.split("=") for pair in self.reader.readline().decode().split())


@contextmanager
def server(path, mode, *args):
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        addr = probe.getsockname()
    cmd = [sys.argv[1], "--ip", addr[0], "--port", str(addr[1]), "--rdb", str(path), *args]
    if mode == "ET":
        cmd.append("--et")
    if "--valgrind" in sys.argv:
        cmd = ["valgrind", "--leak-check=full", "--errors-for-leak-kinds=all",
               "--error-exitcode=97", *cmd]
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE)
    try:
        with ExitStack() as stack:
            def connect(small=False):
                c = Peer(addr, small)
                stack.callback(c.close)
                return c
            startup = []
            for line in proc.stdout:
                startup.append(line)
                if b"Waiting for client" in line:
                    break
            assert ("epoll " + mode).encode() in b"".join(startup), startup
            yield connect
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
            raise
        proc.stdout.close()
    assert proc.returncode == 0


def run(mode, root):
    path = root / "dump.rdb"
    with server(path, mode) as connect:
        a, b, c = connect(), connect(), connect()
        a.check(b"SET course Linux", b"OK")
        for peer in (b, c):
            peer.check(b"GET course", b"Linux")
        a.send(b"SET user al")
        b.check(b"SET city shanghai", b"OK")
        c.check(b"GET user", b"(nil)")
        a.send(b"ice\n")
        a.expect(b"OK")
        c.check(b"GET user", b"alice")
        c.check(b"GET city", b"shanghai")
        assert c.stats()["active_conns"] == "3"
        b.send(b"SET city broken")
        b.sock.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
        b.close()
        for _ in range(100):
            stats = c.stats()
            if stats["active_conns"] == "2":
                break
            time.sleep(.01)
        assert (stats["total_conns"], stats["total_disconnects"], stats["active_conns"]) == ("3","1","2")
        a.check(b"SET status running", b"OK")
        c.check(b"GET status", b"running")
        print(mode, "PASS shared keys, partial frames and reset: active=2 total=3 disconnected=1")

        value = b"x" * 8000
        a.check(b"SET big " + value, b"OK")
        slow = connect(True)
        slow.send(b"GET big\n" * 1200)
        slow.sock.shutdown(socket.SHUT_WR)
        time.sleep(.1)
        c.check(b"GET city", b"shanghai")
        for _ in range(1200):
            slow.expect(value)
        assert slow.reader.read(1) == b""
        print(mode, "PASS slow reader + half-close: 1200 x 8001 bytes verified")

        # Abort while there are still replies queued. Other clients must survive.
        aborted = connect(True)
        aborted.send(b"GET big\n" * 1200)
        aborted.expect(value)
        aborted.sock.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
        aborted.close()
        for _ in range(100):
            if c.stats()["active_conns"] == "2":
                break
            time.sleep(.01)
        else:
            raise AssertionError("reset during output left a stale connection")
        a.check(b"GET city", b"shanghai")
        print(mode, "PASS reset during response and connection cleanup")

        peers = [connect() for _ in range(32)]
        before = int(c.stats()["total_reqs"])
        for i, peer in enumerate(peers):
            peer.send(b"".join(f"SET k{i} v{j}\nGET k{i}\n".encode() for j in range(100)))
        for peer in peers:
            for j in range(100):
                peer.expect(b"OK")
                peer.expect(f"v{j}".encode())
        assert int(c.stats()["total_reqs"]) - before == 6401  # includes initial STATS
        print(mode, "PASS 32 simultaneous pipelines, 6400 ordered replies")
        a.send(b"SAVE\n")
        assert a.reader.readline().startswith(b"Background saving started")
        c.check(b"GET status", b"running")

    aof = str(root / "appendonly.aof")
    with server(path, mode, "--aof-file", aof, "--timeout", "1") as connect:
        idle, active = connect(), connect()
        for key, val in [(b"user", b"alice"), (b"city", b"shanghai"), (b"status", b"running")]:
            active.check(b"GET " + key, val)
        for i in range(32):
            active.check(f"GET k{i}".encode(), b"v99")
        for _ in range(5):
            time.sleep(.25)
            active.check(b"GET course", b"Linux")
        idle.expect(b"ERR connection idle timeout")
        assert idle.reader.read(1) == b""
        active.check(b"SET status restored", b"OK")
        active.check(b"DEL city", b"OK")
    with server(path, mode, "--aof-file", aof) as connect:
        peer = connect()
        peer.check(b"GET status", b"restored")
        peer.check(b"GET city", b"(nil)")
    print(mode, "PASS isolated timeout, RDB restart and AOF update/delete replay")


for trigger in ("LT", "ET"):
    with tempfile.TemporaryDirectory() as directory:
        run(trigger, Path(directory))
