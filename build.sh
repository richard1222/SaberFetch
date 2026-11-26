#!/bin/bash
# SaberFetch build: host tests first, then the PS3 package.
exec > /mnt/c/Users/nevin/Downloads/saberfetch-build.log 2>&1
cd /mnt/c/Users/nevin/Downloads/Apps/SaberFetch || exit 1
echo "=== HOST TESTS ==="
make host-test 2>&1 | tail -15
echo "=== ENGINE LIVE TEST ==="
bash tests/run_engine_test.sh 2>&1 | tail -12
echo "=== BUILD PKG ==="
make pkg 2>&1 | tail -30
echo "=== RESULT ==="
ls -la saberfetch.pkg
sha256sum saberfetch.pkg
echo "=== BUILD SCRIPT DONE ==="
