#!/bin/sh
# Installs or updates Sleeve. Every way of installing ends up here: the library
# tile "Install Sleeve", the one-line command, KPM, KOReader and an update sent
# from a phone.
#   install.sh                 a Sleeve-*.zip on the drive, or else a download
#   install.sh FILE.zip        that file
#   install.sh --uninstall     removes Sleeve; music and settings stay
# The version it replaces is kept in .sleeve-backup/app.

RELEASES="${SLEEVE_RELEASES:-@RELEASES@}"   # where latest.txt and the zips are; empty: no downloads
R="${SLEEVE_ROOT:-/mnt/us}"
APP="$R/extensions/sleeve"
OLD="$R/.sleeve-backup"
NEW="$R/.sleeve-new"

say() { echo "$*"; }
die() { say "$*"; rm -rf "$NEW"; exit 1; }

is_open() { ps axw 2>/dev/null | grep -v grep | grep -qE "bin/sleeve ui|sleeve-ui ui"; }

# Sleeve's own tile, and not something else with that name.
ours() { [ -f "$1" ] && grep -q "extensions/sleeve/launch.sh" "$1"; }

uninstall() {
    is_open && die "Sleeve is open. Close it with its X first."
    [ ! -x "$APP/bin/sleeve" ] || "$APP/bin/sleeve" ctl QUIT >/dev/null 2>&1
    rm -rf "$APP" "$OLD/app" "$NEW" "$R/koreader/plugins/sleeve.koplugin"
    ours "$R/documents/Sleeve.sh" && rm -f "$R/documents/Sleeve.sh"
    say "Sleeve is removed. Your music and playlists are untouched."
    say "Settings and history are still in the hidden folder .sleeve."
}

# Prints the path of the newest zip someone left on the drive.
find_zip() {
    ls -t "$R"/Sleeve-[0-9]*.zip "$R"/documents/Sleeve-[0-9]*.zip "$R"/downloads/Sleeve-[0-9]*.zip 2>/dev/null | head -n 1
}

download() {
    [ -n "$RELEASES" ] || die "No Sleeve-*.zip found. Copy it to the Kindle's drive, next to the documents folder, and try again."
    say "Looking for the newest Sleeve..."
    info="$(curl -fsSL --connect-timeout 20 "$RELEASES/latest.txt")" || die "Couldn't reach the download. Is Wi-Fi on?"
    ver="$(echo "$info" | sed -n 's/^version=\([0-9.]*\)$/\1/p')"
    sum="$(echo "$info" | sed -n 's/^sha256=\([0-9a-f]*\)$/\1/p')"
    [ -n "$ver" ] && [ ${#sum} -eq 64 ] || die "The download page didn't make sense. Try again later."
    if [ -x "$APP/bin/sleeve" ] && "$APP/bin/sleeve" version 2>/dev/null | grep -q " $ver\$"; then
        say "Sleeve $ver is already the newest."
        exit 0
    fi
    say "Downloading Sleeve $ver..."
    ZIP="$NEW/Sleeve-$ver.zip"
    curl -fsSL --connect-timeout 20 --retry 2 -o "$ZIP" "$RELEASES/Sleeve-$ver.zip" || die "The download failed. Try again."
    [ "$(sha256sum "$ZIP" | cut -d ' ' -f 1)" = "$sum" ] || die "The download was damaged. Try again."
}

main() {
    if [ "$1" = --uninstall ]; then uninstall; exit 0; fi

    if [ "$R" = /mnt/us ] && [ ! -e /lib/ld-linux-armhf.so.3 ]; then
        die "This Kindle's software is too old for Sleeve. It needs 5.16.3 or newer."
    fi
    [ -n "$SLEEVE_UPDATING" ] || ! is_open || die "Sleeve is open. Close it with its X first."
    free="$(df -k "$R" | awk 'END { print $(NF - 2) }')"
    [ "$free" -ge 40000 ] 2>/dev/null || die "The Kindle is nearly full. Sleeve needs 40 MB free to install."

    rm -rf "$NEW"
    mkdir -p "$NEW" "$R/extensions" "$R/documents" "$R/music" "$OLD" || die "Couldn't write to the Kindle."
    found=
    ZIP="$1"
    [ -n "$ZIP" ] || { ZIP="$(find_zip)"; found="$ZIP"; }
    [ -n "$ZIP" ] || download
    [ -f "$ZIP" ] || die "There is no $ZIP"

    say "Unpacking..."
    unzip -qo "$ZIP" -d "$NEW/files" >/dev/null 2>&1 || die "The zip is damaged. Copy or download it again."
    F="$NEW/files"
    [ -f "$F/extensions/sleeve/launch.sh" ] || die "That zip isn't Sleeve."
    chmod +x "$F/extensions/sleeve/bin/"* "$F/extensions/sleeve/"*.sh 2>/dev/null
    ver="$("$F/extensions/sleeve/bin/sleeve" version 2>/dev/null)"
    [ -n "$ver" ] || die "This version doesn't run on this Kindle. Nothing was changed."

    # the old one steps aside only now that the new one is known to run
    [ ! -x "$APP/bin/sleeve" ] || "$APP/bin/sleeve" ctl QUIT >/dev/null 2>&1
    if [ -d "$APP" ]; then
        rm -rf "$OLD/app"
        mv "$APP" "$OLD/app" || die "Couldn't move the old version away. Nothing was changed."
    fi
    if ! mv "$F/extensions/sleeve" "$APP"; then
        rm -rf "$APP"
        [ ! -d "$OLD/app" ] || mv "$OLD/app" "$APP"
        die "Couldn't put Sleeve in place. The old version is back."
    fi
    [ ! -d "$OLD/app/helper" ] || mv "$OLD/app/helper" "$APP/helper"   # the on-Kindle helper is installed apart

    if [ ! -e "$R/documents/Sleeve.sh" ] || ours "$R/documents/Sleeve.sh"; then
        cp "$F/documents/Sleeve.sh" "$R/documents/Sleeve.sh"
    fi
    if [ -d "$R/koreader/plugins" ]; then
        rm -rf "$R/koreader/plugins/sleeve.koplugin"
        cp -R "$F/koreader/plugins/sleeve.koplugin" "$R/koreader/plugins/"
    fi
    [ -e "$R/music/README.txt" ] || cp "$F/music/README.txt" "$R/music/" 2>/dev/null
    rm -rf "$NEW"
    [ -z "$found" ] || rm -f "$found"
    rm -f "$R/documents/"Install?Sleeve*.sh   # its job is done
    sync
    say "$ver is installed."
    say "Open it from your library, KUAL or KOReader. Music goes in the music folder."
}

# The whole file is read before anything runs, as it may replace itself.
main "$@"; exit 0
