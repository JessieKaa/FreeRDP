# RailPlus 用户态启动器

`railplus/launcher/` 是一个纯 Python 3 的用户态启动器，只按严格校验后的 JSON 配置启动
`~/application/freerdp-railplus/current/bin/xfreerdp3`，并通过 `execve` 替换自身进程，保留 PID。

## 用法

```sh
python3 railplus/launcher/railplus_launch.py --list
python3 railplus/launcher/railplus_launch.py wecom
python3 railplus/launcher/railplus_launch.py --config /abs/path/to/profile.json
python3 railplus/launcher/railplus_launch.py --dry-run wecom   # 只打印生成的 argv
```

## wecom-rp8

专用入口 `~/application/freerdp-railplus/wecom-rp8` 固定使用 rp8、用户 `kai`，保留连接互斥和证书核验。域和密码通过 `RAILPLUS_DOMAIN`、`RAILPLUS_PASSWORD` 传入。两者都可省略，空域沿用本地账户行为，空密码走原有交互提示。Bash 中可在当前终端会话输入一次：

```bash
read -r -p 'Windows 域（本地账户留空）: ' RAILPLUS_DOMAIN
IFS= read -rs -p 'Windows 密码: ' RAILPLUS_PASSWORD; printf '\n'
export RAILPLUS_DOMAIN RAILPLUS_PASSWORD
~/application/freerdp-railplus/wecom-rp8
```

同一 shell 以后只需运行最后一行。`unset RAILPLUS_PASSWORD RAILPLUS_DOMAIN` 可清除。导出变量会被该 shell 启动的其他程序继承，请使用专用终端，不要将明文密码写到 shell 历史、配置或仓库。跨终端复用请由本机密钥环或已有的凭据管理器注入环境变量。

设置凭据时，专用入口通过 `/args-from:fd:` 匿名管道一次性传递参数，保留 stdin 用于证书核验。拒绝 CR、LF 和超出管道原子写入限制的参数。环境变量从目标进程及日志助手中移除。保留原有用户名、证书校验策略，未提供忽略证书的选项。

运行时默认显式设置 `RAILPLUS_BATCH_SYNC=1`（批量同步启用）、`RAILPLUS_LAZY_PIXMAP=0`、`RAILPLUS_MERGE_DIRTY=0`（两者默认关闭）和 `RAILPLUS_PERF=1`；四项均可通过同名环境变量覆盖，且只接受 `0` 或 `1`，其它值在启动前报错，并在启动时打印生效值。

通过系统 `/usr/bin/stdbuf` 逐行转发 stdout，stderr 和终端提示保留。只追加带时间戳的 `RAILPLUS_PERF ms=...` 数字记录到 `${XDG_STATE_HOME:-$HOME/.local/state}/freerdp-railplus/wecom-rp8-perf.log`（0600），支持 `sync_us`、`frame_us` 等数字字段，不保存原始输出；日志文件持续追加，`RAILPLUS_PERF=0` 关闭性能采集和文件写入。上述功能只对新启动的专用入口生效。

## 通用 JSON 启动器安全约束

- 配置只接受固定 schema（`schema`/`profile`/`description`/`target`/`remote_app`/`display`/
  `audio`/`clipboard`/`certificate`/`username`/`shadow`）；未知键、`password`/`secret`/`token`/
  `credential` 等凭据类键、任意参数/环境字段一律拒绝。
- 不生成 `/p...`、`/cert:ignore`、`/cert:tofu`、`/from-stdin`、`/args-from`、
  `/app:command-pipe`、`/gateway`、`/proxy` 等参数；`remote_app.program` 与 `args` 禁止引号、
  逗号、控制字符，且 `args` 禁止以 `/` 开头的选项样式 token。
- 凭据只由 xfreerdp3 在终端交互提示输入；启动器不保存、不传递、不打印密码。
- 证书默认 `certificate.mode = "interactive"`（不传 `/cert`，由 xfreerdp3 交互确认）；
  也可用 `name` 或 `fingerprint` 固定证书身份。
- 启动前清理 `FREERDP_ASKPASS`/`WINPR_ASKPASS` 及带凭据字样的 `FREERDP_*`/`WINPR_*`/
  `RAILPLUS_*` 环境变量。
- 音频与剪贴板统一使用 `/sound`、`/microphone`、`/clipboard`；剪贴板未启用时显式传
  `-clipboard`（xfreerdp3 默认开启剪贴板）。`remote_app.name` 可选，生成
  `/app:program:<program>,name:<name>`（WeCom 示例为 `name:企业微信`）。
- 启动前读取 `/proc/net/tcp` 与 `/proc/net/tcp6`，若存在远端地址:端口等于目标的活动连接
  （`ESTABLISHED`/`SYN_SENT`，与客户端类型无关，兼容 Remmina）则拒绝启动（退出码 3）；
  目标地址解析会覆盖 localhost 的 IPv4、IPv6 及 IPv4-mapped 形式；连接表不可读或目标无法
  解析时明确报错（退出码 6），不会在检测不可用时放行。另用每个目标独立的 `flock` 锁文件
  （默认 `$XDG_RUNTIME_DIR/railplus-launcher/` 或 `~/.cache/railplus-launcher/`，可用
  `RAILPLUS_LAUNCHER_STATE_DIR` 覆盖）做互斥（退出码 4），锁 fd 在 exec 后继续持有。
- `RAILPLUS_TRAY` 默认 `off`，仅接受 `off`/`diagnostic`/`session`；只有显式设置为 `session`
  才向子进程暴露完整会话视图，其它值直接报错。
- `RAILPLUS_SHADOW=wecom` 仅在显式设置且 profile 声明 `shadow.mode = "wecom"` 时启用；
  未显式设置时不会向子进程传递该变量。

## 退出码

`0` 成功（dry-run 或 exec 成功）；`2` 配置/环境错误；`3` 目标已有活动连接；
`4` 目标锁被占用；`5` xfreerdp3 二进制缺失或不可执行；`6` 活动连接检测不可用；`126` exec 失败。

## 离线测试

```sh
python3 -m unittest discover -s railplus/launcher/tests -v
```

测试仅使用内存构造的配置、伪造的 `/proc/net/tcp*` 文件和临时 stub 可执行文件，不建立任何真实连接。
