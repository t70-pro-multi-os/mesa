#!/bin/sh
# K video / L1, device round, extra step: does t70pro-kms-planes.service follow
# a restart of the Android container (PartOf=lxc-android-config.service)?
#   sudo sh device-round-container-restart.sh
# Needs a mode K boot with "t70pro-gpu-mode kms-planes on" and the unit
# active. RESTARTS THE ANDROID CONTAINER: every HAL in it goes down and comes
# back (audio, sensors, modem, the decoder services). Run it last, over ssh or
# adb, and restart the tablet afterwards.
# Logs: /var/log/t70pro-gpu/k-video-restart-<time>/, synced after each step.
set -u
PATH=/usr/sbin:/usr/bin:/sbin:/bin
log=/var/log/t70pro-gpu/k-video-restart-$(date +%Y%m%d-%H%M%S)
mkdir -p "$log"
snap() {
    {
        echo "unit: $(systemctl is-active t70pro-kms-planes.service)"
        echo "container: $(systemctl is-active lxc-android-config.service)"
        echo "init.svc.securevideoblitd: $(getprop init.svc.securevideoblitd)"
        echo "pid: $(getprop init.svc_debug_pid.securevideoblitd)"
        echo "enable: $(getprop sys.securevideoblit.enable)"
        echo "allow_uids: $(getprop sys.securevideoblit.allow_uids)"
    } > "$log/$1.txt" 2>&1
    sync
    cat "$log/$1.txt"
}
[ -e /run/t70pro/kms-planes.env ] || { echo "kms-planes is not on in this boot; nothing done" | tee "$log/summary.txt"; exit 1; }
snap before
[ "$(systemctl is-active t70pro-kms-planes.service)" = active ] || { echo "the unit is not active before the restart; nothing done" | tee "$log/summary.txt"; exit 1; }
systemctl show -p PartOf -p Requisite -p After t70pro-kms-planes.service > "$log/unit-deps.txt" 2>&1; sync
systemctl restart lxc-android-config.service > "$log/restart.txt" 2>&1
echo "restart exit $?" >> "$log/restart.txt"; sync
# The unit waits up to 120 s for the property service and 15 s for the service.
n=160
while [ "$n" -gt 0 ]; do
    case "$(systemctl is-active t70pro-kms-planes.service)" in active|failed) break ;; esac
    n=$((n - 1)); sleep 1
done
sleep 3
snap after
journalctl -b --no-pager -u t70pro-kms-planes.service -u lxc-android-config.service 2> /dev/null | tail -n 80 > "$log/journal.txt"; sync
logcat -d -s securevideoblit 2> /dev/null | tail -n 40 > "$log/service-log.txt"; sync
before=$(sed -n "s/^pid: //p" "$log/before.txt"); after=$(sed -n "s/^pid: //p" "$log/after.txt")
if grep -q "^unit: active" "$log/after.txt" && grep -q "^init.svc.securevideoblitd: running" "$log/after.txt" &&
    grep -q "^enable: 1" "$log/after.txt" && [ -n "$(sed -n "s/^allow_uids: //p" "$log/after.txt")" ]; then
    echo "PASS: the unit followed the container (service pid $before -> $after)" | tee "$log/summary.txt"
else
    echo "FAIL: see $log/after.txt and journal.txt" | tee "$log/summary.txt"
fi
sync
