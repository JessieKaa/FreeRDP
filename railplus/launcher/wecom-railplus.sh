#!/bin/bash
set -euo pipefail

if [ "$#" -gt 0 ]; then
  printf '错误：wecom-railplus.sh 不接受额外参数。\n' >&2
  exit 2
fi

# 日常入口默认值；已设置的同名环境变量沿用，凭据变量交给 rp8 现有安全机制。
: "${RAILPLUS_BATCH_SYNC:=1}"
: "${RAILPLUS_LAZY_PIXMAP:=0}"
: "${RAILPLUS_MERGE_DIRTY:=1}"
: "${RAILPLUS_PERF:=0}"
export RAILPLUS_BATCH_SYNC RAILPLUS_LAZY_PIXMAP RAILPLUS_MERGE_DIRTY RAILPLUS_PERF

if [ ! -x "$HOME/application/freerdp-railplus/wecom-rp8" ]; then
  printf '错误：未找到可执行程序 %s，请确认 rp8 已正确安装。\n' \
    "$HOME/application/freerdp-railplus/wecom-rp8" >&2
  exit 127
fi

exec "$HOME/application/freerdp-railplus/wecom-rp8"
