#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
pkg='Xingyao14-Touch-R48-Offline-1.0.zip'
[[ -f "$pkg" ]] || { echo "请将 $pkg 放在脚本旁，或直接双击解压后的 Install.command。"; exit 1; }
echo '4d4ebb4d9fba6612c6b0c8fbb39244fd6e138b5735b27a42e4d914cae4fd9a1f  Xingyao14-Touch-R48-Offline-1.0.zip' | /usr/bin/shasum -a 256 -c -
dir=$(/usr/bin/mktemp -d)
trap 'rm -rf "$dir"' EXIT
/usr/bin/unzip -q "$pkg" -d "$dir"
/bin/bash "$dir/Xingyao14-Touch-R48-Offline-1.0/Install.command" "$@"
