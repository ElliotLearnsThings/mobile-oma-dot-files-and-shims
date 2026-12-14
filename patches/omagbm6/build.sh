#!/bin/sh
# Builds libomagbm6.so (omagbm5 + launcher allocator + RGBA rewrite) next to the installed shim; nothing is installed.
set -e
cd "$(dirname "$0")"
gcc -O2 -fPIC -fvisibility=hidden -Wall -Wno-unused-function $(pkg-config --cflags libdrm) -c omagbm.c -o omagbm.o
gcc -O2 -fPIC -fvisibility=hidden -c oma-buffer-allocator-v1-protocol.c -o omaproto.o
g++ -O2 -fPIC -fvisibility=hidden -std=c++23 $(pkg-config --cflags hyprutils pixman-1) -c damage.cpp -o damage.o
g++ -O2 -fPIC -fvisibility=hidden -std=c++23 $(pkg-config --cflags hyprutils pixman-1 aquamarine libdrm) -c ring.cpp -o ring.o
g++ -shared -o libomagbm6.so omagbm.o omaproto.o damage.o ring.o -lvulkan -ldl -lwayland-client $(pkg-config --libs hyprutils)
rm -f omagbm.o omaproto.o damage.o ring.o
