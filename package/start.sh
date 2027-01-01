#!/bin/sh
# Starts Glide in place of Kobo's software and brings Kobo's software back afterwards.
# Adapted from KOReader's platform/kobo/koreader.sh, nickel.sh and disable-wifi.sh (AGPL-3.0, https://github.com/koreader/koreader).
GLIDE_DIR="${GLIDE_DIR:-/mnt/onboard/.adds/glide}"
TMP_COPY=/tmp/glide-start.sh
LOCK=/tmp/glide.lock

# Run from a copy in memory, so that nothing holds this file open on the book partition.
if [ "$0" != "$TMP_COPY" ]; then
    mkdir "$LOCK" 2>/dev/null || exit 0 # a second tap on the menu entry
    if cp -f "$0" "$TMP_COPY" && chmod 755 "$TMP_COPY"; then
        export GLIDE_DIR
        exec /bin/sh "$TMP_COPY"
    fi
    rmdir "$LOCK"
    exit 1
fi

mkdir -p "$GLIDE_DIR/data"
LOG="$GLIDE_DIR/data/log.txt"
if [ -f "$LOG" ]; then tail -c 100000 "$LOG" >"$LOG.new" 2>/dev/null; mv -f "$LOG.new" "$LOG"; fi
say() { echo "$(date '+%m-%d %H:%M:%S') start.sh: $*" >>"$LOG"; }
giveup() {
    say "$*"
    rm -rf "$LOCK" "$TMP_COPY"
    exit 1
}

# Everything that can be checked is checked before Kobo's software is stopped.
IFS= read -r VERSION </mnt/onboard/.kobo/version
say "version $VERSION"
case "$VERSION" in
    *388) ;;
    *) giveup "not a Kobo Libra 2, nothing started" ;;
esac
cd "$GLIDE_DIR" || giveup "folder missing"
./glide --version >>"$LOG" 2>&1 || giveup "the program does not run, please install it again"

# Settings Kobo's software was started with; it needs them again later.
NICKEL_PID="$(pidof nickel | cut -d' ' -f1)"
if [ -z "$NICKEL_HOME" ] && [ -n "$NICKEL_PID" ]; then
    # shellcheck disable=SC2046
    export $(tr '\0' '\n' <"/proc/$NICKEL_PID/environ" | grep -E '^(DBUS_SESSION_BUS_ADDRESS|NICKEL_HOME|WIFI_MODULE|LANG|INTERFACE|PRODUCT|PLATFORM)=')
fi
[ -n "$PRODUCT" ] || PRODUCT="$(/bin/kobo_config.sh 2>/dev/null)"
[ -n "$PLATFORM" ] || PLATFORM=mx6sll-ntx
[ -n "$INTERFACE" ] || INTERFACE=eth0
export PRODUCT PLATFORM INTERFACE

IFS= read -r OLD_ROTA </sys/class/graphics/fb0/rotate
IFS= read -r OLD_BPP </sys/class/graphics/fb0/bits_per_pixel
case "$OLD_BPP" in 8 | 16 | 32) ;; *) OLD_BPP=32 ;; esac
case "$OLD_ROTA" in 0 | 1 | 2 | 3) ;; *) OLD_ROTA=1 ;; esac
say "screen was $OLD_BPP bpp, rotation $OLD_ROTA"

wait_gone() { # name, tenths of a second
    n=0
    while pkill -0 "$1" && [ "$n" -lt "$2" ]; do
        usleep 100000
        n=$((n + 1))
    done
}
loaded() { [ -n "$1" ] && grep -q "^$1 " /proc/modules; }

# --- stop Kobo's software
sync
killall -q -TERM nickel hindenburg sickel fickel strickel fontickel adobehost foxitpdf iink dhcpcd-dbus dhcpcd bluealsa bluetoothd fmon nanoclock.lua memorylogger QtWebEngineProcess
wait_gone nickel 40
if pkill -0 nickel; then
    say "Kobo's software did not stop by itself"
    killall -q -KILL nickel
    wait_gone nickel 20
fi
rm -f /tmp/nickel-hardware-status # otherwise udev scripts hang on it

# --- radios off: nothing in Glide uses them
loaded sdio_bt_pwr && rmmod sdio_bt_pwr
if loaded "$WIFI_MODULE"; then
    cp -a /etc/resolv.conf /tmp/resolv.glide
    killall -q -TERM udhcpc default.script
    wait_gone udhcpc 30
    cmp -s /etc/resolv.conf /tmp/resolv.glide || cp -a /tmp/resolv.glide /etc/resolv.conf
    rm -f /tmp/resolv.glide
    wpa_cli -i "$INTERFACE" terminate >/dev/null 2>&1
    ifconfig "$INTERFACE" down
    usleep 250000
    rmmod "$WIFI_MODULE"
    if loaded sdio_wifi_pwr; then
        usleep 250000
        rmmod sdio_wifi_pwr
    fi
    if [ ! -e "/drivers/$PLATFORM/wifi/sdio_wifi_pwr.ko" ]; then
        usleep 250000
        ./glide --ntx 208 0
    fi
    say "Wi-Fi off"
fi

GOV=/sys/devices/system/cpu/cpu0/cpufreq
IFS= read -r OLD_GOV <$GOV/scaling_governor
for g in interactive ondemand; do
    if grep -q "$g" $GOV/scaling_available_governors; then
        [ "$g" = "$OLD_GOV" ] || echo "$g" >$GOV/scaling_governor
        break
    fi
done

# --- read
CRASHES=0
while :; do
    T0="$(date +%s)"
    ./glide "$GLIDE_DIR" >>"$LOG" 2>&1
    RC=$?
    case "$RC" in
        0 | 2 | 3 | 88) break ;;
    esac
    # A crash: start again where the reader was, but never loop.
    [ $(($(date +%s) - T0)) -lt 600 ] || CRASHES=0 # longer than the 3 minutes a hang takes to be noticed
    CRASHES=$((CRASHES + 1))
    say "stopped unexpectedly ($RC), number $CRASHES"
    [ "$CRASHES" -lt 3 ] || break
done
say "finished ($RC)"
sync
if [ "$RC" -eq 88 ]; then # powering off; if that somehow fails, do not leave a dead screen
    sleep 20
    poweroff -f
    sleep 20
    say "could not power off"
fi

# --- bring Kobo's software back
./glide --fb "$OLD_BPP" "$OLD_ROTA" >>"$LOG" 2>&1 || say "screen mode not restored"
[ -n "$OLD_GOV" ] && echo "$OLD_GOV" >$GOV/scaling_governor
rm -rf "$LOCK"
cd /
unset OLDPWD GLIDE_DIR
if [ -e /etc/init.d/on-animator.sh ]; then
    /etc/init.d/on-animator.sh &
fi
if [ -e /etc/init.d/z-nickel-hardware-status ] || [ -e /etc/init.d/display-init.sh ]; then # software version 5 and later
    rm -f "$TMP_COPY"
    unset LD_LIBRARY_PATH
    [ -e /etc/init.d/z-nickel-hardware-status ] && /etc/init.d/z-nickel-hardware-status
    exec /etc/rc.local </dev/null >/dev/null 2>&1
fi
export LD_LIBRARY_PATH=/usr/local/Kobo
export QT_GSTREAMER_PLAYBIN_AUDIOSINK=alsasink
export QT_GSTREAMER_PLAYBIN_AUDIOSINK_DEVICE_PARAMETER=bluealsa:DEV=00:00:00:00:00:00
rm -f /tmp/nickel-hardware-status
mkfifo /tmp/nickel-hardware-status
/usr/local/Kobo/hindenburg </dev/null >/dev/null 2>&1 &
LIBC_FATAL_STDERR_=1 /usr/local/Kobo/nickel -platform kobo -skipFontLoad </dev/null >/dev/null 2>&1 &
udevadm trigger &
rm -f "$TMP_COPY"
exit 0
