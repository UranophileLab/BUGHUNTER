#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUGHUNT="$ROOT_DIR/bughunt"
export ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=0}"

if [ ! -x "$BUGHUNT" ]; then
    echo "Error: $BUGHUNT not found or not executable"
    exit 1
fi

TMP_REPO="$(mktemp -d /tmp/bughunt_test_repo_XXXXXX)"
trap 'rm -rf "$TMP_REPO"' EXIT

cp "$ROOT_DIR/tests/samples/"* "$TMP_REPO/"
git -C "$TMP_REPO" init -q
git -C "$TMP_REPO" config user.email "test@example.com"
git -C "$TMP_REPO" config user.name "Test"
git -C "$TMP_REPO" add .
git -C "$TMP_REPO" commit -q -m "test samples"

echo "[1/4] Testing ./bughunt file://<git_repo> ..."
set +e
OUT="$("$BUGHUNT" --no-color "file://$TMP_REPO")"
RC=$?
set -e

if [ "$RC" -ne 10 ]; then
    echo "Expected exit code 10 for buggy repo, got $RC"
    echo "$OUT"
    exit 1
fi

expected_rules=(
    "BH-SEC-001"
    "BH-SEC-002"
    "BH-SEC-003"
    "BH-SEC-004"
    "BH-SEC-005"
    "BH-SEC-006"
    "BH-SEC-010"
    "BH-MEM-001"
    "BH-MEM-002"
    "BH-MEM-003"
    "BH-MEM-004"
    "BH-MEM-005"
    "BH-MEM-006"
    "BH-MEM-007"
    "BH-NULL-001"
    "BH-BUF-001"
    "BH-BUF-003"
    "BH-INT-001"
    "BH-INT-002"
    "BH-INT-004"
    "BH-LOG-001"
    "BH-LOG-002"
    "BH-LOG-004"
    "BH-LOG-005"
    "BH-AND-001"
    "BH-AND-002"
    "BH-AND-003"
    "BH-AND-004"
    "BH-AND-005"
    "BH-JKT-001"
    "BH-JKT-002"
    "BH-JKT-003"
    "BH-JKT-004"
    "BH-JKT-005"
    "BH-JKT-006"
    "BH-JKT-007"
    "BH-JKT-008"
    "BH-JKT-009"
    "BH-JKT-010"
    "BH-JKT-011"
    "BH-JKT-012"
    "BH-JKT-013"
)

for rule in "${expected_rules[@]}"; do
    if ! grep -q "$rule" <<< "$OUT"; then
        echo "FAIL: Expected rule $rule was not reported!"
        echo "$OUT"
        exit 1
    fi
done
echo "  All ${#expected_rules[@]} expected bug rules detected!"

echo "[2/4] Verifying clean.c produces zero false positives ..."
if grep -q "clean\.c" <<< "$OUT"; then
    echo "FAIL: False positive reported in clean.c!"
    grep -n -C 2 "clean\.c" <<< "$OUT"
    exit 1
fi
echo "  clean.c produced 0 false positives!"

echo "[3/4] Testing --json output ..."
set +e
JSON_OUT="$("$BUGHUNT" --json "file://$TMP_REPO")"
JRC=$?
set -e
if [ "$JRC" -ne 10 ]; then
    echo "Expected exit code 10 for --json, got $JRC"
    exit 1
fi
python3 -c 'import json,sys; d=json.load(sys.stdin); assert d["summary"]["total"] > 0 and len(d["findings"]) == d["summary"]["total"]' <<< "$JSON_OUT"
echo "  JSON output valid!"

echo "[4/4] Self-scanning bughunt-cli source with ASan+UBSan ..."
set +e
SELF_OUT="$("$BUGHUNT" --no-color "$ROOT_DIR/src")"
SRC=$?
set -e
echo "  Self-scan exit code: $SRC"
echo "$SELF_OUT" | tail -n 5

echo "ALL TESTS PASSED!"
