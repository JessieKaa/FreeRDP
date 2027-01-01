#!/bin/bash
set +x
set -euo pipefail
umask 077
unset RAILPLUS_PASSWORD RAILPLUS_DOMAIN

client="$HOME/application/freerdp-railplus/wecom-rp8"
dir="$HOME/.config/freerdp-railplus"
login="$dir/wecom-login.sh"
title='企业微信 (RailPlus)'

fail() {
  zenity --error --title="$title" --text="$1" || :
  exit "${2:-1}"
}

configure() {
  local domain password tmp
  domain=$(zenity --entry --title="$title" --text='Windows 域（本地账户留空）。域和密码将以明文保存在仅本人可读的 wecom-login.sh 中。') || exit 0
  password=$(zenity --entry --hide-text --title="$title" --text='请输入 Windows 密码，保存后将自动登录。') || exit 0
  [[ -n $password ]] || fail '密码不能为空，未保存。'
  tmp=$(mktemp "$dir/.login.XXXXXXXX") || fail '无法创建登录配置。'
  if ! printf 'RAILPLUS_DOMAIN=%q\nRAILPLUS_PASSWORD=%q\n' "$domain" "$password" > "$tmp" || ! mv -fT -- "$tmp" "$login"; then
    rm -f -- "$tmp"
    fail '保存登录配置失败。'
  fi
}

if [[ $# -gt 1 || ( $# -eq 1 && $1 != --configure ) ]]; then
  fail '只支持无参数启动或 --configure。' 2
fi
[[ -x $client ]] || fail '未找到 wecom-rp8，请检查安装。' 127
[[ ! -L $dir ]] && mkdir -p -- "$dir" && [[ -O $dir ]] && chmod 700 "$dir" || fail '无法使用私有配置目录。'
if [[ ${1:-} == --configure ]]; then
  configure
  exit 0
fi
if [[ ! -e $login && ! -L $login ]]; then
  configure
fi
[[ -f $login && ! -L $login && -O $login && $(stat -c %a -- "$login") == 600 ]] || fail '登录脚本需要由当前用户持有且权限为 0600，请用 --configure 重新配置。'

export RAILPLUS_BATCH_SYNC=${RAILPLUS_BATCH_SYNC:-1}
export RAILPLUS_LAZY_PIXMAP=${RAILPLUS_LAZY_PIXMAP:-0}
export RAILPLUS_MERGE_DIRTY=${RAILPLUS_MERGE_DIRTY:-1}
export RAILPLUS_PERF=0

# Keep credentials out of the parent shell and any error dialog.
if (
  source "$login" || exit 125
  [[ -n ${RAILPLUS_PASSWORD:-} ]] || exit 125
  export RAILPLUS_DOMAIN RAILPLUS_PASSWORD
  exec "$client"
) </dev/null >/dev/null 2>&1; then
  exit 0
else
  status=$?
fi
case $status in
  3|4) fail '已有远程连接，请使用现有窗口或从托盘恢复。' "$status" ;;
  *) fail '连接已结束或登录失败。请检查虚拟机和登录信息；如需核验证书，请在终端运行 wecom-rp8。' "$status" ;;
esac
