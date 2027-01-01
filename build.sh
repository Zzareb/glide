#!/bin/bash
# Builds Glide.  ./build.sh sim  -> desktop simulator;  ./build.sh kobo -> ARM binary
# DEPS must hold: mupdf-host/ (built for the desktop), src/mupdf (built for ARM), la-host/, la-arm/, src/FBInk, zcc.
# tools/build-deps.sh creates all of them.
set -e
cd "$(dirname "$0")"; mkdir -p out
DEPS=${DEPS:-$PWD/deps}
COMMON="src/main.c src/app.c src/draw.c src/book.c src/store.c src/stats.c src/input.c"
W="-std=gnu17 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers"
case $1 in
sim) gcc -O1 -g $W $SAN -I$DEPS/mupdf-host/include $COMMON src/plat_sim.c -o out/glide-sim $DEPS/mupdf-host/build/release/libmupdf.a $DEPS/mupdf-host/build/release/libmupdf-third.a $DEPS/la-host/libarchive/libarchive.a -lm ;;
sim-arm) $DEPS/zcc -O2 $W -static -I$DEPS/src/mupdf/include $COMMON src/plat_sim.c -o out/glide-sim-arm $DEPS/src/mupdf/build/release/libmupdf.a $DEPS/src/mupdf/build/release/libmupdf-third.a $DEPS/la-arm/libarchive/libarchive.a -lm ;;
kobo) $DEPS/zcc -O2 -c -w -std=gnu17 -D_GNU_SOURCE -D_REENTRANT=1 -DFBINK_FOR_KOBO -DFBINK_MINIMAL -DFBINK_WITH_DRAW -DFBINK_VERSION='"glide"' -I$DEPS/shim -I$DEPS/src/FBInk $DEPS/src/FBInk/fbink.c -o out/fbink.o
  $DEPS/zcc -O2 $W -static -s -I$DEPS/src/mupdf/include -I$DEPS/src/FBInk $COMMON src/plat_kobo.c out/fbink.o -o out/glide $DEPS/src/mupdf/build/release/libmupdf.a $DEPS/src/mupdf/build/release/libmupdf-third.a $DEPS/la-arm/libarchive/libarchive.a -lm ;;
fake) F="-DFBINK_FOR_KOBO -DFBINK_MINIMAL -DFBINK_WITH_DRAW -D_GNU_SOURCE -D_REENTRANT=1"   # device code on pretend hardware, for tests/device-test.py
  $DEPS/zcc -O1 -c -w -std=gnu17 $F -DFBINK_VERSION='"glide"' -include tests/fakehw.h -I$DEPS/shim -I$DEPS/src/FBInk $DEPS/src/FBInk/fbink.c -o out/fbink-fake.o
  $DEPS/zcc -O1 -c $W -include tests/fakehw.h -I$DEPS/src/mupdf/include -I$DEPS/src/FBInk src/plat_kobo.c -o out/plat-fake.o
  $DEPS/zcc -O1 $W -static -I$DEPS/src/mupdf/include $COMMON tests/fakehw.c out/plat-fake.o out/fbink-fake.o -o out/glide-fake $DEPS/src/mupdf/build/release/libmupdf.a $DEPS/src/mupdf/build/release/libmupdf-third.a $DEPS/la-arm/libarchive/libarchive.a -lm ;;
*) echo "usage: $0 sim|sim-arm|kobo|fake"; exit 1 ;;
esac
ls -la out
