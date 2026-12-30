#!/bin/bash
# Maintainer only. Input directory holds the signed daemon and CLI, upstream
# release kext, ocvalidate 1.0.8, OpenCore.txt and LGPL.txt (LGPL 2.1).
set -euo pipefail
export COPYFILE_DISABLE=1 PATH=/usr/bin:/bin:/usr/sbin:/sbin
src=$(cd "$1" && pwd)
cd "$(dirname "$0")"
# Only the verified display-idle build may carry this source revision.
echo "df21beaa498b6b2134f739a8cbc350aa69e83da8d2935860e8ffee7853c69476  $src/ntidd" | shasum -a 256 -c -
codesign --verify --strict "$src/ntidd"
tmp=$(mktemp -d "${TMPDIR:?}/FT9365-build.XXXXXXXX")
trap 'rm -rf "$tmp"; rm -f "$tmp.tar.gz"' EXIT
cp -R "$src"/{ntidd,ntidctl,NativeTouchID.kext,ocvalidate,OpenCore.txt,LGPL.txt} configure.sh ../../LICENSE "$tmp/"
sed -e 's,/usr/local/libexec/ntidd,/Library/FT9365/ntidd,' -e 's,>auto<,>ft9365<,' ../../NativeTouchID/daemon/com.lzhoang2801.ntidd.plist > "$tmp/com.lzhoang2801.ntidd.plist"
plutil -lint "$tmp/com.lzhoang2801.ntidd.plist"
cat > "$tmp/SOURCES.txt" <<'EOF'
NativeTouchID 1.0.1 kext https://github.com/lzhoang2801/NativeTouchID/releases/tag/1.0.1
FT9365 daemon, CLI, relinking instructions and exact submodule revision
https://github.com/toamdou/NativeTouchID/tree/443b879da4b9daffa3609369f8c51e4f5374f553
git clone --recursive https://github.com/toamdou/NativeTouchID.git
cd NativeTouchID && git checkout 443b879 && git submodule update --init --recursive
bash Tools/build-daemon-clang.sh
Milan code (LGPL 2.1 or later) Copyright 2026 goodix-fp-linux-dev contributors
https://github.com/seaweeduk/goodix53x5-libfprint/tree/32e17c417e4c6c296f735e442eaf0dbd0200a7b2
ocvalidate https://github.com/acidanthera/OpenCorePkg/tree/1.0.8
EOF
tar --uid 0 --gid 0 --uname root --gname wheel -czf "$tmp.tar.gz" -C "$tmp" .
digest=$(shasum -a 256 "$tmp.tar.gz" | awk '{print $1}')
out=../../Install-FT9365.command
sed "s/@DIGEST@/$digest/" installer.sh > "$out"
base64 -b 76 -i "$tmp.tar.gz" >> "$out"
rm "$tmp.tar.gz"
chmod 755 "$out"
"$out" --check
shasum -a 256 "$out"
zip -X -j ../../FT9365.zip "$out"
(cd ../.. && shasum -a 256 FT9365.zip Install-FT9365.command > FT9365.sha256 && shasum -a 256 -c FT9365.sha256)
