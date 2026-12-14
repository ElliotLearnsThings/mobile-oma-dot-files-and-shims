#!/bin/sh
# Build the wvkbd popup fix preload into /opt/omamango/lib.
set -e
cd "$(dirname "$0")"
mkdir -p ../../lib
gcc -O2 -fPIC -shared -Wall -o ../../lib/libwvkbd-popupfix.so popupfix.c -ldl -lwayland-client
