#!/bin/bash
# Live engine test: local Range server + the real engine code.
set -u
cd "$(dirname "$0")/.."
export SF_TEST_DEST="$(mktemp -d)"
export SF_SRV_LOG="$SF_TEST_DEST/server.log"
python3 tests/range_server.py 18741 &
SRV=$!
trap 'kill $SRV 2>/dev/null; rm -rf "$SF_TEST_DEST"' EXIT
sleep 1
./build/test_engine || exit 1
echo "--- server saw ---"
grep -c "Range=bytes=" "$SF_SRV_LOG" | sed 's/^/range requests: /'
grep "Range=bytes=120000-" "$SF_SRV_LOG" >/dev/null && echo "resume Range request confirmed"
