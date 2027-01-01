# RailPlus 3.35.1-rp8（X11 批处理试用版）

[版本变更记录、已知限制与资源基线](CHANGELOG.md)

`railplus/rp8` 从 rp7 `98b13d6` 分出。运行源码根目录的 `railplus/build.sh` 和 `railplus/test.sh`，默认使用 `~/application/freerdp-railplus/build-rp8` 和 `releases/3.35.1-rp8`。本机诊断入口 `wecom-rp8` 链接到 `rp8/railplus/launcher/wecom-rp8`，独立于 `current`。

## rp8 总结

- 在 rp7 的性能统计基础上增加 X11 尾部批量同步、可选 GFX 隐藏辅助窗缓冲回收和同窗脏矩形合并；三者分别由 `RAILPLUS_BATCH_SYNC`、`RAILPLUS_LAZY_PIXMAP`、`RAILPLUS_MERGE_DIRTY` 控制。
- 实测 rp7/rp8 活跃单位事件同步约减少 6.6%（非受控测量）。
- `lazy` 首 140 秒回收/延迟均为 0，原因尚未确定。
- `merge` 90 秒内 `dirty_in` 2346 降至 `dirty_out` 1531，减少 34.74%；403 个批次最大耗时 4.833 ms，慢绘制为 0。该结果不是 FPS 提升，也不等同于端到端延迟改善。
- 默认配置用户反馈比较流畅；`merge` 的视觉效果尚未确认。
- 新增日常入口，独立于旧版入口；默认 `batch=1`、`lazy=0`、`merge=1`，并强制 `perf=0`。原 `wecom-rp8` 诊断入口默认保持不变（`batch=1`、`lazy=0`、`merge=0`、`perf=1`）。

## 日常入口

日常脚本安装为 `~/.local/bin/wecom-railplus.sh`，桌面入口安装为 `~/.local/share/applications/wecom-railplus.desktop`。在应用菜单搜索“企业微信 (RailPlus)”或双击桌面同名图标。桌面入口为 `Terminal=false`，不打开终端；桌面通常不继承在另一个终端临时导出的变量。脚本除 `--configure` 外不接受额外参数。

在已配置 `wecom-rp8` 的机器上，从源码根目录安装或更新这两个文件：

```sh
install -Dm755 railplus/launcher/wecom-railplus.sh ~/.local/bin/wecom-railplus.sh
install -Dm644 railplus/launcher/wecom-railplus.desktop ~/.local/share/applications/wecom-railplus.desktop
install -m755 railplus/launcher/wecom-railplus.desktop "$(xdg-user-dir DESKTOP)/wecom-railplus.desktop"
```

也可以直接运行：

```sh
~/.local/bin/wecom-railplus.sh
```

脚本强制 `RAILPLUS_PERF=0`（不看外部环境变量），默认设置 `RAILPLUS_BATCH_SYNC=1`、`RAILPLUS_LAZY_PIXMAP=0`、`RAILPLUS_MERGE_DIRTY=1`，这三项在环境变量已设置时沿用且只接受 `0` 或 `1`，其他值在启动前报错。

首次启动时由图形对话框输入 Windows 域（本地账户留空）和密码，保存为本机私有脚本 `~/.config/freerdp-railplus/wecom-login.sh`（所在目录 `0700`、脚本 `0600`），密码以明文保存，此后启动自动登录，不再询问。需要修改凭据时运行：

```sh
~/.local/bin/wecom-railplus.sh --configure
```

明文脚本只供本机自动登录使用：不要放入版本仓库、云同步或备份共享，不要贴到日志或工单，不要写入命令历史；不需要自动登录或怀疑泄露时删除该文件即可回到首次输入流程。

日常脚本不经终端，无法交互确认证书，因此证书仍需先用 `wecom-rp8` 在终端交互核验。脚本复用 `~/application/freerdp-railplus/wecom-rp8` 的连接互斥和证书校验。同一 Windows 单用户会话一次只启动一个入口；正常断开旧连接后再启动。回退时正常退出并运行 `~/application/freerdp-railplus/wecom-rp7`。

## rp8 专用诊断入口

`wecom-rp8` 的默认值保持不变，用于诊断和对比测量：

```sh
~/application/freerdp-railplus/wecom-rp8
```

- `RAILPLUS_BATCH_SYNC=1`：RemoteApp 每 32 个到达同步点的事件或队列排空时同步，保留绘制和窗口管理同步点。用 `RAILPLUS_BATCH_SYNC=0` 启动同一版本可比较逐事件模式；比较时保持其余开关不变。
- `RAILPLUS_LAZY_PIXMAP=0`：实验项，诊断入口默认关闭。设为 1 仅尝试回收未映射、面积至少 262144 像素且有对应 GFX surface 的大型辅助窗缓冲。首次分配不推迟。恢复依赖 surface 仍可用；若出现黑窗或残影，断开后关闭此项。
- `RAILPLUS_MERGE_DIRTY=0`：实验项，诊断入口默认关闭，日常入口默认开启。设为 1 尝试合并单个 GFX surface 内最多 128 个完全重复或严格相邻的矩形，不扩展像素覆盖范围。
- `RAILPLUS_PERF=1`：诊断入口默认开启性能统计，追加数字汇总至 `${XDG_STATE_HOME:-$HOME/.local/state}/freerdp-railplus/wecom-rp8-perf.log`（0600）。`RAILPLUS_PERF=0` 仅关闭统计和文件输出。客户端自身及通用入口仍默认关闭。

启用性能统计时，连接成功后约每 10 秒在 INFO 日志打印一行 `RAILPLUS_PERF ms=...`。按实际区间统计，自动重连重新开始；不足一个区间的尾段不输出。使用已有事件循环、原子计数和内存中的窗口表，不启动采样线程，不请求窗口内容。只分享性能汇总行，不要提供完整日志或登录信息。

| 字段 | 如何理解 |
| --- | --- |
| `batch` / `lazy` / `merge` | 三个实验开关的有效值。 |
| `defer_sync` / `sync_us` / `sync_max_us` / `sync_slow` | 延后同步的事件数（不是节省的次数）、显式同步累计和最大耗时（微秒）、至少 1 ms 的次数。 |
| `frames` / `frame_us` / `frame_max_us` / `frame_slow` | GFX 窗口更新或传统 GDI 绘制批次的次数、累计与最大耗时（微秒）、至少 16 ms 的次数。不是屏幕帧率或端到端延迟。 |
| `pixmap_defer` / `pixmap_reclaim` | 推迟的缓冲分配与实际回收次数。 |
| `dirty_in` / `dirty_out` | 有远端损伤的 GFX 绘制批次在合并前后提交的矩形数量（全量重绘替换后统计）。 |
| `ms` | 本次实际时长（毫秒）。每秒速率 = 区间计数 × 1000 / ms。 |
| `mapped` / `hidden` | 汇总时已映射和未映射的 RAIL 窗口数。透明遮蔽的候选窗仍可处于已映射状态。 |
| `pixmaps` / `est_bytes` / `hidden_bytes` | RAIL 窗口后备 Pixmap 数量和按宽高、X11 存储位数及行对齐估算的字节数，后者仅统计未映射窗口。缺少格式时字节估算为 0。与 XRes 全客户端归属、物理内存及显存口径不同。 |
| `alloc` / `free` / `skip_hidden` | Pixmap 创建/释放调用次数、对未映射窗口跳过的 GFX 更新次数。 |
| `create` / `update` / `delete` | 收到的 RAIL 窗口订单数，不含 NotifyIcon。 |
| `events` / `sync` / `flush` / `property` | X11 事件及主要窗口、绘制、IME 路径中显式的 XSync、XFlush 和 XChangeProperty 次数，不覆盖剪贴板等所有 Xlib 调用。 |
| `put` / `copy`、`*_px`、`*_large` | XPutImage 上传和 XCopyArea 复制的次数、累计请求像素数、单次达到目标面积 75% 的次数。包含重复区域，两类像素不可相加当作帧数。 |
| `hidden_put_px` / `hidden_copy_px` | 上述像素中目标为未映射 RAIL 窗口的部分。 |
| `icons` / `dedup` / `icon_write` | 窗口图标更新、去重跳过、实际发起的属性写入次数。 |
| `ime` / `ime_us` / `shadow` / `shadow_us` | 候选窗评估/选择及阴影窗口表扫描次数、各自累计墙钟耗时（微秒），含等待时间，不代表 CPU 占用。 |

建议分别记录后台静置、前台静置、连续输入、滚动和拖动缩放，每种场景至少 30 秒。对齐时间戳与 `pidstat` 的 Xorg、Cinnamon、xfreerdp3 和 Windows VM 数据。重点区分“隐藏缓冲占空间”和“未映射时仍绘制”，以及事件数与同步调用的关系。诊断数据用于确定后续优化优先级。

## 已知限制与验证状态

- 上述实测为非受控观测，不能替代控制变量基准；`merge` 的矩形数量与绘制耗时下降不等于 FPS 或端到端延迟提升，其视觉正确性仍需逐场景确认。
- `lazy` 首 140 秒回收/延迟均为 0，尚未确定原因；暂不能据此判断其内存或性能收益。启用后如遇黑窗、残影或候选窗异常，应断开后关闭。
- `wecom-rp8` 的离线测试覆盖开关、日志、凭据管道和环境清理；不会建立真实 RDP 连接。真实桌面上的事件分批、交互延迟、视觉效果及内存收益仍需单独实测。
- 凭据环境变量会被该 shell 启动的其他程序继承。请使用专用终端，不要把明文密码写入命令历史或仓库（日常入口的私有脚本见上节）；运行日志只应分享汇总行。日常入口的自动登录脚本 `~/.config/freerdp-railplus/wecom-login.sh` 以明文保存密码（目录 0700、文件 0600），需限制可访问账户并避免随备份或云同步扩散。

## 以下为 rp6 基线说明

工作树 `railplus/rp6` 使用 `build-rp6` 和 `releases/3.35.1-rp6`，运行 `railplus/build.sh`、`railplus/test.sh`。手动结束旧版连接后执行 `~/application/freerdp-railplus/wecom-rp6`，需要回退时正常退出后用 `wecom-rp5`。托盘、边框保持 rp5 行为。

选词后保留本地遮蔽（selected），退格、删除、方向、翻页及重复 SHOW 不直接恢复旧候选窗。同一主窗口下一次字母输入只进入等待（await），同一候选窗的远端绘制或有效尺寸变化才解除；等待中退格、删除、取消或切出后忽略迟到的绘制。明确的隐藏、空可见区域或窗口复用清理旧状态。日志 `RAILPLUS_IME` 按匿名编号记录状态、可见区域数和层级，`zrank=-1` 表示本次列表未发现此窗口。没有记录输入文本或键值。

手动验证：中文选词后连续退格、再次拼音输入、英文切换、分段选词、翻页和切换本地窗口。若下一轮没有新的绘制或有效尺寸变化，候选窗可能无法及时恢复。远端绘制不等价于 Windows IME 的组合状态，离线测试仅覆盖客户端状态与模拟事件。

## 以下为 rp5 基线说明

本工作树 `railplus/rp5` 使用 `build-rp5` 与 `releases/3.35.1-rp5`。运行 `railplus/build.sh`、`railplus/test.sh`。结束旧连接后使用 `~/application/freerdp-railplus/wecom-rp5`，回退时改用 `wecom-rp4`。托盘与边框沿用 rp4。

`RAILPLUS_IME=wecom` 的本地兼容规则允许候选条出现在主窗上半部，横向至少重叠三分之一。仅在唯一符合多项特征的候选窗存在时，向主窗口输入空格、数字 1–9、回车、Esc 或点击候选条触发暂时遮蔽。切换焦点不再解除选词遮蔽。下一次字母、退格、翻页、明确的远端显示订单或窗口复用会解除。不会记录输入内容。此规则推测选词意图，不能确认 Windows IME 是否已完成整段转换；请重点测试分段选词、点击翻页、连续输入、慢速拼音和英文模式。仅在当前 45px 单行布局上测试。

## 以下为 rp4 基线说明

本工作树 `railplus/rp4` 使用 `build-rp4` 与 `releases/3.35.1-rp4`。在源码根目录运行 `railplus/build.sh` 和 `railplus/test.sh`。新入口 `~/application/freerdp-railplus/wecom-rp4` 链接到 `rp4/railplus/launcher/wecom-rp4`。旧连接结束后再运行，保留原有连接保护、终端认证及证书校验。回退时先断开新版，再启动 `wecom-rp3`。

- `RAILPLUS_RESTORE=wecom` 配合 `RAILPLUS_TRAY=session` 增加独立的“企业微信（本地恢复）”SNI 项，借用远程主窗图标，优先选取有效大尺寸。Windows 的真实 NotifyIcon 仍按其自身生命周期处理，不延迟 Delete。本地项测试请先**最小化**再点击；窗口被销毁时会撤销该项，不能保证恢复关闭到远端托盘的企微，也不模拟消息闪烁、右键菜单或退出。未修改关闭按钮行为。
- `RAILPLUS_IME=wecom` 与 `RAILPLUS_FOCUS=sync` 同时开启，在启用了合成器和 X Shape 输入区域的 X11 上，确认外部焦点后对当前配置匹配到的候选窗临时设置零透明度和空输入区域，回到会话恢复；跳过自定义输入区域。匹配限定为当前桌面的 45px 无标题单行弹窗，要求部分重叠且靠近唯一企微主窗下半部；其他缩放比例和独立聊天窗口仍需实测。日志观察 `RAILPLUS_IME masked candidate` 和 `restored candidate`。窗口保持 mapped 属预期。
- 离线测试覆盖模拟的 X11 属性、D-Bus 和 RAIL 回调；不会启动 Windows 应用。真实桌面仍需手动验证。

## 以下为 rp3 基线说明

本工作树 `railplus/rp3` 的 `railplus/build.sh` 和 `railplus/test.sh` 使用独立的 `build-rp3` 与 `releases/3.35.1-rp3`。结束原连接后执行 `~/application/freerdp-railplus/wecom-rp3`，链接指向 `rp3/railplus/launcher/wecom-rp3`，原有入口均保留。

- 选择中文输入候选时切换至本地浏览器并返回，核对 `RAILPLUS_FOCUS Sync deactivate`、`Sync restore` 或 `Sync giveup`。正常失焦后 40 ms 开始确认，最多 12 次；不通过强制 unmap 隐藏候选窗。检查正常菜单和内部转焦。
- 托盘日志的 `item` 是一次本地注册的生命周期，`pair` 是匿名远端窗口与图标编号组合，`owner` 是匿名所属窗口，`focus` 可与焦点日志对照，0 表示未匹配。`versionSrc=default` 表示没有提供版本。`lifetimeMs` 是收到删除时的本地存活时长。短暂图标仍尊重远端删除；匿名编号不能单独证明应用归属。

## 以下为 rp2 基线说明

本工作树为 `railplus/rp2`，使用 `build-rp2` 和 `releases/3.35.1-rp2`，不切换 `current`。构建和测试仍用本工作树的 `railplus/build.sh` 和 `railplus/test.sh`。

结束旧连接后，在桌面终端运行 `~/application/freerdp-railplus/wecom-rp2`（链接到 `rp2/railplus/launcher/wecom-rp2`）。入口显式启用 `RAILPLUS_TRAY=session`（展示整个会话的通知图标）、`RAILPLUS_FOCUS=sync`（试验性焦点同步及诊断）、`RAILPLUS_SHADOW=wecom`（含无父窗的 18px 精确几何匹配）。交互登录，核验证书。确认 `tray: mode=session`、`StatusNotifierWatcher available`、`create item=` 和 `Watcher registered item=`，核对切出/返回时 `Activate` 及菜单、候选窗行为。未在真实 Windows 会话完成验证。

## 以下为 rp1 基线说明（原入口继续使用 rp1）

基线：FreeRDP 3.35.1 `99feb58123c83346e5135378928383dd556ade0b`。本地集成分支 `railplus/src`。子任务分支 `railplus/{sni,tray,icons,profiles,focus,shadow}` 留作审查，运行和维护以集成分支为准。

## 构建和测试

在源码根目录运行 `railplus/build.sh`、`railplus/test.sh`。默认构建目录 `~/application/freerdp-railplus/build`，安装目录 `~/application/freerdp-railplus/releases/3.35.1-rp1`，不需要 sudo。再次构建会更新同一私有版本，先退出定制客户端。此构建关闭 USB 重定向、打印、PCSC、FFmpeg、H.264、SDL 和 Wayland。X11 客户端需要 GIO；隔离测试需要 dbus-run-session 和系统 Python 的 gi/Gio。不要在系统会话总线直接运行测试客户端。

首次部署，在 `~/application/freerdp-railplus` 下创建相对符号链接 `current -> releases/3.35.1-rp1`、`launch -> src/railplus/launcher/railplus_launch.py`。本机已创建。`ldd current/bin/xfreerdp3` 中 libfreerdp、libfreerdp-client 和 libwinpr 都应来自私有前缀。保持系统客户端、Remmina、旧桌面入口与辅助脚本不变。

## 手工验收（先由用户结束旧 RDP 连接）

同一 Windows 单用户会话的另一次登录可能接管现有连接。不要绕过启动器的连接保护。`--dry-run` 也做保护检查，退出 3 表示已有连接。新客户端不启动旧 Python 修复器；测试期间不要同时启动旧入口。用终端交互输入 Windows 用户名和密码；核对证书指纹，身份不确定时取消。不要复制原启动行或分享整份日志。

```sh
cd ~/application/freerdp-railplus
./launch --dry-run wecom
RAILPLUS_TRAY=diagnostic RAILPLUS_FOCUS=diagnostic ./launch wecom
```

1. 先在诊断模式观察 `tray:` 事件。手动显示、关闭主窗、接收测试消息和正常退出，核对匿名 item、版本、字段掩码、尺寸与操作时序。诊断模式不展示图标。图标事件不一定属于企微，未收到时不要以窗口图标代替。只记录脱敏事件。
2. 结束上一次连接后，明确允许展示此会话全部通知图标时，运行 `RAILPLUS_TRAY=session ./launch wecom`。关闭企微主窗，检查图标是否保留，单击是否恢复同一实例。当前只回传左键按下/抬起。核对真实图标、消息更新、退出清理和重连。没有应用白名单、右键菜单、双击、消息通知或共享会话启动功能。`RAILPLUS_TRAY` 默认 off。
3. 单独用 `RAILPLUS_SHADOW=wecom ./launch wecom` 验证 18px 辅助窗规则，检查移动、缩放、最小化、菜单和输入法。默认关闭。候选框诊断检查 `RAILPLUS_FOCUS` 日志中 FocusIn/Out、Activate、Show、Map/Unmap、ZOrder，覆盖选词、慢速输入、Alt+Tab 离开及返回。尚未改变失焦行为，也未定位黑窗根因。
4. `_NET_WM_ICON` 原生去重始终启用。长测只读取属性长度，避免完整导出图标；仅有 16 和 32 两种尺寸时预期 5136 字节。检查 Xorg、剪贴板、音频、麦克风与菜单。离线测试不能代替上述真实环境验收。

回退：正常退出定制版后使用原有桌面入口。启动配置详见 [launcher/README.md](launcher/README.md)。
