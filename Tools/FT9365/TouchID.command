#!/bin/bash
set -eu
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
cd "$(dirname "$0")"
umask 077
codesign --verify --strict ./AuthCheck
./AuthCheck
[[ -t 0 && -t 1 && -z ${SSH_CONNECTION:-} && -z ${SSH_TTY:-} && $EUID != 0 && $(stat -f %u /dev/console) == "$EUID" ]] || exit 2
printf '%s\n' '1 应用指纹验证' '2 验证当前指纹集的访问控制规则（不读写钥匙串）' '3 本机管理员验证（只运行 true，允许密码回退）' '4 查看最近 24 小时的分类统计' '5 WebKit 通行密钥能力（不创建凭据）' '6 Safari 通行密钥能力（打开本地页面）' '7 访问控制能力检查（无界面）' '8 机主认证（允许密码回退）' '9 任意已登记指纹的内存规则' '10 用户在场的内存规则' '0 退出'
read -rp '选择一项  ' selection
case "$selection" in
 1) exec ./AuthCheck app;;
 2) exec ./AuthCheck access;;
 3) /usr/bin/sudo -k -- /usr/bin/true && echo '本机管理员验证通过，具体方式由系统决定。';;
 4) exec /usr/bin/python3 -IB auth_events.py;;
 5) codesign --verify --strict ./WebCheck; exec /usr/bin/python3 -IB webcheck.py;;
 6) exec /usr/bin/python3 -IB safari.py;;
 7|8|9|10)
    codesign --verify --strict ./AccessMatrix
    case "$selection" in 7) kind=check;; 8) kind=owner;; 9) kind=any;; 10) kind=presence;; esac
    exec ./AccessMatrix "$kind";;
 0) exit 0;;
 *) exit 64;;
esac
