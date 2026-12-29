# Called inside the verified payload. Tests use a private filesystem fixture.
label=com.lzhoang2801.ntidd
job=$root/Library/LaunchDaemons/$label.plist
bin=$root/Library/FT9365
pam=$root/etc/pam.d
back=$root/var/root/FT9365-install
oc=$volume/EFI/OC
config=$oc/config.plist
k=NativeTouchID.kext
dest=$oc/Kexts/$k
scratch=$oc/ft9365.tmp
absent() { [[ ! -e $1 && ! -L $1 ]] || die "已有文件，已停止以免覆盖 $1"; }
readkey() { plutil -extract "$1" raw -o - "$config"; }
verify() {
    cmp "$back/disk" <(echo "$diskID")
    cmp "$back/installed.plist" "$config"
    cmp "$back/sudo_local" "$pam/sudo_local"
    cmp "$back/sudo" "$pam/sudo"
    cmp "$label.plist" "$job"
    for file in ntidd ntidctl; do cmp "$file" "$bin/$file"; done
    diff -r "$k" "$dest"
}
restore() {
    rm -f "$scratch"
    if ! cmp -s "$back/original.plist" "$config"; then
        cp "$back/original.plist" "$scratch"
        cmp "$back/original.plist" "$scratch"
        mv -f "$scratch" "$config"
    fi
    cmp "$back/original.plist" "$config"
    if [[ -f $back/created-pam ]]; then rm -f "$pam/sudo_local"; fi
    rm -f "$job" "$bin/ntidd" "$bin/ntidctl"
    if [[ -d $bin ]]; then rmdir "$bin"; fi
    rm -rf "$dest"
    sync
    mv "$back" "$(mktemp -d "$back.saved.XXXXXXXX")/backup"
}
configure() {
    [[ -d $oc/Kexts && -f $oc/Kexts/Lilu.kext/Contents/Info.plist && -f $config ]] || die '缺少 OpenCore 或 Lilu。'
    absent "$scratch"
    if [[ -d $back ]]; then
        echo '正在核对上次安装的文件。若文件已变更，将停止操作。'
        verify
        if [[ $mode == --undo ]]; then
            tar -xOf "$back/EFI.tar" EFI/OC/config.plist | cmp - "$back/original.plist"
            if [[ -z $root ]] && launchctl print "system/$label" >/dev/null 2>&1; then launchctl bootout "system/$label"; fi
            restore
            echo '已还原，备份已保留。请手动重启。'
        else
            echo '已安装且文件一致，无需重复写入。请在重启后前往系统设置录入指纹。'
        fi
        return
    fi
    [[ $mode == install ]] || die '没有本脚本创建的备份。'
    for file in "$dest" "$job" "$bin" "$back" "$root/usr/local/libexec/ntidd" "$oc/vault.plist" "$oc/vault.sig"; do absent "$file"; done
    [[ $(readkey Misc.Security.Vault) == Optional ]] || die '不支持启用 Vault 的 EFI。'
    ./ocvalidate "$config"
    local i path pos=-1 count
    count=$(readkey Kernel.Add)
    for ((i=0;i<count;i++)); do
        path=$(readkey "Kernel.Add.$i.BundlePath")
        [[ $path != "$k" ]] || die '已有 NativeTouchID 配置。'
        if [[ $path == Lilu.kext && $(readkey "Kernel.Add.$i.Enabled") == true ]]; then pos=$((i+1)); fi
    done
    [[ $pos -gt 0 ]] || die '需要启用 Lilu。'
    cp "$config" original.plist
    plutil -insert "Kernel.Add.$pos" -json '{"Arch":"x86_64","BundlePath":"NativeTouchID.kext","Comment":"NativeTouchID 1.0.1 FT9365","Enabled":true,"ExecutablePath":"Contents/MacOS/NativeTouchID","MaxKernel":"25.99.99","MinKernel":"22.0.0","PlistPath":"Contents/Info.plist"}' -o installed.plist original.plist
    ./ocvalidate installed.plist
    grep -Eq '^auth[[:space:]]+include[[:space:]]+sudo_local[[:space:]]*$' "$pam/sudo" || die 'sudo 未包含 sudo_local。'
    grep -Eq '^auth[[:space:]]+required[[:space:]]+pam_opendirectory[.]so' "$pam/sudo" || die '缺少密码回退。'
    [[ ! -L $pam/sudo_local ]] || die '不支持链接的 sudo_local。'
    if [[ -f $pam/sudo_local ]]; then
        cp "$pam/sudo_local" sudo_local
    else
        absent "$pam/sudo_local"
        sed 's/^#auth/auth/' "$pam/sudo_local.template" > sudo_local
        touch created-pam
    fi
    grep -Eq '^auth[[:space:]]+sufficient[[:space:]]+pam_tid[.]so[[:space:]]*$' sudo_local || die '已有自定义 PAM，未覆盖。'
    local archive
    archive=$(mktemp -d "$back.prepare.XXXXXXXX")
    echo "$diskID" > "$archive/disk"
    cp original.plist installed.plist sudo_local "$pam/sudo" "$archive/"
    if [[ -f created-pam ]]; then cp created-pam "$archive/"; fi
    tar -cf "$archive/EFI.tar" -C "$volume" EFI
    tar -xOf "$archive/EFI.tar" EFI/OC/config.plist | cmp - original.plist
    cmp original.plist "$config"
    mv "$archive" "$back"
    writing=1
    mkdir -m 755 "$bin"
    install -m 755 ntidd ntidctl "$bin/"
    install -m 644 "$label.plist" "$job"
    COPYFILE_DISABLE=1 cp -R "$k" "$dest"
    diff -r "$k" "$dest"
    cp installed.plist "$scratch"
    cmp installed.plist "$scratch"
    mv -f "$scratch" "$config"
    if [[ -f created-pam ]]; then install -m 444 sudo_local "$pam/sudo_local"; fi
    verify
    sync
    writing=0
    echo "安装成功。备份位于 $back。请手动重启并用密码登录，然后前往系统设置 → 触控 ID 与密码 → 添加指纹。本地 sudo 已启用指纹及密码回退。"
}
