#!/bin/sh
# Puts the files people download in dist/release, from what build.sh left in
# dist. package/releases.txt holds the address they will be at (one line, no
# slash at the end; on GitHub https://github.com/WHO/WHAT/releases/latest/download).
# While it is empty the installers only take a zip that is on the Kindle.
set -e
cd "$(dirname "$0")"
VER=$(sed -n 's|.*<version>\(.*\)</version>.*|\1|p' dist/extensions/sleeve/config.xml)
URL=$(tr -d ' \r\n' < package/releases.txt)
export COPYFILE_DISABLE=1
P=build/release D=dist/release
rm -rf $P $D && mkdir -p $P/music $P/kpm $D

sed "s|@RELEASES@|$URL|" package/install.sh > $P/install.sh
ICON=$(base64 < assets/icon/sleeve-icon.jpg | tr -d '\n')
rm -rf dist/documents && mkdir -p dist/documents
sed "s|@ICON@|$ICON|" package/Sleeve.sh > dist/documents/Sleeve.sh

# the app's own copy, for updates, and KOReader's, for when only the plugin is there
cp $P/install.sh dist/extensions/sleeve/install.sh
cp $P/install.sh dist/koreader/plugins/sleeve.koplugin/install.sh

# 1. One zip that mirrors the Kindle's drive: unzip onto it, or copy it whole
#    beside "Install Sleeve.sh".
cp package/music-README.txt $P/music/README.txt
Z=$PWD/$D/Sleeve-$VER.zip
(cd dist && zip -qr -X "$Z" extensions documents koreader)
(cd $P && zip -qr -X "$Z" music)

# 2. The library tile that installs it. Without DontUseFBInk its words show on screen.
{ echo '#!/bin/sh'; echo '# Name: Install Sleeve'; echo '# Author: Sleeve'; echo "# Icon: data:image/jpeg;base64,$ICON"; sed 1d $P/install.sh; } > "$D/Install-Sleeve.sh"

# 3. For the one-line command, and what it checks the download against.
cp $P/install.sh $D/install.sh
SUM=$(shasum -a 256 "$Z" | cut -d ' ' -f 1)
printf 'version=%s\nsha256=%s\n' "$VER" "$SUM" > $D/latest.txt

# 4. KOReader's plugin by itself.
(cd dist/koreader/plugins && zip -qr -X "$OLDPWD/$D/Sleeve-KOReader-plugin.zip" sleeve.koplugin)

# 5. KPM, the KindleModding package manager.
cp package/kpm/*.sh $P/kpm/
cp $P/install.sh $P/kpm/sleeve-install.sh
cp "$Z" $P/kpm/Sleeve.zip
cat > $P/kpm/manifest.json <<J
{
  "manifest_version": 2,
  "id": "sleeve",
  "name": "Sleeve",
  "author": "Wasi Master",
  "description": "A music player for e-ink Kindles",
  "version": [$(echo "$VER" | tr . ,)],
  "dependencies": [],
  "supported_platforms": ["kindlehf"]
}
J
(cd $P/kpm && tar -czf "$OLDPWD/$D/sleeve_${VER}_kindlehf.kpkg" *)
rm -rf dist/zip
ls -la $D
