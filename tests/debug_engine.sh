#!/bin/bash
# Debug run of the engine test with persistent artifacts.
cd "$(dirname "$0")/.."
export SF_TEST_DEST="/tmp/sf_dbg_dest"
export SF_SRV_LOG="$SF_TEST_DEST/server.log"
rm -rf "$SF_TEST_DEST"; mkdir -p "$SF_TEST_DEST"
python3 tests/range_server.py 18741 &
SRV=$!
sleep 1
./build/test_engine; echo "test exit: $?"
kill $SRV 2>/dev/null
echo "--- fetch.log ---"
cat "$SF_TEST_DEST/fetch.log" 2>/dev/null
echo "--- dest listing ---"
ls -la "$SF_TEST_DEST"
