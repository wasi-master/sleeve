#!/bin/sh
# Sleeve launcher. Works from KUAL (stock UI running) and from KOReader.
# Borrows the screen: saves the framebuffer, pauses whoever owns it, runs
# the UI, then hands everything back, also when the UI crashes.
#   launch.sh          open Sleeve
#   launch.sh --stop   stop the background music daemon
DIR=/mnt/us/extensions/sleeve
BIN="$DIR/bin/sleeve"
LOCK=/tmp/sleeve-ui.pid
DUMP=/var/tmp/sleeve-fb.dump
LOG=/mnt/us/.sleeve/launch.log

if [ "$1" = "--stop" ]; then
    "$BIN" ctl QUIT >/dev/null 2>&1
    exit 0
fi

# Detach from KUAL/KOReader so their exit or menu closing can't kill us.
if [ "$1" != "--fg" ]; then
    setsid "$0" --fg </dev/null >/dev/null 2>&1 &
    exit 0
fi

if [ -f "$LOCK" ] && kill -0 "$(cat "$LOCK")" 2>/dev/null; then
    exit 0
fi
echo $$ >"$LOCK"
mkdir -p /mnt/us/.sleeve
exec >>"$LOG" 2>&1
echo "--- $(date) launch"

KO_PIDS="$(pidof reader.lua)"
STOCK=no
[ -z "$KO_PIDS" ] && STOCK=yes

# Let KUAL's menu, the library's script launcher or KOReader's menu finish
# drawing before we take over. The library brings the home screen back after
# a script returns, which takes a moment longer.
if [ "$STOCK" = "yes" ]; then sleep 2; else usleep 500000 2>/dev/null || sleep 1; fi

restore() {
    trap - EXIT INT TERM HUP
    lipc-set-prop com.lab126.powerd preventScreenSaver 0
    # a UI that crashed while the Kindle slept left Amazon's screensaver unloaded
    if [ -f /var/tmp/sleeve-blanket ]; then
        while read -r m; do lipc-set-prop com.lab126.blanket load "$m"; done </var/tmp/sleeve-blanket
        rm -f /var/tmp/sleeve-blanket
    fi
    if [ -f "$DUMP" ]; then
        cat "$DUMP" >/dev/fb0
        rm -f "$DUMP"
    fi
    if [ "$STOCK" = "yes" ]; then
        killall -CONT awesome 2>/dev/null
        lipc-set-prop com.lab126.pillow disableEnablePillow enable
        # make the stock UI repaint itself
        lipc-set-prop com.lab126.appmgrd start app://com.lab126.booklet.home
    fi
    "$BIN" flash
    [ -n "$KO_PIDS" ] && kill -CONT $KO_PIDS
    rm -f "$LOCK"
    echo "restored"
}

cat /dev/fb0 >"$DUMP"
trap restore EXIT INT TERM HUP

if [ "$STOCK" = "yes" ]; then
    lipc-set-prop com.lab126.pillow disableEnablePillow disable
    killall -STOP awesome 2>/dev/null
else
    kill -STOP $KO_PIDS
fi
lipc-set-prop com.lab126.powerd preventScreenSaver 1

# Run from a copy in RAM: /mnt/us is a FUSE filesystem, and replacing
# bin/sleeve there while it runs crashes it. The daemon does the same.
run_ui() {
    RUN="$BIN"
    if cp "$BIN" /var/tmp/sleeve-ui.new 2>/dev/null && mv /var/tmp/sleeve-ui.new /var/tmp/sleeve-ui; then
        RUN=/var/tmp/sleeve-ui
    fi
    SLEEVE_APP_DIR="$DIR" LD_LIBRARY_PATH="$DIR/lib" "$RUN" ui
    code=$?
    echo "ui exit: $code"
}

# 42: an update is to be put in place (Settings, About & reset). Sleeve opens again after
# it, the new version or, if that failed, the old one. The braces make the shell
# read all of this first: the update replaces this very file.
{
    run_ui
    if [ "$code" = 42 ] && [ -f /mnt/us/.sleeve/update ]; then
        zip="$(cat /mnt/us/.sleeve/update)"
        rm -f /mnt/us/.sleeve/update
        cp "$DIR/install.sh" /var/tmp/sleeve-install.sh
        if said="$(SLEEVE_UPDATING=1 sh /var/tmp/sleeve-install.sh "$zip" 2>&1)"; then rm -f "$zip"
        else echo "$said" | tail -n 1 >/mnt/us/.sleeve/update-failed; fi
        echo "$said"
        run_ui
    fi
    exit 0
}
