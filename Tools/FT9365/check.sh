#!/bin/bash
set -eu
cd "$(dirname "$0")"
umask 077
out=${1:?output directory}
mkdir -p "$out/tmp"
export TMPDIR=$(cd "$out/tmp" && pwd)
swiftc -O -module-cache-path "$TMPDIR/modules" AuthCheck.swift -o "$out/AuthCheck"
codesign -fs - "$out/AuthCheck"
codesign --verify --strict "$out/AuthCheck"
swiftc -O -module-cache-path "$TMPDIR/modules" AccessMatrix.swift -o "$out/AccessMatrix"
codesign -fs - "$out/AccessMatrix"
codesign --verify --strict "$out/AccessMatrix"
swiftc -O -module-cache-path "$TMPDIR/modules" WebCheck.swift -o "$out/WebCheck"
codesign -fs - "$out/WebCheck"
codesign --verify --strict "$out/WebCheck"
install -m700 TouchID.command auth_events.py webcheck.py safari.py "$out/"
python3 -IB test_auth_events.py
"$out/AuthCheck"
