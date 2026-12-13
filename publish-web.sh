#!/bin/sh
# Puts dist/web, the browser demo, on the gh-pages branch that GitHub Pages
# serves. Run build-web.sh first. The branch holds one commit, replaced each time.
set -e
cd "$(dirname "$0")"
[ -f dist/web/sleeve.wasm ] || { echo "Run ./build-web.sh first."; exit 1; }
I=$PWD/.git/pages-index
rm -f "$I"
T=$(cd dist/web && GIT_DIR=$(cd ../.. && git rev-parse --absolute-git-dir) GIT_WORK_TREE=$PWD GIT_INDEX_FILE=$I sh -c 'git add -A -f . && git write-tree')
rm -f "$I"
git push -f origin "$(git commit-tree "$T" -m "Browser demo of $(sed -n 's/#define SLEEVE_VERSION "\(.*\)"/\1/p' src/common.h)"):refs/heads/gh-pages"
