#!/bin/bash
# Regression checks in the simulator, one per bug found.  usage: app-test.sh SIM_BINARY WORKDIR EPUB FONTDIR
B=$(realpath "$1"); W=$2; EP=$3; F=$(realpath "$4"); fails=0; rm -rf "$W"; mkdir -p "$W"
fresh() { D=$W/$1; mkdir -p "$D/books" "$D/app"; ln -s "$F" "$D/app/fonts"; cp "$EP" "$D/books/a.epub"; }
run() { GLIDE_TRACE=1 GLIDE_BOOKS=$D/books GLIDE_SCRIPT=/dev/stdin timeout 50 "$B" "$D/app" >"$D/log" 2>&1; echo $? >"$D/rc"; }
ok() { RC=$(cat "$D/rc"); if [ $RC = 0 ] && ! grep -q 'runtime error\|ERROR' "$D/log" && eval "$2"; then echo "ok   $1"; else echo "FAIL $1 (exit $RC)"; cat "$D"/app/data/books/* 2>/dev/null | cut -c1-200; tail -5 "$D/log"; fails=1; fi; }
pos() { grep -h '^pos=' "$D"/app/data/books/* | sed 's/^pos=//' | cut -d' ' -f1-2; }
O='wait 2500
tap 180 400
wait 2500'
fresh del; printf '%s\n' 'wait 2500' 'hold 180 400' 'wait 1000' 'tap 850 985' 'wait 200' 'tap 850 985' 'wait 1500' quit | run
ok "double tap on Delete keeps the book" '[ -e $D/books/a.epub ]'
fresh del2; printf '%s\n' 'wait 2500' 'hold 180 400' 'wait 1000' 'tap 850 985' 'wait 1500' 'tap 850 985' 'wait 1500' quit | run
ok "a confirmed Delete still deletes" '[ ! -e $D/books/a.epub ]'
fresh ref; (echo "$O"; for i in 1 2 3 4 5 6; do echo next; echo 'wait 1500'; done; echo quit) | run; P6=$(pos); ok "six page turns ($P6)" '[ -n "$P6" ]'
fresh fast; (echo "$O"; for i in 1 2 3 4 5 6; do echo 'tap 1150 900'; echo 'wait 60'; done; echo 'wait 1500'; echo quit) | run; ok "six very fast taps land on the same page, no link followed" '[ "$(pos)" = "$P6" ] && ! grep -q OVERLAP $D/log'
fresh slide; (echo "$O"; for i in 1 2 3 4 5 6; do echo next; echo 'wait 1500'; done; printf '%s\n' next 'wait 20' back 'wait 1500' next 'tap 632 840' 'down 600 1400' 'wait 1500' 'up 600 1400' 'wait 1500' 'tap 632 600' 'wait 900' back 'wait 1500' quit) | run; ok "pressing before the menu appears does not move the slider" '[ "$(pos)" = "$P6" ]'
fresh rep; (echo "$O"; echo next; for i in $(seq 20); do echo repeat; echo 'wait 30'; done; echo 'wait 1500'; echo quit) | run
N=$(grep "refresh TEXT\|refresh FULL\|refresh CRISP" $D/log | grep -c "'next'\|'repeat'\|'wait 30'\|'wait 1500'"); PR=$(pos); ok "holding the button draws pages one by one ($N)" '! grep -q OVERLAP $D/log && [ $N -ge 1 ] && [ $N -le 5 ]'
fresh rep2; (echo "$O"; for i in $(seq $N); do echo next; echo 'wait 1500'; done; echo quit) | run; ok "and turns no unseen pages" '[ "$(pos)" = "$PR" ]'
fresh repl; python3 - "$D/books" <<'P'
import sys,os
open(sys.argv[1]+'/b.txt','w').write('\n\n'.join(f'Short {i} lorem ipsum dolor sit amet.' for i in range(60)))
os.remove(sys.argv[1]+'/a.epub')
P
(echo "$O"; echo next; echo 'wait 2500'; echo quit) | run; n1=$(grep -h '^pages=' $D/app/data/books/* | cut -d' ' -f3)
python3 -c "open('$D/books/b.txt','w').write('\n\n'.join(f'Long {i} lorem ipsum dolor sit amet.' for i in range(600)))"
(echo "$O"; echo next; echo 'wait 2500'; echo quit) | run; n2=$(grep -h '^pages=' $D/app/data/books/* | cut -d' ' -f3); ok "a replaced file is counted again ($n1 -> $n2 pages)" '[ "$n2" -gt "$((n1 * 5))" ]'
fresh rot; mkdir -p $D/app/data; echo rotation=5 >$D/app/data/settings.txt
(echo "$O"; printf '%s\n' 'tap 632 840' 'wait 1000' 'tap 1064 75' 'wait 1000' 'tap 632 1230' 'wait 500' "shot $D/keys.png" 'tap 1150 1600' 'wait 6000' "shot $D/res.png" next next next next 'wait 1500' 'gyro 1' 'wait 30' 'tap 700 500' 'wait 6000' "shot $D/res2.png" 'tap 700 500' 'wait 2000' "shot $D/hit.png" quit) | run; ok "rotating the search results ($(pos))" 'pos | awk "{exit !(\$2 <= 1)}" && grep -q "gyro 1.*refresh FULL" $D/log || grep -A1 "gyro 1\|wait 30" $D/log | grep -q FULL'
fresh fin; python3 - "$D/books" <<'P'
import sys,os
open(sys.argv[1]+'/b.txt','w').write('\n\n'.join(f'Line {i} lorem ipsum dolor sit amet.' for i in range(40)))
os.remove(sys.argv[1]+'/a.epub')
P
(printf '%s\n' 'wait 2500' 'hold 180 400' 'wait 800' 'tap 632 1155' 'wait 300' "shot $D/info.png" 'tap 80 75' 'wait 500') >$D/add.txt
(cat $D/add.txt; echo quit) | run; ok "a book goes on the to-read list" 'grep -q "b.txt" $D/app/data/to-read.txt'
(echo "$O"; for i in 1 2 3 4 5 6; do echo next; echo 'wait 6000'; done; echo quit) | run
ok "reading to the end counts the book once and takes it off the list" '[ $(grep -c ^finished $D/app/data/history.txt) = 1 ] && [ ! -s $D/app/data/to-read.txt ] && grep -q "^day" $D/app/data/history.txt && grep -q "^book.*	b	" $D/app/data/history.txt'
printf '%s\n' 'wait 2500' 'hold 180 400' 'wait 800' 'tap 632 875' 'wait 800' quit | run; ok "marking it as unread takes it back" '! grep -q ^finished $D/app/data/history.txt'
fresh wish; printf '%s\n' 'wait 2500' 'tap 640 180' 'wait 500' 'tap 632 1535' 'wait 500' 'tap 69 1206' 'tap 1100 1578' 'wait 600' "shot $D/wish.png" quit | run; ok "a title can be typed into the to-read list" '[ -s $D/app/data/to-read.txt ]'
fresh junk; mkdir -p $D/app/data; head -c 3000 /dev/urandom >$D/app/data/history.txt; printf 'day 99999999 5 5\nday 20000 -4 99999999\nfinished x\nbook zz\nbook 1 2 3 4 5\tT\nday 20001 60 1\n' >>$D/app/data/history.txt
head -c 3000 /dev/urandom >$D/app/data/battery.txt; printf '\n1700000000 400 r\n99999999999 5 r\n1900000000 50 s\n1800000000 50 q\n1780000000 50 r\n' >>$D/app/data/battery.txt; head -c 3000 /dev/urandom >$D/app/data/to-read.txt
printf '%s\n' 'wait 2500' 'tap 824 78' 'wait 900' next back 'tap 1074 73' 'wait 500' 'tap 80 75' 'wait 500' 'tap 794 73' 'wait 900' 'tap 1100 230' 'wait 500' 'tap 80 75' 'wait 500' 'tap 80 75' 'wait 500' 'tap 640 180' 'wait 900' quit | run; ok "damaged history, battery and to-read files do no harm" 'grep -q "^day 20001 60 1" $D/app/data/history.txt'
fresh bat; printf '%s\n' 'wait 2500' power 'wait 9000' power 'wait 1000' quit | run; ok "battery level is noted around sleep" 'grep -q " 76 s" $D/app/data/battery.txt && grep -q " 76 r" $D/app/data/battery.txt'
fresh stuck; mkdir -p $D/app/data; echo sleep_min=2 >$D/app/data/settings.txt; (echo "$O"; for i in $(seq 200); do echo repeat; echo 'wait 1000'; done; echo quit) | run; ok "a page button held down for minutes does not keep it awake" 'grep -q "sleep (idle)" $D/log'
fresh nosleep; (printf '%s\n' 'wait 2500' power 'wait 1700000' "shot $D/a.png" 'wait 200000' quit) | run; [ "$(cat $D/rc)" = 88 ] && echo 0 >$D/rc; ok "powers off if it cannot stay asleep for 30 minutes" 'grep -q "could not stay asleep" $D/log && grep -q "POWER OFF" $D/log'
fresh cable; (printf '%s\n' 'wait 2500' 'usb 1' power 'wait 4000000' power 'wait 1000' quit) | run; ok "but not while on the cable" '! grep -q "POWER OFF" $D/log && grep -q "awake after" $D/log'
pk() { fresh $1; mkdir -p $D/app/data; echo cover_open=$2 >$D/app/data/settings.txt; shift 2; printf '%s\n' 'wait 2500' 'cover close' 'wait 9000' 'cover open' "$@" quit | run; }
pk pk0 0 'wait 800'; ok "opening the cover wakes it" 'grep -q "awake after" $D/log'
pk pk1 1 'wait 5000' "shot $W/pk1/p.png" 'wait 60000'; ok "or leaves the sleep screen and sleeps again" '[ "$(grep -o "^light [0-9]*\|^suspend" $D/log | uniq | tr "\n" ,)" = "light 20,light 0,suspend,light 20,light 0,suspend,light 20," ]'
pk pk2 1 'wait 3000' 'tap 600 800' 'wait 800' 'wait 20000' 'next' 'wait 500'; ok "until a tap" 'grep -q "refresh.*" $D/log && awk "/after .tap 600 800/{t=1} /awake after/{a=1} END{exit !(a)}" $D/log && [ $(grep -c "sleep (" $D/log) = 1 ]'
pk pk3 1 'wait 3000' 'cover close' 'wait 20000' 'cover open' 'wait 2000' next 'wait 800'; ok "closing the cover again just sleeps" '[ $(grep -c "sleep (" $D/log) = 1 ] && [ $(grep -c "awake after" $D/log) = 1 ]'
nb() { fresh $1; python3 "$(dirname "$0")/make-notes-book.py" $D/books/a.epub; shift; (echo "$O"; printf '%s\n' "$@" quit) | run; }
nb note1 'tap 1084 203' 'wait 900' "shot $W/note1/n.png" next 'wait 900' 'tap 598 557' 'wait 900' 'tap 600 200' 'wait 900' 'tap 891 1197' 'wait 900' 'tap 950 1600' 'wait 900'; ok "footnotes open over the page, which stays where it is" 'pos | grep -q "^0	0\.0*	" && [ $(grep -c "after .wait 900.* refresh\|after .tap.* refresh\|after .next.* refresh" $D/log) -ge 6 ]'
ok "accented and Russian letters in titles and authors" 'grep -q "	Voilà, Šárka	Рассказ Éloi	" $D/app/data/library.txt'
sed -i 's/^\(.* \)9	[^	]*	[^	]*/\11	Voil\xc3	Éloi/' $D/app/data/library.txt; printf '%s\n' 'wait 2500' quit | run; ok "names stored wrongly by an older version are read again" 'grep -q "	Voilà, Šárka	Рассказ Éloi	" $D/app/data/library.txt'
nb note2 'tap 1084 203' 'wait 900' 'tap 300 1600' 'wait 1500'; ok "Go to the note goes there" 'pos | grep -q "^1	"'
nb note3 'tap 290 1359' 'wait 1500'; ok "an ordinary link still jumps" 'pos | grep -q "^1	"'
nb note4 'tap 290 1359' 'wait 1500' 'tap 70 299' 'wait 1500'; ok "and so does the way back from a note" 'pos | grep -q "^0	"'
LK="tap 632 840
wait 900
tap 470 1550
wait 900"
fresh look; (echo "$O"; echo "$LK"; printf '%s\n' 'tap 1030 653' 'wait 900' 'tap 1149 843' 'wait 900' 'tap 600 300' 'wait 900' quit) | run; ok "a book keeps its own text settings" 'grep -q "^look=1 110 " $D/app/data/books/* && grep -q "^font_size=105" $D/app/data/settings.txt'
(echo "$O"; echo next; echo 'wait 1500'; echo "$LK"; printf '%s\n' "shot $D/own.png" 'tap 600 300' 'wait 900' 'tap 632 840' 'wait 900' 'tap 80 75' 'wait 1500' quit) | run; ok "also after opening it again, and other books do not get them" 'grep -q "^look=1 110 " $D/app/data/books/* && grep -q "^font_size=105" $D/app/data/settings.txt'
(echo "$O"; echo "$LK"; printf '%s\n' 'tap 700 653' 'wait 900' 'tap 1149 843' 'wait 900' 'tap 600 300' 'wait 4000' quit) | run; ok "back to the settings for all books" 'grep -q "^look=0 110 " $D/app/data/books/* && grep -q "^font_size=110" $D/app/data/settings.txt'
fresh fontp; (echo "$O"; echo next; echo 'wait 1500'; echo "$LK"; printf '%s\n' 'tap 864 748' 'wait 900' "shot $D/f.png" 'tap 600 725' 'wait 1500' 'tap 864 748' 'wait 900' 'tap 80 75' 'wait 900' 'tap 600 300' 'wait 900' quit) | run; ok "picking a font from the list" '[ "$(grep -c "fonts: 5" $D/log)" = 1 ] && grep -q "^font=Bitter" $D/app/data/settings.txt'
(echo "$O"; echo "$LK"; printf '%s\n' 'tap 864 748' 'wait 900' 'tap 600 265' 'wait 1500' 'tap 600 300' 'wait 900' quit) | run; ok "and back to the book's own" 'grep -q "^font=$" $D/app/data/settings.txt'
fresh prev; (echo "$O"; printf '%s\n' 'tap 632 840' 'wait 1000' 'down 300 1400' 'wait 100' 'move 700 1400' 'wait 200' 'wait 1500' "shot $D/p.png" 'up 700 1400' 'wait 1500' quit) | run; ok "dragging the slider shows the page and goes there ($(pos))" '[ "$(pos | cut -f1)" -ge 1 ] && grep -q "after .wait [0-9]*.. refresh UI" $D/log'
[ $fails = 0 ] && echo "ALL PASSED"; exit $fails
