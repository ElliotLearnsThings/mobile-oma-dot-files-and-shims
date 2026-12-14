#!/bin/sh
# Builds the omagbm shim for wlroots 0.20 / mangowm (launcher allocator, RGBA rewrite, no damage hook,
# wl_touch layer from touch.c, included by omagbm.c) into ${OUT:-../../libomagbm-wlr-new.so}; nothing is installed.
# The running test build libomagbm-wlr.so is not touched unless OUT is set to it explicitly.
set -e
cd "$(dirname "$0")"
OUT=${OUT:-../../libomagbm-wlr-new.so}
gcc -O2 -fPIC -fvisibility=hidden -Wall -Wno-unused-function $(pkg-config --cflags libdrm wlroots-0.20) -c omagbm.c -o omagbm.o
gcc -O2 -fPIC -fvisibility=hidden -c oma-buffer-allocator-v1-protocol.c -o omaproto.o
gcc -shared -o "$OUT" omagbm.o omaproto.o -lvulkan -ldl -lwayland-client -lm -pthread
rm -f omagbm.o omaproto.o
