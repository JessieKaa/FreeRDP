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

## 安全约束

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
- 启动前扫描 `/proc` 中 FreeRDP 系列客户端的 `/v:` 参数，若同一 `host:port` 已有活动本地
  会话则拒绝启动（退出码 3）；同时用每个目标独立的 `flock` 锁文件（默认
  `$XDG_RUNTIME_DIR/railplus-launcher/` 或 `~/.cache/railplus-launcher/`，可用
  `RAILPLUS_LAUNCHER_STATE_DIR` 覆盖）做互斥（退出码 4），锁 fd 在 exec 后继续持有。
- `RAILPLUS_TRAY` 默认 `off`，仅接受 `off`/`diagnostic`/`session`；只有显式设置为 `session`
  才向子进程暴露完整会话视图，其它值直接报错。
- `RAILPLUS_SHADOW=wecom` 仅在显式设置且 profile 声明 `shadow.mode = "wecom"` 时启用；
  未显式设置时不会向子进程传递该变量。

## 退出码

`0` 成功（dry-run 或 exec 成功）；`2` 配置/环境错误；`3` 同目标已有活动会话；
`4` 目标锁被占用；`5` xfreerdp3 二进制缺失或不可执行；`126` exec 失败。

## 离线测试

```sh
python3 -m unittest discover -s railplus/launcher/tests -v
```

测试仅使用内存构造的配置、伪造的 `/proc` 目录和临时 stub 可执行文件，不建立任何真实连接。
