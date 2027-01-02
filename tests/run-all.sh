#!/bin/bash
# Every test, on a generated library.  usage: run-all.sh WORKDIR     Build first: see .github/workflows/build.yml
# Needs out/glide-asan and out/glide-fake, python3, qemu-user-static, busybox-static and root (for the launcher test).
cd "$(dirname "$0")/.."; W=$(mkdir -p "$1" && cd "$1" && pwd); rm -rf "$W"/{lib,one,out}; mkdir -p "$W"/{lib,one,out}; SUDO=; [ "$(id -u)" = 0 ] || SUDO=sudo
python3 tests/make-test-library.py "$W/lib"; python3 tests/make-notes-book.py "$W/lib/Notes.epub"; cp "$W/lib/The Harbour.epub" "$W/one/harbour.epub"
app() { mkdir -p "$W/$1/data"; ln -sfn "$PWD/fonts" "$W/$1/fonts"; }
bad() { grep -m1 'SUMMARY\|runtime error\|BAD RECT\|OVERLAP' "$1"; }
monkey() { # seed
  rm -rf "$W/m$1" "$W/b$1"; app "m$1"; cp -r "$W/lib" "$W/b$1"; [ $(($1 % 3)) = 0 ] && echo rotation=5 >"$W/m$1/data/settings.txt"
  python3 tests/monkey.py "$1" 300 >"$W/m$1.txt"; GLIDE_BOOKS=$W/b$1 GLIDE_SCRIPT=$W/m$1.txt timeout 300 out/glide-asan "$W/m$1" >"$W/m$1.log" 2>&1; rc=$?
  if { [ $rc = 0 ] || [ $rc = 88 ]; } && ! bad "$W/m$1.log"; then echo "ok   random input, seed $1"; else echo "FAIL random input, seed $1 (exit $rc)"; tail -30 "$W/m$1.log"; fi
}
formats() {
  find "$W/lib" -type f ! -path '*/Broken/*' | while read -r f; do
    n=$(basename "$f"); rm -rf "$W/f" "$W/fb"; app f; mkdir "$W/fb"; cp "$f" "$W/fb/"
    printf '%s\n' 'wait 2500' 'tap 180 400' 'wait 1500' next 'wait 900' next 'wait 900' back 'wait 900' 'tap 632 840' 'wait 900' quit >"$W/f.txt"
    if GLIDE_BOOKS=$W/fb GLIDE_SCRIPT=$W/f.txt timeout 120 out/glide-asan "$W/f" >"$W/f.log" 2>&1 && ! bad "$W/f.log" && grep -q '^pos=' "$W"/f/data/books/*; then echo "ok   opens $n"; else echo "FAIL opens $n"; tail -20 "$W/f.log"; fi
  done
}
bash tests/app-test.sh out/glide-asan "$W/app" "$W/one/harbour.epub" fonts >"$W/out/1-app" 2>&1 &
python3 tests/device-test.py out/glide-fake "$W/dev" "$W/one" "$PWD/fonts" >"$W/out/2-device" 2>&1 &
$SUDO bash tests/launcher-test.sh "$W/launch" >"$W/out/3-launcher" 2>&1 &
python3 tests/idle-test.py out/glide-fake "$W/idle" "$W/one" "$PWD/fonts" >"$W/out/7-idle" 2>&1 &
formats >"$W/out/4-formats" 2>&1 &
(for i in 1 2 3; do monkey $i; done) >"$W/out/5-random" 2>&1 &
(for i in 4 5 6; do monkey $i; done) >"$W/out/6-random" 2>&1 &
wait
cat "$W"/out/*
if grep -q '^FAIL\|Traceback\|Error' "$W"/out/* || [ "$(cat "$W"/out/* | grep -c '^ALL PASSED')" != 4 ] || [ "$(cat "$W"/out/* | grep -c 'random input')" != 6 ]; then echo "SOMETHING FAILED"; exit 1; fi
echo "EVERYTHING PASSED"
