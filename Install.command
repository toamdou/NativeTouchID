#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
pkg='Xingyao14-Touch-R39-Offline-1.0.zip'
[[ -f "$pkg" ]] || { echo "请将 $pkg 放在脚本旁，或直接双击解压后的 Install.command。"; exit 1; }
echo '26df35ca8b57f0488e7d87e585e090018b1871f8846e87a6fe2b4bb4d0350782  Xingyao14-Touch-R39-Offline-1.0.zip' | /usr/bin/shasum -a 256 -c -
dir=$(/usr/bin/mktemp -d)
trap 'rm -rf "$dir"' EXIT
/usr/bin/unzip -q "$pkg" -d "$dir"
/bin/bash "$dir/Xingyao14-Touch-R39-Offline-1.0/Install.command" "$@"
