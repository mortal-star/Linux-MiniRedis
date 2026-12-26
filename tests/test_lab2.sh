#!/usr/bin/env bash
set -euo pipefail

BIN="${1:-./bin/miniredis}"
COW_BIN="${2:-./bin/test_cow}"

WORKDIR=$(mktemp -d)
trap 'rm -rf "$WORKDIR"' EXIT

RDB="$WORKDIR/dump.rdb"
AOF="$WORKDIR/appendonly.aof"

echo "=== [Lab 2 Test 1 & 2] Basic Snapshot Save & Restart Recovery ==="
printf "SET name Alice\nSET age 20\nSET city Beijing\nSAVE\nEXIT\n" | "$BIN" --rdb "$RDB" > /dev/null
test -f "$RDB"
test ! -f "$RDB.tmp"

OUT=$(printf "GET name\nGET age\nGET city\nEXIT\n" | "$BIN" --rdb "$RDB")
EXPECTED=$(printf "Alice\n20\nBeijing\nBye!\n")
if [ "$OUT" != "$EXPECTED" ]; then
    echo "FAIL Test 1&2: $OUT"
    exit 1
fi
echo "PASS Test 1 & 2: RDB saved and recovered 3 records; no leftover .tmp"

echo "=== [Lab 2 Test 3 & 5] Update Overwrite + Atomic Rename ==="
printf "SET name Bob\nSAVE\nEXIT\n" | "$BIN" --rdb "$RDB" > /dev/null
test ! -f "$RDB.tmp"
OUT=$(printf "GET name\nGET age\nEXIT\n" | "$BIN" --rdb "$RDB")
EXPECTED=$(printf "Bob\n20\nBye!\n")
if [ "$OUT" != "$EXPECTED" ]; then
    echo "FAIL Test 3: $OUT"
    exit 1
fi
echo "PASS Test 3 & 5: Overwrite snapshot replaced dump.rdb atomically"

echo "=== [Lab 2 Test 4 + Optional 5] Deterministic fork() COW & /proc Observation ==="
"$COW_BIN" "$WORKDIR/cow.rdb"

echo "=== [Lab 2 Test 6 + Optional 4] Missing, Empty, Corrupted(CRC32), Truncated RDB ==="
rm -f "$RDB"
OUT=$(printf "GET name\nEXIT\n" | "$BIN" --rdb "$RDB")
if [ "$OUT" != "$(printf "(nil)\nBye!\n")" ]; then
    echo "FAIL missing RDB should start empty"
    exit 1
fi
echo "PASS 6.1: Missing RDB initializes empty DB"

: > "$RDB"
OUT=$(printf "GET name\nEXIT\n" | "$BIN" --rdb "$RDB" 2>"$WORKDIR/err_empty.log")
grep -q "invalid or empty snapshot header" "$WORKDIR/err_empty.log"
echo "PASS 6.2: Empty 0-byte RDB detected and rejected"

printf "SET safe_key safe_val\nSAVE\nEXIT\n" | "$BIN" --rdb "$RDB" > /dev/null
cp "$RDB" "$WORKDIR/good.rdb"

# Flip one byte in the middle of payload -> triggers CRC32 mismatch
python3 - "$RDB" <<'PY'
import sys
p = sys.argv[1]
data = bytearray(open(p, "rb").read())
data[len(data) // 2] ^= 0xFF
open(p, "wb").write(data)
PY
OUT=$(printf "GET safe_key\nEXIT\n" | "$BIN" --rdb "$RDB" 2>"$WORKDIR/err_crc.log")
grep -q "CRC32 checksum mismatch" "$WORKDIR/err_crc.log"
if [ "$OUT" != "$(printf "(nil)\nBye!\n")" ]; then
    echo "FAIL corrupted RDB leaked partial data!"
    exit 1
fi
echo "PASS 6.3: Corrupted byte detected by CRC32 checksum; partial load rolled back"

# Truncate last 5 bytes
python3 - "$WORKDIR/good.rdb" "$RDB" <<'PY'
import sys
data = open(sys.argv[1], "rb").read()
open(sys.argv[2], "wb").write(data[:-5])
PY
OUT=$(printf "GET safe_key\nEXIT\n" | "$BIN" --rdb "$RDB" 2>"$WORKDIR/err_trunc.log")
grep -q "missing checksum footer\|truncated" "$WORKDIR/err_trunc.log"
if [ "$OUT" != "$(printf "(nil)\nBye!\n")" ]; then
    echo "FAIL truncated RDB leaked partial data!"
    exit 1
fi
echo "PASS 6.4: Truncated RDB detected and rolled back cleanly"

echo "=== [Lab 2 Optional 1 & 2] AOF Append, Truncated-Tail Tolerance & RDB+AOF Hybrid Recovery ==="
rm -f "$RDB" "$AOF"
# Phase 1: Write k1, k2 and SAVE to RDB (both in RDB & AOF)
printf "SET k1 v1\nSET k2 Hello AOF\nSAVE\nEXIT\n" | "$BIN" --rdb "$RDB" --aof --aof-file "$AOF" > /dev/null
# Phase 2: Write k3 and DEL k1 WITHOUT SAVE (only in AOF), plus simulate crash-truncated tail
printf "SET k3 v3\nDEL k1\nEXIT\n" | "$BIN" --rdb "$RDB" --aof --aof-file "$AOF" > /dev/null
printf "SET broken_key partial_without_nl" >> "$AOF"

OUT=$(printf "GET k1\nGET k2\nGET k3\nGET broken_key\nEXIT\n" | "$BIN" --rdb "$RDB" --aof --aof-file "$AOF" 2>"$WORKDIR/aof.log")
grep -q "ignoring incomplete trailing record" "$WORKDIR/aof.log"
EXPECTED=$(printf "(nil)\nHello AOF\nv3\n(nil)\nBye!\n")
if [ "$OUT" != "$EXPECTED" ]; then
    echo "FAIL Hybrid RDB+AOF: $OUT"
    exit 1
fi
echo "PASS Optional 1 & 2: RDB+AOF hybrid recovery + crash-truncated AOF tail ignored!"
printf "SET next ok\nEXIT\n" | "$BIN" --rdb "$RDB" --aof-file "$AOF" >/dev/null
OUT=$(printf "GET broken_key\nGET next\nEXIT\n" | "$BIN" --rdb "$RDB" --aof-file "$AOF")
test "$OUT" = "$(printf '(nil)\nok\nBye!\n')"
cp "$AOF" "$WORKDIR/wrong.aof"
printf X | dd of="$WORKDIR/wrong.aof" bs=1 seek=5 conv=notrunc status=none
if "$BIN" --rdb "$RDB" --aof-file "$WORKDIR/wrong.aof" </dev/null 2>"$WORKDIR/mismatch.log"; then
    echo "FAIL: mismatched AOF accepted"
    exit 1
fi
grep -q 'checkpoint mismatch' "$WORKDIR/mismatch.log"
echo "PASS: second restart after torn AOF, checkpoint mismatch rejected"
if "$BIN" --rdb "$RDB" --aof-file "$RDB.tmp" </dev/null 2>/dev/null; then
    echo "FAIL: AOF and snapshot temporary file must be different"
    exit 1
fi
printf 'SET phase before\nSAVE\nSET phase after\nEXIT\n' | \
    "$BIN" --rdb "$RDB" --aof-file "$AOF" >/dev/null
test "$(printf 'GET phase\n' | "$BIN" --rdb "$RDB")" = before
test "$(printf 'GET phase\n' | "$BIN" --rdb "$RDB" --aof-file "$AOF")" = after
echo "PASS: fork checkpoint separates pending writes from snapshot, conflicting paths rejected"

echo "=== [Lab 2 Optional 3] Auto-Snapshot (--autosave 1) ==="
rm -f "$RDB"
python3 - "$BIN" "$RDB" <<'PY'
import subprocess, time, sys, os
bin_path, rdb_path = sys.argv[1], sys.argv[2]
p = subprocess.Popen([bin_path, "--rdb", rdb_path, "--autosave", "1"],
                     stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
p.stdin.write("SET auto_k auto_v\n")
p.stdin.flush()
time.sleep(1.6)
p.stdin.write("EXIT\n")
p.stdin.flush()
out, err = p.communicate(timeout=5)
assert p.returncode == 0
assert os.path.exists(rdb_path), "autosave did not create dump.rdb"
PY
OUT=$(printf "GET auto_k\nEXIT\n" | "$BIN" --rdb "$RDB")
if [ "$OUT" != "$(printf "auto_v\nBye!\n")" ]; then
    echo "FAIL autosave recovery: $OUT"
    exit 1
fi
echo "PASS Optional 3: Auto-snapshot triggered automatically and recovered cleanly!"

echo "=== [Lab 2 Valgrind] Leak Check on Save + Load + AOF ==="
rm -f "$RDB" "$AOF"
printf "SET v1 a\nSET v2 b c\nSAVE\nSET v3 d\nDEL v1\nEXIT\n" | \
    valgrind --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=all --error-exitcode=1 \
    "$BIN" --rdb "$RDB" --aof --aof-file "$AOF" > /dev/null
printf "GET v1\nGET v2\nGET v3\nEXIT\n" | \
    valgrind --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=all --error-exitcode=1 \
    "$BIN" --rdb "$RDB" --aof --aof-file "$AOF" > /dev/null
echo "PASS Valgrind: 0 errors, 0 leaked bytes across Save, Fork, RDB Load, and AOF Replay!"
