#!/usr/bin/env bash
set -euo pipefail

SRV="${1:-./bin/miniredis-server}"
CLI="${2:-./bin/miniredis-client}"
PORT=$(python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1])')

WORKDIR=$(mktemp -d)

RDB="$WORKDIR/dump.rdb"
AOF="$WORKDIR/appendonly.aof"
SRV_PID=""

cleanup() {
    if [ -n "$SRV_PID" ] && kill -0 "$SRV_PID" 2>/dev/null; then
        kill -TERM "$SRV_PID" 2>/dev/null || true
        wait "$SRV_PID" 2>/dev/null || true
    fi
    rm -rf "$WORKDIR"
}
trap cleanup EXIT

wait_for_port() {
    local port="$1"
    for _ in $(seq 1 60); do
        if ! kill -0 "$SRV_PID" 2>/dev/null; then
            cat "$WORKDIR"/*.log >&2
            return 1
        fi
        if ss -ltnp "sport = :$port" | grep -q "pid=$SRV_PID,"; then
            return 0
        fi
        sleep 0.05
    done
    return 1
}

echo "=== [Lab 3 Test 1-5 + Optional 1 & 3] Server, Persistent Client, Disconnect & STATS ==="
"$SRV" --ip 127.0.0.1 --port "$PORT" --rdb "$RDB" > "$WORKDIR/srv1.log" 2>&1 &
SRV_PID=$!
wait_for_port "$PORT"

OUT1=$(printf "SET name Alice\nGET name\nGET not_exist\nSET course Linux\nGET course\nUNKNOWN cmd\nDEL name\nGET name\nEXIT\n" | "$CLI" 127.0.0.1 "$PORT")
EXP1=$(printf "OK\nAlice\n(nil)\nOK\nLinux\nERR unknown command\nOK\n(nil)\nBye!\n")
if [ "$OUT1" != "$EXP1" ]; then
    echo "FAIL Client 1:"
    diff -u <(printf "%s\n" "$EXP1") <(printf "%s\n" "$OUT1") || true
    exit 1
fi
echo "PASS: Client 1 multi-command session + disconnect handled"

# Second client connects after first client disconnected -> verifies shared state + STATS
OUT2=$(printf "GET course\nSET lab three\nSTATS\nSAVE\nEXIT\n" | "$CLI" 127.0.0.1 "$PORT")
echo "$OUT2" | grep -q "^Linux$"
echo "$OUT2" | grep -q "^active_conns=1 total_conns=2 total_disconnects=1 total_reqs=11 success_reqs=10 failed_reqs=1 keys=2$"
echo "$OUT2" | grep -q "Background saving started"
echo "PASS: Client 2 connected after Client 1 disconnected; STATS & SAVE verified"

# Wait briefly for bgsave child, then stop server gracefully via SIGTERM
sleep 0.3
kill -TERM "$SRV_PID"
wait "$SRV_PID"
SRV_PID=""

echo "=== [Lab 3 Test 7] Network + Persistence Integration Across Server Restart ==="
"$SRV" --ip 127.0.0.1 --port "$PORT" --rdb "$RDB" > "$WORKDIR/srv2.log" 2>&1 &
SRV_PID=$!
wait_for_port "$PORT"

OUT3=$(printf "GET course\nGET lab\nEXIT\n" | "$CLI" 127.0.0.1 "$PORT")
EXP3=$(printf "Linux\nthree\nBye!\n")
if [ "$OUT3" != "$EXP3" ]; then
    echo "FAIL Restart recovery over TCP: $OUT3"
    exit 1
fi
echo "PASS: Network writes persisted via SAVE and recovered across server restart"

echo "=== [Lab 3 Test 8] TCP Byte-Stream Framing: Split Packet, Sticky Packets & Oversized Line ==="
python3 - "$PORT" <<'PY'
import socket, sys, time

port = int(sys.argv[1])

def recv_lines(sock, count):
    buf = b""
    lines = []
    sock.settimeout(3.0)
    while len(lines) < count:
        chunk = sock.recv(4096)
        if not chunk:
            break
        buf += chunk
        while b"\n" in buf:
            line, buf = buf.split(b"\n", 1)
            lines.append(line.decode())
    return lines

# 1) Split packet (send 2 bytes at a time)
s = socket.create_connection(("127.0.0.1", port), timeout=3.0)
cmd = b"SET split_key split_value_ok\n"
for i in range(0, len(cmd), 2):
    s.sendall(cmd[i:i+2])
    time.sleep(0.01)
assert recv_lines(s, 1) == ["OK"], "split packet SET failed"

# 2) Sticky / coalesced packets in one sendall()
s.sendall(b"SET p1 v1\nSET p2 v2\nGET split_key\nGET p1\nGET p2\nEXIT\n")
res = recv_lines(s, 6)
assert res == ["OK", "OK", "split_value_ok", "v1", "v2", "Bye!"], f"sticky mismatch: {res}"
s.close()

# 3) Oversized request (> 8192 bytes without '\n')
s2 = socket.create_connection(("127.0.0.1", port), timeout=3.0)
s2.sendall(b"SET big " + b"x" * 9000 + b"\n")
res2 = recv_lines(s2, 1)
assert res2 == ["ERR request line too long"], f"oversize mismatch: {res2}"
s2.close()

# 4) Next healthy client still works
s3 = socket.create_connection(("127.0.0.1", port), timeout=3.0)
s3.sendall(b"GET p2\nEXIT\n")
assert recv_lines(s3, 2) == ["v2", "Bye!"]
s3.close()
print("PASS: Split packet, sticky/pipelined packets, and oversized line framing verified!")

# A bad frame must produce one error, leave the original key intact and resync.
with socket.create_connection(("127.0.0.1", port), timeout=3) as s:
    s.sendall(b"SET p1 two words\nSET p1 x\ty\nSET p1 x\0y\n\nGET\nGET p1\r\n")
    replies = recv_lines(s, 6)
    assert len(replies) == 6 and all(r.startswith("ERR ") for r in replies[:5]), replies
    assert replies[5] == "v1", replies
    s.sendall(b"SET p1 incomplete")  # EOF without LF must not apply a write.
with socket.create_connection(("127.0.0.1", port), timeout=3) as s:
    s.sendall(b"GET p1\nEXIT\n")
    assert recv_lines(s, 2) == ["v1", "Bye!"]
print("PASS: Invalid frames, CRLF and disconnect during an incomplete request")
PY

kill -TERM "$SRV_PID"
wait "$SRV_PID"
SRV_PID=""

echo "=== [Lab 3 Optional 2] Client Idle Timeout ==="
"$SRV" --ip 127.0.0.1 --port "$PORT" --rdb "$RDB" --timeout 1 > "$WORKDIR/srv_to.log" 2>&1 &
SRV_PID=$!
wait_for_port "$PORT"

python3 - "$PORT" <<'PY'
import socket, sys, time
port = int(sys.argv[1])
s = socket.create_connection(("127.0.0.1", port), timeout=4.0)
time.sleep(1.4)
data = s.recv(1024)
assert b"ERR connection idle timeout" in data, f"expected timeout msg, got {data!r}"
assert s.recv(1024) == b""
s.close()

# Verify server continues accepting new client after timeout drop
s2 = socket.create_connection(("127.0.0.1", port), timeout=2.0)
s2.sendall(b"GET course\nEXIT\n")
resp = b""
while not resp.endswith(b"Bye!\n"):
    c = s2.recv(1024)
    if not c: break
    resp += c
assert resp == b"Linux\nBye!\n", f"got {resp!r}"
s2.close()
print("PASS Optional 2: Idle client timed out cleanly; server remained available!")
PY

kill -TERM "$SRV_PID"
wait "$SRV_PID"
SRV_PID=""

echo "=== [Lab 3] Autosave while the current connection is idle ==="
"$SRV" --ip 127.0.0.1 --port "$PORT" --rdb "$WORKDIR/auto.rdb" --autosave 1 > "$WORKDIR/auto.log" 2>&1 &
SRV_PID=$!
wait_for_port "$PORT"
python3 - "$PORT" "$WORKDIR/auto.rdb" <<'PY'
import pathlib, socket, sys, time
with socket.create_connection(("127.0.0.1", int(sys.argv[1])), timeout=3) as s:
    stream = s.makefile("rb")
    s.sendall(b"SET version old\nSAVE\nSET version current\n")
    assert stream.readline() == b"OK\n"
    assert stream.readline().startswith(b"Background saving started")
    assert stream.readline() == b"OK\n"
    path = pathlib.Path(sys.argv[2])
    for _ in range(60):
        if path.exists() and b"current" in path.read_bytes():
            break
        time.sleep(0.05)
    else:
        raise AssertionError("idle autosave missed the post-SAVE write")
    s.sendall(b"GET version\n")
    assert stream.readline() == b"current\n"
print("PASS: Post-SAVE write persisted while client stayed connected and idle")
PY
kill -TERM "$SRV_PID"
wait "$SRV_PID"
SRV_PID=""

if [ "$#" -ge 4 ]; then
    echo "=== [Lab 3 Test 8] Forced short reads and writes on both endpoints ==="
    "$3" --ip 127.0.0.1 --port "$PORT" --rdb "$WORKDIR/short.rdb" > "$WORKDIR/short.log" 2>&1 &
    SRV_PID=$!
    wait_for_port "$PORT"
    python3 - "$4" "$PORT" <<'PY'
import subprocess, sys
value = b"x" * 8185  # "SET k " + value + LF = 8192 bytes
commands = b"SET k " + value + b"\nGET k\nSET k Bye!\nGET k\nGET missing\nquit\n"
out = subprocess.check_output([sys.argv[1], "127.0.0.1", sys.argv[2]], input=commands, timeout=8)
assert out == b"OK\n" + value + b"\nOK\nBye!\n(nil)\nBye!\n", len(out)
print("PASS: 8192-byte frame, 8185-byte value and literal Bye! (read <= 31, write <= 17)")
PY
    kill -TERM "$SRV_PID"
    wait "$SRV_PID"
    SRV_PID=""
fi

echo "=== [Lab 3 Valgrind] Memory Leak Check on Server & Client ==="
valgrind --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=all --error-exitcode=1 \
    "$SRV" --ip 127.0.0.1 --port "$PORT" --rdb "$RDB" --aof --aof-file "$AOF" > "$WORKDIR/vg_srv.log" 2>&1 &
SRV_PID=$!
wait_for_port "$PORT"

printf "SET vg_k vg_v\nGET vg_k\nSAVE\nSTATS\nEXIT\n" | \
    valgrind --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=all --error-exitcode=1 \
    "$CLI" 127.0.0.1 "$PORT" > /dev/null

sleep 0.3
kill -TERM "$SRV_PID"
wait "$SRV_PID"
SRV_PID=""
echo "PASS Valgrind: 0 errors, 0 leaked bytes on both miniredis-server and miniredis-client!"
