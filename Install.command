#!/bin/bash
set -euo pipefail
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
curl --proto '=https' --proto-redir '=https' --retry 2 -fsSL 'https://github.com/toamdou/NativeTouchID/releases/download/1.0/Xingyao14-Touch-1.0.zip' -o "$dir/package.zip"
echo 'f2b560ce53316537d3ad79c92c1d912f95ce82463b8523fd3472d3a30da361c4  package.zip' | (cd "$dir" && shasum -a 256 -c -)
unzip -q "$dir/package.zip" -d "$dir"
bash "$dir/Xingyao14-Touch-1.0/Install.command" "$@"
