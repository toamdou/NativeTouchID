#!/bin/bash
set -euo pipefail
export PATH=/usr/bin:/bin:/usr/sbin:/sbin LC_ALL=C COPYFILE_DISABLE=1
umask 077
die() { echo "FT9365 • $*" >&2; exit 1; }
hash() { shasum -a 256 "$1" | awk '{print $1}'; }
mode=${1:-install}
case "$mode" in install|--undo|--check) ;; *) die '参数仅支持 --check 或 --undo' ;; esac
[[ $# -le 1 ]] || exit 1
# Refuse an upgrade before privilege escalation, opening USB or mounting EFI.
if [[ $mode == install ]]; then
    for item in /usr/local/libexec/ntidd /Library/FT9365 /Library/LaunchDaemons/com.lzhoang2801.ntidd.plist; do
        [[ ! -e $item && ! -L $item ]] || die '已经安装指纹服务，禁止使用首次安装包覆盖。'
    done
    if pgrep -x ntidd >/dev/null; then die '指纹服务运行中，取消传感器探测。'; fi
fi
if [[ $mode != --check && $EUID != 0 ]]; then
    echo '星耀 14 · FT9365 | 需要管理员授权以备份及配置 OpenCore、Touch ID 服务与 sudo。'
    echo '第三方指纹方案没有 Apple Secure Enclave 的安全保证。不会清空指纹或自动重启。'
    self=$(cd "$(dirname "$0")" && pwd -P)/$(basename "$0")
    exec osascript - "$self" "$mode" <<'OSA'
on run argv
    return do shell script "/bin/bash " & quoted form of (item 1 of argv) & " " & quoted form of (item 2 of argv) with administrator privileges
end run
OSA
fi
if [[ $mode == --check && $EUID != 0 ]]; then
    tmp=$(mktemp -d "${TMPDIR:-/private/tmp}/FT9365.XXXXXXXX")
else
    tmp=$(mktemp -d /private/tmp/FT9365.XXXXXXXX)
fi
mounted=''
writing=0
cleanup() {
    local status=$?
    trap - EXIT INT TERM HUP
    set +e
    if [[ $writing == 1 ]]; then
        echo "安装中断，正在回退。备份位于 $back" >&2
        (set -e; restore)
        if [[ $? != 0 ]]; then echo "自动回退失败，请检查 $back" >&2; fi
    fi
    if [[ -n $mounted ]]; then diskutil unmount "$mounted" || echo '请手动卸载 EFI'; fi
    rm -rf "$tmp"
    exit "$status"
}
trap cleanup EXIT
trap 'exit 1' INT TERM HUP
sed '1,/^__FT9365_ARCHIVE__$/d' "$0" | base64 -D > "$tmp/payload.tgz"
[[ $(hash "$tmp/payload.tgz") == @DIGEST@ ]] || die '安装文件损坏，请重新下载。'
cd "$tmp"
tar --no-same-owner -xzf payload.tgz
codesign --verify --strict ntidd
codesign --verify --strict ntidctl
if [[ $mode == --check ]]; then echo '安装包完整，程序签名校验通过。'; exit 0; fi
[[ $(uname -m) == x86_64 && $(uname -r) == 25.* ]] || die '需要 x86_64 macOS Tahoe。'
if [[ $mode == install ]]; then
    [[ $(sysctl -n machdep.cpu.brand_string) == *'H 255'* ]] || die '此版本仅适配 H 255。'
    ./ntidd --list-sensors | grep -E '^ft9365 .*present=1 ' || die '未找到唯一的 FT9365 2808:1579。'
    [[ -f /usr/lib/pam/pam_tid.so.2 ]] || die '缺少系统 pam_tid。'
fi
info() { diskutil info -plist "$1" | plutil -extract "$2" raw -o - -; }
locate() {
    local d mp content chosen='' count=0
    diskutil list -plist internal physical | plutil -extract AllDisks xml1 -o - - > disks.xml
    for d in $(sed -nE 's/^[[:space:]]*<string>(disk[0-9]+s[0-9]+)<\/string>$/\1/p' disks.xml); do
        content=$(info "$d" Content) || die "无法确定 $d 分区类型，未写入。"
        [[ $content == EFI ]] || continue
        mp=$(info "$d" MountPoint)
        if [[ -z $mp ]]; then
            diskutil mount readOnly nobrowse "$d"
            mounted=$d
            mp=$(info "$d" MountPoint)
        fi
        [[ -n $mp ]] || die '无法读取 EFI。'
        if [[ -f $mp/EFI/OC/OpenCore.efi && -f $mp/EFI/OC/config.plist ]]; then
            chosen=$d
            count=$((count+1))
        fi
        if [[ -n $mounted ]]; then diskutil unmount "$mounted"; mounted=''; fi
    done
    [[ $count == 1 ]] || die "找到 $count 个内置 OpenCore，无法唯一确定安装位置。"
    mp=$(info "$chosen" MountPoint)
    if [[ -z $mp ]]; then
        diskutil mount nobrowse "$chosen"
        mounted=$chosen
        mp=$(info "$chosen" MountPoint)
    fi
    [[ -n $mp && $(info "$chosen" FilesystemType) == msdos ]] || die '需要 FAT EFI 分区。'
    volume=$mp
    diskID=$(info "$chosen" DiskUUID)
    [[ -n $diskID ]] || die '分区标识缺失。'
}
locate
root=''
source ./configure.sh
configure
exit 0
__FT9365_ARCHIVE__
