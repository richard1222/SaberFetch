#!/bin/bash
# Verify the built package: SFO identity + contents.
cd /mnt/c/Users/nevin/Downloads/Apps/SaberFetch || exit 1
echo "--- PARAM.SFO strings ---"
strings build/pkg/PARAM.SFO | grep -E "DWNL00001|SaberFetch|01.00" | sort -u
echo "--- package tree ---"
find build/pkg -type f | sort
echo "--- pkg ---"
ls -la saberfetch.pkg
sha256sum saberfetch.pkg
echo "--- VERIFY DONE ---"
