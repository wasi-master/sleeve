#!/bin/sh
# The installer against a made-up Kindle drive: fresh, update, damaged and
# foreign zips, a version that won't run, downloads, removal.
cd "$(dirname "$0")/.."
T=$(mktemp -d); trap 'rm -rf "$T"; [ -z "$SRV" ] || kill $SRV' EXIT
fails=0
ok() { if eval "$2"; then echo "ok    $1"; else echo "FAIL  $1"; fails=$((fails + 1)); fi; }
K=$T/kindle; export SLEEVE_ROOT=$K
run() { out=$(dash "$T/install.sh" "$@" 2>&1); rc=$?; }
sed "s|@RELEASES@||" package/install.sh > "$T/install.sh"
command -v sha256sum >/dev/null || { mkdir "$T/bin"; printf '#!/bin/sh\nexec shasum -a 256 "$@"\n' > "$T/bin/sha256sum"; chmod +x "$T/bin/sha256sum"; PATH=$T/bin:$PATH; }

# make VERSION: a zip whose sleeve is a script that says its version
make() {
    rm -rf "$T/z"; mkdir -p "$T/z/extensions/sleeve/bin" "$T/z/documents" "$T/z/music" "$T/z/koreader/plugins/sleeve.koplugin"
    printf '#!/bin/sh\n[ "$1" != version ] || %s\n' "${2:-echo sleeve $1}" > "$T/z/extensions/sleeve/bin/sleeve"
    chmod +x "$T/z/extensions/sleeve/bin/sleeve"
    cp package/launch.sh "$T/z/extensions/sleeve/"; cp package/Sleeve.sh "$T/z/documents/"
    echo hi > "$T/z/music/README.txt"; echo $1 > "$T/z/koreader/plugins/sleeve.koplugin/main.lua"
    rm -f "$T/Sleeve-$1.zip"; (cd "$T/z" && zip -qr "$T/Sleeve-$1.zip" .)
}
is() { [ "$("$K/extensions/sleeve/bin/sleeve" version)" = "sleeve $1" ]; }
make 1.0.0; make 1.1.0; make 1.2.0 "exit 127"
mkdir -p "$K/documents"

run; ok "nothing to install: says what to do" '[ $rc = 1 ] && echo "$out" | grep -q "No Sleeve"'
cp "$T/Sleeve-1.0.0.zip" "$K/"; : > "$K/documents/Install Sleeve.sh"
run; ok "a zip on the drive" '[ $rc = 0 ] && is 1.0.0 && [ -f "$K/documents/Sleeve.sh" ] && [ -f "$K/music/README.txt" ]'
ok "leaves no zip, installer or scraps" '[ ! -e "$K/Sleeve-1.0.0.zip" ] && [ ! -e "$K/documents/Install Sleeve.sh" ] && [ ! -e "$K/.sleeve-new" ] && [ ! -e "$K/koreader" ]'
mkdir -p "$K/.sleeve" "$K/extensions/sleeve/helper" "$K/koreader/plugins"; echo mine > "$K/.sleeve/settings.conf"; echo h > "$K/extensions/sleeve/helper/x"; echo song > "$K/music/a.mp3"
run "$T/Sleeve-1.1.0.zip"
ok "an update keeps settings, music, helper and the old version" 'is 1.1.0 && [ -f "$K/.sleeve/settings.conf" ] && [ -f "$K/music/a.mp3" ] && [ -f "$K/extensions/sleeve/helper/x" ] && [ "$("$K/.sleeve-backup/app/bin/sleeve" version)" = "sleeve 1.0.0" ]'
ok "a zip given by name stays; KOReader gets its plugin" '[ -f "$T/Sleeve-1.1.0.zip" ] && grep -q 1.1.0 "$K/koreader/plugins/sleeve.koplugin/main.lua"'
run "$T/Sleeve-1.2.0.zip"; ok "one that does not run changes nothing" '[ $rc = 1 ] && is 1.1.0'
head -c 900 "$T/Sleeve-1.0.0.zip" > "$K/Sleeve-9.zip"; run; ok "a damaged zip changes nothing and stays" '[ $rc = 1 ] && is 1.1.0 && [ -e "$K/Sleeve-9.zip" ]'; rm "$K/Sleeve-9.zip"
printf '#!/bin/sh\nsleep 5\n' > "$T/sleeve-ui"; chmod +x "$T/sleeve-ui"; "$T/sleeve-ui" ui & O=$!
run "$T/Sleeve-1.0.0.zip"; ok "waits for Sleeve to be closed" '[ $rc = 1 ] && is 1.1.0 && echo "$out" | grep -q "is open"'; kill $O; wait $O 2>/dev/null
(cd "$T" && echo x > other && zip -q other.zip other); run "$T/other.zip"; ok "some other zip is refused" '[ $rc = 1 ] && echo "$out" | grep -q "isn.t Sleeve"'
echo "# mine" > "$K/documents/Sleeve.sh"; run "$T/Sleeve-1.0.0.zip"; ok "a file of yours called Sleeve.sh is left alone" 'is 1.0.0 && grep -q "# mine" "$K/documents/Sleeve.sh"'

# downloads
mkdir "$T/www"; make 2.0.0; cp "$T/Sleeve-2.0.0.zip" "$T/www/"
sum=$(shasum -a 256 "$T/www/Sleeve-2.0.0.zip" | cut -d ' ' -f 1); printf 'version=2.0.0\nsha256=%s\n' "$sum" > "$T/www/latest.txt"
python3 -m http.server -b 127.0.0.1 -d "$T/www" 8391 >/dev/null 2>&1 & SRV=$!; sleep 1
export SLEEVE_RELEASES=http://127.0.0.1:8391
run; ok "a download" '[ $rc = 0 ] && is 2.0.0'
run; ok "already the newest" '[ $rc = 0 ] && echo "$out" | grep -q already'
printf 'version=2.0.1\nsha256=%s\n' "$sum" > "$T/www/latest.txt"; echo junk > "$T/www/Sleeve-2.0.1.zip"
run; ok "a download that doesn't match its checksum" '[ $rc = 1 ] && is 2.0.0 && echo "$out" | grep -q damaged'
echo "<html>" > "$T/www/latest.txt"; run; ok "a page that isn't ours" '[ $rc = 1 ] && is 2.0.0'
SLEEVE_RELEASES=http://127.0.0.1:1 run; ok "no internet" '[ $rc = 1 ] && is 2.0.0'

cp package/Sleeve.sh "$K/documents/Sleeve.sh"; run --uninstall
ok "removal keeps music and settings" '[ ! -e "$K/extensions/sleeve" ] && [ ! -e "$K/documents/Sleeve.sh" ] && [ -f "$K/music/a.mp3" ] && [ -f "$K/.sleeve/settings.conf" ]'

# the launcher: Sleeve asks for an update, gets it, and opens again as the new one
L=$T/l; mkdir -p "$L/mnt" "$L/fake" "$L/tmp"
mk() { make $1; cat > "$T/z/extensions/sleeve/bin/sleeve" <<S
#!/bin/sh
case "\$1" in
version) echo "sleeve $1";;
ui) echo "ui $1" >> $L/log; [ ! -f $L/ask ] || { rm $L/ask; echo "$L/mnt/Sleeve-$2.zip" > $L/mnt/.sleeve/update; exit 42; };;
*) echo "$1: \$*" >> $L/log;;
esac
S
    sed "s|@RELEASES@||" package/install.sh > "$T/z/extensions/sleeve/install.sh"
    sed "s|/mnt/us|$L/mnt|g; s|/var/tmp|$L/tmp|g; s|/tmp/sleeve-ui|$L/tmp/sleeve-ui|g; s|/dev/fb0|$L/fb|g" package/launch.sh > "$T/z/extensions/sleeve/launch.sh"
    rm -f "$T/Sleeve-$1.zip"; (cd "$T/z" && zip -qr "$T/Sleeve-$1.zip" .); }
for c in pidof setsid killall lipc-set-prop usleep sleep; do printf '#!/bin/sh\nexit 1\n' > "$L/fake/$c"; done; chmod +x "$L/fake/"*
sh() { command dash "$@"; }
printf '#!/bin/sh\nexec dash "$@"\n' > "$L/fake/sh"; chmod +x "$L/fake/sh"; : > "$L/fb"
export SLEEVE_ROOT=$L/mnt; unset SLEEVE_RELEASES
mk 3.0.0 3.1.0; mk 3.1.0 x; run "$T/Sleeve-3.0.0.zip"; mkdir -p "$L/mnt/.sleeve"
cp "$T/Sleeve-3.1.0.zip" "$L/mnt/"; : > "$L/ask"; : > "$L/log"
PATH=$L/fake:$PATH dash "$L/mnt/extensions/sleeve/launch.sh" --fg
ok "an update from inside Sleeve" '[ "$(grep ^ui "$L/log" | tr "\n" " ")" = "ui 3.0.0 ui 3.1.0 " ] && [ ! -e "$L/mnt/Sleeve-3.1.0.zip" ] && [ ! -e "$L/tmp/sleeve-ui.pid" ] && tail -n 1 "$L/mnt/.sleeve/launch.log" | grep -q restored'
echo junk > "$L/mnt/Sleeve-x.zip"; mk 3.1.0 x; : > "$L/ask"; : > "$L/log"; PATH=$L/fake:$PATH dash "$L/mnt/extensions/sleeve/launch.sh" --fg
ok "one that fails: the old one opens and knows why" '[ "$(grep ^ui "$L/log" | tr "\n" " ")" = "ui 3.1.0 ui 3.1.0 " ] && grep -q damaged "$L/mnt/.sleeve/update-failed"'
export SLEEVE_ROOT=$K

# what package.sh made
if [ -d dist/release ]; then
    for f in dist/release/*.sh package/launch.sh package/kpm/*.sh; do dash -n "$f" || fails=$((fails + 1)); done
    mkdir "$T/kpm"; tar -xzf dist/release/*.kpkg -C "$T/kpm"
    ok "the KPM package" 'python3 -c "import json,sys;m=json.load(open(sys.argv[1]));assert m[\"id\"]==\"sleeve\" and len(m[\"version\"])==3" "$T/kpm/manifest.json" && [ -f "$T/kpm/install.sh" ] && unzip -tq "$T/kpm/Sleeve.zip" >/dev/null'
    cp "$T/Sleeve-1.1.0.zip" "$T/kpm/Sleeve.zip"; rm -f "$T/kpm/out"
    (unset SLEEVE_RELEASES; dash "$T/kpm/install.sh") >/dev/null 2>&1; ok "KPM installs" 'is 1.1.0 && [ ! -e "$T/kpm/Sleeve.zip" ]'
    dash "$T/kpm/uninstall.sh" upgrade; ok "KPM upgrade leaves it in place" 'is 1.1.0'
    dash "$T/kpm/uninstall.sh" >/dev/null; ok "KPM removes it" '[ ! -e "$K/extensions/sleeve" ]'
fi
echo "$fails failed"; [ $fails = 0 ]
