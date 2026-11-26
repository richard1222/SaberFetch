#!/bin/bash
cd /mnt/c/Users/nevin/Downloads/Apps/SaberFetch
ls -la --time-style=full-iso src/main.c build/main.o src/download.c build/download.o saberfetch.pkg
bash verify.sh
