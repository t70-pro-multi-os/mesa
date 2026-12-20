#!/bin/sh
# K video / L1, device round, part 2: mode K (panfrost, Mir on KMS).
#
#   sudo sh device-round-2-k.sh clear      clear video: the V4L2 decoder with a
#                                          sample H.264 clip made on the tablet
#   sudo sh device-round-2-k.sh blit       the blit service over binder, ordinary
#                                          memory, then into protected memory
#   sudo sh device-round-2-k.sh secure     the secure path smoke test: colour bars
#                                          blitted into a secure buffer and shown
#                                          on plane 0 for 8 s. STOPS the display
#                                          manager for that time (run it over ssh
#                                          or adb) and starts it again.
#   sudo sh device-round-2-k.sh all        the three, in that order
#
# The one thing to do before it, in either graphics mode, once:
#   sudo t70pro-gpu-mode kms-planes on
# and then the mode K boot (sudo t70pro-gpu-mode panfrost-once, restart). The
# setting holds across boots. In a mode K boot it gives Lomiri Mir's
# atomic-kms display, the client buffer pass-through and the converter
# module, and t70pro-kms-planes.service starts the container's blitter
# service for the users phablet and lightdm. This script switches nothing on:
# "blit" and "secure" stop with a note when the switch is off. Root runs
# svb-tool here, so uid 0 is added to the service's caller list while the
# script runs and the unit's own list is put back when it ends.
#
# Logs: /var/log/t70pro-gpu/k-video-k-<time>/, one file per step, synced after
# each; summary.txt has one line per step.
#
# No protected buffer is mapped, read or exported anywhere here. The only
# pixels read back are svb-tool's own colour bars from ordinary memory
# (--check, which the tool refuses for a protected destination). The secure
# test fills its buffer from ordinary colour bars (normal -> protected, the
# direction the stock composer uses for its black fill); it never shows a
# buffer that was not filled, and it uses no capture or writeback.
set -u
PATH=/usr/sbin:/usr/bin:/sbin:/bin

what=${1:-}
case "$what" in clear|blit|secure|all) ;; *) sed -n '2,15p' "$0"; exit 2 ;; esac
[ "$(id -u)" = 0 ] || { echo "run with sudo" >&2; exit 1; }
mode=$(cat /run/t70pro/gfx-mode 2> /dev/null || echo hwc)
[ "$mode" = kms ] || { echo "this boot is not mode K (gfx-mode $mode)" >&2; exit 1; }

log=/var/log/t70pro-gpu/k-video-k-$(date +%Y%m%d-%H%M%S)
mkdir -p "$log" || exit 1
summary=$log/summary.txt
echo "k-video round 2 (K) $what, $(uname -r), $(date)" | tee "$summary"

step() {
    name=$1 seconds=$2
    shift 2
    timeout "$seconds" "$@" > "$log/$name.txt" 2>&1
    status=$?
    echo "$name: exit $status" | tee -a "$summary"
    sync
    return $status
}
note() { echo "$*" | tee -a "$summary"; sync; }

user=${T70_SESSION_USER:-phablet}
uid=$(id -u "$user" 2> /dev/null || echo "")
greeter_uid=$(id -u lightdm 2> /dev/null || echo "")

# The mediatek card (panfrost has a card node of its own) and its state file.
conn=$(ls -d /sys/class/drm/card*-DSI-* 2> /dev/null | head -n 1)
card=/dev/dri/$(basename "${conn:-card0-}" | sed 's/-.*//')
panel=$(head -n 1 "$conn/modes" 2> /dev/null)
state=
for f in /sys/kernel/debug/dri/*/state; do
    grep -q "generic-kms=" "$f" 2> /dev/null && state=$f
done
note "card $card, panel ${panel:-unknown}, state file ${state:-none}"
state_lines() {
    [ -n "$state" ] || return 0
    cat "$state" > "$log/$1.txt" 2>&1
    grep -hE "generic-kms=|secure-mode=|secure-imports:|secure-switches:|secure-frames:|secure-fb=1|layer-secure=1|layer-format=" "$log/$1.txt" |
        sort -u | sed "s/^[[:space:]]*/$1 /" | tee -a "$summary"
    sync
}

# What the switch did in this boot: the published environment, the unit, the
# service's properties and the Mir variables of the running Lomiri.
switch_on=no
[ -e /run/t70pro/kms-planes.env ] && switch_on=yes
switch_state() {
    step switch 30 sh -c '
        t70pro-gpu-mode | head -n 2
        echo "published: $(cat /run/t70pro/kms-planes.env 2> /dev/null | tr "\n" " ")"
        echo "check: $(/usr/libexec/t70pro/kms-planes check 2>&1 && echo ok)"
        echo "unit: $(systemctl is-active t70pro-kms-planes.service)"
        echo "enable: $(getprop sys.securevideoblit.enable)"
        echo "allow_uids: $(getprop sys.securevideoblit.allow_uids) (phablet $(id -u phablet), lightdm $(id -u lightdm))"
        echo "service: $(getprop init.svc.securevideoblitd)"
        ls -l /usr/lib/aarch64-linux-gnu/secure-video-blit/secure-video-blit-mir.so /usr/bin/svb-tool 2>&1
        for pid in $(pgrep -x lomiri); do
            echo "lomiri $pid ($(ps -o user= -p "$pid")): $(tr "\0" "\n" < "/proc/$pid/environ" |
                grep -E "^MIR_(SERVER_PLATFORM|CLIENT_BUFFER|PROTECTED)" | tr "\n" " ")"
        done'
    sed 's/^/switch /' "$log/switch.txt" | cut -c1-260 | tee -a "$summary"
    [ "$switch_on" = yes ] || note "switch: off in this boot (sudo t70pro-gpu-mode kms-planes on, then a mode K boot)"
}

baseline() {
    switch_state
    state_lines state-start
    if command -v modetest > /dev/null; then
        step modetest-planes 20 modetest -M mediatek -p
        for word in zpos "pixel blend mode" Pre-multiplied COLOR_ENCODING COLOR_RANGE IN_FENCE_FD AR24 YUYV; do
            note "modetest \"$word\": $(grep -c -- "$word" "$log/modetest-planes.txt") lines"
        done
    fi
    step mir-log 30 sh -c 'journalctl -b --no-pager 2> /dev/null | grep -E "Selected display driver|client buffers can be shown|no plane to show client buffers|Protected buffer converter|plane below|External images|External-only client buffers|cannot show passed-through" | tail -n 60'
    sed 's/^/mir-log /' "$log/mir-log.txt" | cut -c1-220 | tail -n 12 | tee -a "$summary"
    step dmesg-start 20 sh -c 'dmesg | grep -iE "HWC layering|secure mode|cmdq_mtee|not done after|DSI_UNDERRUN|translation fault" | tail -n 80'
    grep -q "HWC layering data seen" "$log/dmesg-start.txt" && note "WARNING: the composer's layering data was seen: generic KMS handling is off until the next boot"
}

# ---- clear video -----------------------------------------------------------
clear_video() {
    [ -n "$uid" ] || { note "clear: no user $user"; return; }
    run_user() { sudo -u "$user" env XDG_RUNTIME_DIR="/run/user/$uid" HOME="$(getent passwd "$user" | cut -d: -f6)" "$@"; }
    clip=/run/user/$uid/k-video-sample.mp4
    # 4 s of 1280x720 H.264, made here with the software encoder: no transfer.
    step sample-h264 180 sudo -u "$user" gst-launch-1.0 -q videotestsrc num-buffers=120 ! \
        video/x-raw,width=1280,height=720,framerate=30/1 ! openh264enc ! h264parse ! mp4mux ! \
        filesink location="$clip"
    [ -s "$clip" ] || { note "clear: no sample clip (gstreamer1.0-tools, openh264enc?)"; return; }
    step video-check 400 sudo -u "$user" env XDG_RUNTIME_DIR="/run/user/$uid" \
        /usr/libexec/t70pro/kms-video-check --decode --file "$clip"
    grep -hE "^(nodes|.*may open|capture format|gstreamer|decode-|play-file|media-hub)" "$log/video-check.txt" |
        cut -c1-220 | sed 's/^/video /' | tee -a "$summary"
    # On the screen through the compositor (Mir 4011 + qtmir's external image
    # node) and through the app's own GL (glimagesink): look at the picture.
    if [ -S "/run/user/$uid/wayland-0" ]; then
        step video-show 60 sudo -u "$user" env XDG_RUNTIME_DIR="/run/user/$uid" WAYLAND_DISPLAY=wayland-0 \
            /usr/libexec/t70pro/kms-video-check --show "$clip"
        grep -hE "^show" "$log/video-show.txt" | sed 's/^/video /' | tee -a "$summary"
        step video-show-mir-log 30 sh -c 'journalctl -b --no-pager 2> /dev/null | grep -E "External images|External-only client buffers" | tail -n 5'
        sed 's/^/video /' "$log/video-show-mir-log.txt" | cut -c1-200 | tee -a "$summary"
    else
        note "video-show: no /run/user/$uid/wayland-0 (log in first)"
    fi
    step dmesg-video 20 sh -c 'dmesg | grep -iE "vcodec|vcu|vpud|apparmor.*DENIED" | tail -n 60'
    rm -f "$clip"
}

# ---- the blit service ------------------------------------------------------
blit_service() {
    command -v svb-tool > /dev/null || { note "blit: no svb-tool (secure-video-blit-tools)"; return 1; }
    [ "$switch_on" = yes ] || { note "blit: skipped, kms-planes is off in this boot"; return 1; }
    [ "$(getprop sys.securevideoblit.enable)" = 1 ] ||
        { note "blit: the switch is on but sys.securevideoblit.enable is not 1 (journalctl -u t70pro-kms-planes.service)"; return 1; }
    # Root runs the tool here: uid 0 joins the unit's list (the service reads
    # the list at every new session) until the script ends.
    listed=$(getprop sys.securevideoblit.allow_uids)
    trap '/usr/libexec/t70pro/kms-planes start 5' EXIT
    setprop sys.securevideoblit.allow_uids "0${listed:+,$listed}"
    sleep 1
    step blit-service-log 20 sh -c 'logcat -d -s securevideoblit 2> /dev/null | tail -n 40'
    grep -hE "blitter|registered|no caller" "$log/blit-service-log.txt" | cut -c1-200 | sed 's/^/blit-service /' | tee -a "$summary"
    step blit-caps 20 svb-tool caps || { note "blit: the service does not answer; see blit-service-log.txt"; return 1; }
    step blit-token 30 svb-tool pattern --abandon
    sleep 1
    step blit-token-log 20 sh -c 'logcat -d -s securevideoblit 2> /dev/null | grep -E "session #|its client is gone" | tail -n 6'
    sed 's/^/blit-token /' "$log/blit-token-log.txt" | cut -c1-200 | tee -a "$summary"
    grep -q "its client is gone" "$log/blit-token-log.txt" || { step blit-no-token 30 svb-tool pattern --no-token; }
    # Ordinary memory to ordinary memory, read back and compared (the tool's own bars).
    step blit-normal 30 svb-tool pattern --check
    step blit-tiled 30 svb-tool pattern --tiled --check
    step blit-yuyv 30 svb-tool pattern --format YUYV --check
    step blit-xr24 30 svb-tool pattern --format XR24 --check
    step blit-bg24 30 svb-tool pattern --format BG24
    step blit-rot90 30 svb-tool pattern --rotation 90 --check
    step blit-count 60 svb-tool pattern --count 60
    tail -n 3 "$log/blit-count.txt" | sed 's/^/blit-count /' | tee -a "$summary"
    # Ordinary memory into protected memory: only the exporter's name is read.
    step blit-protected 30 svb-tool pattern --protected --size "${panel:-1280x720}"
    grep -h "exporter" "$log/blit-protected.txt" | head -n 2 | sed 's/^/blit-protected /' | tee -a "$summary"
    step dmesg-blit 20 sh -c 'dmesg | grep -iE "mdp|cmdq|\[SEC\]|sec_heap|trusted_mem" | tail -n 60'
    state_lines state-after-blit
}

# ---- the secure path on the display ---------------------------------------
secure_show() {
    command -v svb-tool > /dev/null || { note "secure: no svb-tool"; return; }
    grep -q "mtk_svp_region" "$log/blit-protected.txt" 2> /dev/null ||
        { note "secure: skipped, the blit into protected memory did not work"; return; }
    [ -n "$state" ] || note "secure: no state file; only the eye will tell"
    note "secure: stopping the display manager for about 15 s"
    systemctl stop display-manager.service
    sleep 2
    state_lines state-before-show
    # First with the standard import (drmPrimeFDToHandle), as Mir does it.
    timeout 40 svb-tool pattern --protected --size "${panel:-1280x720}" --card "$card" --show 8 > "$log/secure-show.txt" 2>&1 &
    show=$!
    sleep 4
    state_lines state-during-show
    wait "$show"
    note "secure-show: exit $?"
    state_lines state-after-show
    if ! grep -q "secure-mode=1" "$log/state-during-show.txt" 2> /dev/null; then
        # The vendor driver's own import call, to tell an import problem from a display one.
        timeout 40 svb-tool pattern --protected --size "${panel:-1280x720}" --card "$card" --show 8 --sec-ioctl > "$log/secure-show-ioctl.txt" 2>&1 &
        show=$!
        sleep 4
        state_lines state-during-show-ioctl
        wait "$show"
        note "secure-show-ioctl: exit $?"
    fi
    step dmesg-secure 20 sh -c 'dmesg | grep -iE "secure mode|\[SEC\]|sec buffer in non-sec|no secure|import_secure|not done after|DSI_UNDERRUN|translation fault|cmdq.*err" | tail -n 80'
    grep -hE "secure mode (on|off)" "$log/dmesg-secure.txt" | tail -n 4 | cut -c1-160 | sed 's/^/dmesg /' | tee -a "$summary"
    systemctl start display-manager.service
    note "secure: display manager started again. Were the colour bars on the panel for 8 s? (write it down)"
}

baseline
case "$what" in
clear) clear_video ;;
blit) blit_service ;;
secure) blit_service && secure_show ;;
all) clear_video; blit_service && secure_show ;;
esac
note "log: $log"
