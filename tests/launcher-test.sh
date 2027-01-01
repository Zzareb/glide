#!/bin/bash
# Runs package/start.sh under busybox in a chroot that imitates a Libra 2.  Needs root and busybox-static.  usage: launcher-test.sh WORKDIR
H=$(cd "$(dirname "$0")/.." && pwd); W=$1; fails=0
setup() { # fw
  R=$W/root; rm -rf "$R"; mkdir -p "$R"/{bin,tmp,dev,etc/init.d,usr/local/Kobo,proc/77,sys/class/graphics/fb0,sys/devices/system/cpu/cpu0/cpufreq,mnt/onboard/.kobo,mnt/onboard/.adds/glide,drivers/mx6sll-ntx/wifi}
  cp /bin/busybox "$R/bin/" 2>/dev/null || cp /usr/bin/busybox "$R/bin/"
  for a in $("$R/bin/busybox" --list | grep -vx busybox); do ln -sf busybox "$R/bin/$a"; done
  mknod -m 666 "$R/dev/null" c 1 3
  stub() { rm -f "$R/$1"; printf '#!/bin/sh\necho "%s $*" >>/calls\n%s\n' "$(basename "$1")" "$2" >"$R/$1"; chmod 755 "$R/$1"; }
  stub bin/killall 'case "$*" in *nickel*) [ -e /stubborn ] && case "$*" in *KILL*) ;; *) exit 0;; esac; rm -f /nickel-up;; esac; exit 0'
  stub bin/pkill 'case "$*" in *nickel*) [ -e /nickel-up ]; exit;; esac; exit 1'
  stub bin/pidof '[ -e /nickel-up ] && echo 77'
  stub bin/rmmod 'grep -v "^$1 " /proc/modules >/m; cat /m >/proc/modules'
  for c in wpa_cli ifconfig udevadm; do stub bin/$c :; done
  stub bin/kobo_config.sh 'echo io'
  stub usr/local/Kobo/hindenburg :; stub usr/local/Kobo/nickel 'echo "env WIFI=$WIFI_MODULE DBUS=$DBUS_SESSION_BUS_ADDRESS HOME=$NICKEL_HOME LD=$LD_LIBRARY_PATH P=$PRODUCT/$PLATFORM G=$GLIDE_DIR pwd=$(pwd)" >>/calls; touch /nickel-up'
  stub etc/init.d/on-animator.sh :; stub bin/sleep :; stub bin/poweroff :
  [ "$1" = 5 ] && { stub etc/init.d/display-init.sh :; stub etc/rc.local 'touch /nickel-up'; }
  printf 'A=1\0DBUS_SESSION_BUS_ADDRESS=unix:x\0NICKEL_HOME=/mnt/onboard/.kobo\0WIFI_MODULE=8821cs\0INTERFACE=wlan0\0' >"$R/proc/77/environ"
  printf '8821cs 1 0 - Live 0\nsdio_wifi_pwr 1 0 - Live 0\n' >"$R/proc/modules"; echo 'nameserver 1.2.3.4' >"$R/etc/resolv.conf"
  echo 0 >"$R/sys/class/graphics/fb0/rotate"; echo 32 >"$R/sys/class/graphics/fb0/bits_per_pixel"
  echo ondemand >"$R/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor"; echo 'interactive ondemand userspace' >"$R/sys/devices/system/cpu/cpu0/cpufreq/scaling_available_governors"
  printf 'N418,4.1.15,4.38.23171,4.1.15,4.1.15,00000000-0000-0000-0000-000000000388' >"$R/mnt/onboard/.kobo/version"
  touch "$R/nickel-up" "$R/calls"; # full paths, because this busybox would otherwise prefer its built-in versions over the stand-ins
  sed -E 's#(^|[ (!])(killall|rmmod|pkill|pidof|ifconfig|sleep|poweroff) #\1/bin/\2 #g' "$H/package/start.sh" >"$R/mnt/onboard/.adds/glide/start.sh"
  cat >"$R/mnt/onboard/.adds/glide/glide" <<'G'
#!/bin/sh
echo "glide $*" >>/calls
case "$1" in --version) [ ! -e /broken ]; exit;; --*) exit 0;; esac
[ -e /nickel-up ] && echo "CONFLICT nickel still running" >>/calls
read -r rc </codes; sed -i 1d /codes; exit "${rc:-0}"
G
  chmod 755 "$R/mnt/onboard/.adds/glide/glide"; echo 0 >"$R/codes"
}
go() { grep -E '(^|[ (!])poweroff' "$R/mnt/onboard/.adds/glide/start.sh" && { echo 'FAIL would power off this computer'; exit 1; }
  timeout 50 setpriv --bounding-set -sys_boot,-sys_time chroot "$R" /bin/sh -c 'exec /bin/sh /mnt/onboard/.adds/glide/start.sh'; sleep .5; }
log() { grep -q "$1" "$R/mnt/onboard/.adds/glide/data/log.txt"; }
ok() { if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; fails=1; cat "$R/calls" "$R/mnt/onboard/.adds/glide/data/log.txt"; fi; }
n() { grep -c "$1" "$R/calls"; }
runs() { n '^glide /mnt'; }
setup; go
ok "normal run ends with Kobo's software back" '[ -e $R/nickel-up ] && [ $(runs) = 1 ] && [ $(n "^nickel -platform kobo") = 1 ] && [ $(n CONFLICT) = 0 ]'
ok "nickel gets its environment back" 'grep -q "env WIFI=8821cs DBUS=unix:x HOME=/mnt/onboard/.kobo LD=/usr/local/Kobo P=io/mx6sll-ntx G= pwd=/$" $R/calls'
ok "screen mode restored" 'grep -q "^glide --fb 32 0" $R/calls'
ok "Wi-Fi modules unloaded and powered off" '[ ! -s $R/proc/modules ] && grep -q "glide --ntx 208 0" $R/calls'
ok "governor restored" '[ "$(cat $R/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor)" = ondemand ]'
ok "fifo back, nothing left in /tmp" '[ -p $R/tmp/nickel-hardware-status ] && [ "$(ls $R/tmp)" = nickel-hardware-status ]'
ok "can be started a second time" 'echo 0 >$R/codes; go; [ $(runs) = 2 ] && [ -e $R/nickel-up ]'
setup; printf '139\n0\n' >"$R/codes"; go; ok "one crash: restarted, then normal exit" '[ $(runs) = 2 ] && [ -e $R/nickel-up ]'
setup; printf '139\n139\n139\n139\n139\n' >"$R/codes"; go; ok "repeated crashes: gives up after 3, Kobo's software back" '[ $(runs) = 3 ] && [ -e $R/nickel-up ]'
setup; echo 3 >"$R/codes"; go; ok "screen not available: straight back" '[ $(runs) = 1 ] && [ -e $R/nickel-up ]'
setup; echo 88 >"$R/codes"; go; ok "power off: tried again, and if it fails Kobo's software comes back" 'log finished..88 && [ $(n "^poweroff -f") = 1 ] && [ -e $R/nickel-up ] && [ "$(ls $R/tmp)" = nickel-hardware-status ]'
setup; printf '142\n142\n142\n142\n142\n' >"$R/codes"; printf '#!/bin/sh\nread -r t </clock; t=$((t + 100)); echo $t >/clock; echo $t\n' >"$R/now"; chmod 755 "$R/now"; echo 0 >"$R/clock"
sed -i 's#\$(date +%s)#$(/now)#g' "$R/mnt/onboard/.adds/glide/start.sh"; go; ok "hangs that come back after each restart: gives up after 3" '[ $(runs) = 3 ] && [ -e $R/nickel-up ]'
setup; touch "$R/broken"; go; ok "damaged program: Kobo's software never stopped" 'log "does not run" && [ $(n killall) = 0 ] && [ $(runs) = 0 ] && [ -z "$(ls $R/tmp)" ]'
setup; sed -i 's/388/384/' "$R/mnt/onboard/.kobo/version"; go; ok "other Kobo model: refuses" 'log "not a Kobo Libra 2" && [ $(n killall) = 0 ] && [ $(runs) = 0 ]'
setup; mkdir "$R/tmp/glide.lock"; go; ok "double tap: second start ignored" '[ ! -s $R/calls ]'
setup; touch "$R/stubborn"; go; ok "hung Kobo software is killed first" '[ $(runs) = 1 ] && [ $(n CONFLICT) = 0 ] && [ -e $R/nickel-up ]'
setup 5; go; ok "software version 5 restart path" 'grep -q rc.local $R/calls && [ -e $R/nickel-up ]'
[ $fails = 0 ] && echo "ALL PASSED"; exit $fails
