#!/bin/bash
# Build the mitra-head firmware inside the IDF 6.1 container on a Linux volume (the Windows bind mount was too slow).
# Backup build (the normal one is ESP-IDF in VS Code, see mitra/README.md). Run from C:/MitraLearn/xiaozhi:
#   docker run --rm -v C:/MitraLearn/xiaozhi:/host -v xiaozhi-src:/src -v xiaozhi-ccache:/ccache espressif/idf:release-v6.1 #     bash /host/xiaozhi-esp32/mitra/docker_build.sh
# /host = C:/MitraLearn/xiaozhi (source in xiaozhi-esp32/, output to out/), /src = docker volume xiaozhi-src.
set -e
. $IDF_PATH/export.sh >/dev/null 2>&1
git config --global --add safe.directory '*'
mkdir -p /src/xiaozhi-esp32 /host/out
# sync the source (no build output, keep managed components already in the volume)
cd /host/xiaozhi-esp32
tar --exclude=./build --exclude=./managed_components --exclude=./.git -cf - . | (cd /src/xiaozhi-esp32 && tar -xf -)
cd /src/xiaozhi-esp32
export CCACHE_DIR=/ccache
# Wake word "Hey Kira" (user 2026-11-28): a trained WakeNet9 model (the text-based MultiNet "Hey Robot" / "Hey Bandhu"
# never triggered on the head).
time python3 scripts/build.py mitra-head --wake-word wn9_heykira_tts3 2>&1 | tail -40
grep -E "^CONFIG_(USE_[A-Z]*_WAKE_WORD|SR_WN_[A-Z0-9_]*)=" sdkconfig
(cd build && python -m esptool --chip esp32s3 merge-bin -o merged-binary.bin -f raw @flash_args >/dev/null)
cp -v build/merged-binary.bin /host/out/mitra-head-merged.bin 2>/dev/null || true
cp -v build/xiaozhi.bin /host/out/ 2>/dev/null || true
cp -v build/generated_assets.bin /host/out/ 2>/dev/null || true
ls -la build/*.bin releases 2>/dev/null | head
