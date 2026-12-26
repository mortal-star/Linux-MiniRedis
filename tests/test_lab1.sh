#!/usr/bin/env bash
set -euo pipefail

BIN="${1:-./bin/miniredis}"
WORKDIR=$(mktemp -d)
trap 'rm -rf "$WORKDIR"' EXIT
RDB_TMP="$WORKDIR/test.rdb"

echo "=== [Lab 1 Test 1-6 + Optional 1 & 2] Functional Verification ==="
ACTUAL=$(printf "SET name Alice\nGET name\nSET name Bob\nGET name\nGET unknown\nSET age 20\nSET city Beijing\nGET name\nGET age\nGET city\nUNKNOWN name\nSET\nGET\nSET description Hello World\nGET description\nDEL name\nGET name\nDEL not_exist\n   \nEXIT\n" | "$BIN" --rdb "$RDB_TMP")

EXPECTED=$(cat <<'EOF'
OK
Alice
OK
Bob
(nil)
OK
OK
Bob
20
Beijing
ERR unknown command
ERR wrong number of arguments for 'SET' command
ERR wrong number of arguments for 'GET' command
OK
Hello World
OK
(nil)
(nil)
Bye!
EOF
)

if [ "$ACTUAL" = "$EXPECTED" ]; then
    echo "PASS: All CLI functional cases matched expected output!"
else
    echo "FAIL: Output mismatch!"
    diff -u <(printf "%s\n" "$EXPECTED") <(printf "%s\n" "$ACTUAL") || true
    exit 1
fi

echo "=== [Lab 1 Valgrind] Checking Memory Leaks (including rehash & DEL & updates) ==="
rm -f "$RDB_TMP"
python3 - <<'PY' | valgrind --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=all --error-exitcode=1 "$BIN" --rdb "$RDB_TMP" > /dev/null
for i in range(200):
    print(f"SET k_{i} v_{i}")
for i in range(0, 200, 2):
    print(f"SET k_{i} updated_value_with_spaces_{i}")
for i in range(0, 200, 3):
    print(f"DEL k_{i}")
for i in range(200):
    print(f"GET k_{i}")
print("EXIT")
PY
rm -f "$RDB_TMP"
echo "PASS: Valgrind reported 0 errors and 0 leaked bytes!"
