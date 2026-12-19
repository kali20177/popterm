# 性能

这份文档只管实测数字：冷启动、唤醒延迟、PTY 创建与回收、内存，以及与其他终端的
对比。命令见 [usage.md](usage.md)；逐阶段的启动基线如下。

除特别注明外，“延迟概览”“内存与二进制体积”和“macOS 冷启动基线”里的数字是
macOS 本机 Release 基线；Linux Wayland 的实测见
[Linux Wayland 基线](#linux-wayland-基线)。

## 延迟概览（macOS）

| 指标 | 数值 |
|---|---|
| 唤醒到首帧 | 约 12-23ms |
| 唤出到完全可见 | 约 235-245ms，其中动画按 `examples/config.toml` 的 220ms |
| 打开设置（`--settings` 或齿轮） | 约 30ms（热缓存，2026-12-05 在本机测得 25-37ms），含创建独立设置窗口与 renderer、建 ImGui 上下文并载入字体，以及面板首帧；每次打开都付，因为关闭时这些都销毁。字体文件以只读映射读取，字体目录只在进程内第一次打开时扫描，之后复用缓存 |
| 冷启动，默认配置 | 见下面的基线 |

## 内存与二进制体积（macOS）

| 指标 | 数值 |
|---|---|
| 二进制 | 约 1.4MB（SDL3 和 FreeType 是动态库；ImGui 静态链接） |
| 物理占用 | 从未打开设置面板时约 23MB；带满 8MB 滚动历史和回退字体约 27MB。面板打开期间额外占用 ImGui 字体映射与图集（字体文件不再整份复制进堆），关闭即释放；Linux Wayland 本机的实测见下 |
| 线程 | 4 个（主线程、I/O、子进程回收、事件唤醒等待） |

内存数字取自同一份 Release 构建的物理占用（`footprint`，与活动监视器的「内存」
接近）。它会随安装的回退字体和 `scrollback_bytes` 变化。滚动历史改为紧凑行存储
后的 Linux 实测见 [回滚历史内存与延迟](#回滚历史内存与延迟linux)；上面的 macOS
物理占用还没有重新测量。

## 冷启动基准

`tools/bench-startup.sh` 是可重复的冷启动检查。它用 `POPTERM_BENCH=1` 启动应用，
等首帧和 shell 提示符，通过正常的 `--quit` IPC 命令退出，然后打印每个 `bench:`
阶段的 min / median / max。每次运行用自己的 `TMPDIR`（Linux 上还有
`XDG_RUNTIME_DIR`）和一份复制出来的配置，所以不会碰到真实的 popterm 实例，也不
留下进程或临时目录。Linux Wayland 会话下，脚本会把真实的 Wayland socket 软链进
这个隔离目录，并打印每次运行实际选中的 SDL 视频驱动；如果 Wayland 会话静默回退
到 X11，本次运行会失败。显式设置 `POPTERM_XWAYLAND=1` 或 `SDL_VIDEO_DRIVER`（旧
的 `SDL_VIDEODRIVER` 也认）时按该选择运行，只在结果里报告实际驱动，不按 Wayland
强制报错。Linux 上的完整基线见后面的
[Linux Wayland 基线](#linux-wayland-基线)。

```bash
# 默认：测 5 次，macOS 上用 build/popterm.app 和 examples/config.toml
tools/bench-startup.sh

# CI / 回归用法：丢掉冷启动的第一次，再测量
tools/bench-startup.sh --warmup 1 --runs 10

# 中位 process-to-first-frame 超过 200ms 就让本次运行失败
tools/bench-startup.sh --warmup 1 --runs 5 --budget-ms 200

# 应用初始化下限：同样的配置，但 shell = "/bin/sh"（不加载用户 rc）
tools/bench-startup.sh --fast-prompt --warmup 1 --runs 5

# 指定构建和配置
tools/bench-startup.sh --binary build-asan/popterm.app --runs 5 \
    --config /tmp/fixed-config.toml

# 保留每次运行的 stderr 日志以便排查
tools/bench-startup.sh --keep-logs /tmp/popterm-bench-logs
```

`--runs`、`--binary` 和 `--budget-ms` 是主要参数，`--help` 列出其余。不给
`--budget-ms` 就没有通过/失败阈值：只有某次被测运行始终没打出首帧时脚本才返回
非零。给了 `--budget-ms <n>` 时，它比对中位 `process -> first frame`（不打进程
入口值的二进制退回用 `first frame`），超标就退出码 1 并打印
`bench-startup: budget exceeded`。它不是 ctest 目标：共享机器和 CI 上计时噪声太
大，必然不稳。

## 各阶段含义

| 阶段 | 覆盖什么 |
|---|---|
| `process -> run` | `main()` 顶部到 `App::run()` 入口：参数解析和子进程回收器启动。与首帧一起打日志 |
| `config.load` | 定位并解析 `config.toml`（出错则用默认值） |
| `config.paths` | 规范化为 IPC hello 公布配置路径。在 prewarm 拉起**之后**、`listen()` 之前执行 |
| `config.lang` | 解析界面语言（macOS 的 `CFLocale`/`CFPreferences`）。在 prewarm 之后、任何渲染之前执行 |
| `config.keys` | 解析 `[keys]` 绑定。在 prewarm 之后、进入事件循环之前执行 |
| `pty` | 单实例探测，以及在 PTY 上拉起 shell。探测有意保持在拉起之前 |
| `spawn at` | 从 `App::run()` 到调用拉起 shell 的绝对时间 |
| `sdl-init` | `SDL_Init(SDL_INIT_VIDEO \| SDL_INIT_EVENTS)`；macOS 上这一步会建 `NSApplication` 和 Cocoa 视频驱动 |
| `window+gfx` | 隐藏的无边框窗口（只有配置了才置顶）、文本输入、`SDL_CreateRenderer`、vsync、像素密度 |
| `font+atlas` | 打开主字面和当前语言选定的一个 CJK 字面（共享只读映射）、FreeType 初始化、字形图集与渲染器初始化；其余字面、emoji 和 Nerd Font 在首次缺字时加载 |
| `engine` | 网格几何、逻辑呈现尺寸、把 prewarm 的 tab 调到真实网格 |
| `ipc+hotkey` | 平台层、窗口控制器与窗口装饰、全局热键、单实例 socket。托盘**不在**这个阶段 |
| `tray setup` | `NSStatusItem` 加菜单构建；现在放在首帧呈现之后（隐藏启动时放在第一个空闲回合） |
| `shell prompt` | prewarmed shell 输出的第一个字节，在应用读到它时打时间戳；提示符在 I/O 泵启动前就被读走时也会记录 |
| `process -> first frame` | `main()` 顶部到一次完成的 `SDL_RenderPresent` |
| `first frame` | `App::run()` 开始到一次完成的 `SDL_RenderPresent`，含等待 shell 提示符的时间 |
| `show -> first frame` | 从最初的 show 请求算起。启动时含等待提示符；提示符已经就绪的唤醒场景下，这就是真实的唤出延迟 |
| `show -> fully visible` | 从 show 请求到登场动画结束（示例配置 220ms，内置默认 180ms） |

阶段时间戳从 `App::run()` 起算。`process -> run` 和 `process -> first frame` 例外，
它们从 `main()` 顶部起算，所以还包括参数解析和子进程回收器启动；两个首帧值通常
相差 0.1-0.2ms。`main()` 之前的动态加载和代码签名校验都不在这两个测量里，所以冷
启动的实际墙钟时间比 `process -> first frame` 还要多几毫秒。

`config.paths`、`config.lang` 和 `config.keys` 对启动 shell 不是必需的，所以它们
在 prewarm 的 `newSession()` 之后执行。各自的数值仍然单独测量，只是顺序变了。
因此 `pty` 现在覆盖单实例探测加上拉起本身。

## Linux Wayland 基线

测于 2026-12-20，Ubuntu 26.04.1（内核 7.0）、GNOME Wayland 会话、125% 缩放
（逻辑 1536×960 / 物理 1920×1200）、AMD Radeon 860M、系统 SDL3 3.4.2，CMake
Release preset 构建。数字是这台开发机的回归基线，不是 Linux 的保证值；换硬件、
字体、桌面合成器或 SDL 版本都会改变结果。

`examples/config.toml` 的 `[font] path` 指向作者的 macOS 字体路径，Linux 上先
复制一份去掉这一行；下面两条命令和 `popterm_bench_wake` 都使用这份副本：

```bash
sed '/^path = .*Library\/Fonts/d' examples/config.toml > /tmp/popterm-bench-linux.toml
```

### 启动

```bash
# 快速提示符（shell = /bin/sh）：应用初始化下限
tools/bench-startup.sh --config /tmp/popterm-bench-linux.toml --fast-prompt \
    --warmup 1 --runs 5

# 默认配置：使用 examples 配置里的 shell（本机为 /bin/zsh）
tools/bench-startup.sh --config /tmp/popterm-bench-linux.toml --warmup 1 --runs 5
```

本机各跑 5 次（丢弃 1 次预热），每次运行的视频驱动都是 `wayland`。快速提示符
（`--fast-prompt`）逐阶段中位数：

| 阶段 | min (ms) | median (ms) | max (ms) |
|---|---:|---:|---:|
| process -> run | 0.2 | 0.3 | 0.3 |
| config.load | 0.1 | 0.1 | 0.2 |
| config.paths | 0.0 | 0.0 | 0.0 |
| config.lang | 0.0 | 0.0 | 0.0 |
| config.keys | 0.0 | 0.0 | 0.0 |
| pty | 4.3 | 4.7 | 4.9 |
| spawn at (绝对值) | 0.1 | 0.2 | 0.2 |
| sdl-init | 6.3 | 7.2 | 7.8 |
| window+gfx | 31.5 | 36.9 | 44.9 |
| font+atlas | 1.2 | 1.6 | 1.7 |
| engine | 0.1 | 0.1 | 0.1 |
| ipc+hotkey | 1.1 | 1.2 | 1.3 |
| tray setup（首帧之后） | 3.2 | 5.3 | 7.8 |
| shell prompt | 48.0 | 49.9 | 57.8 |
| **process -> first frame** | **54.7** | **58.7** | **67.4** |
| first frame (App::run) | 54.5 | 58.4 | 67.1 |
| show -> first frame | 5.8 | 7.9 | 8.2 |
| show -> fully visible | 222.8 | 224.1 | 230.2 |

默认配置（本机 `/bin/zsh`）的中位数是：`process -> first frame` 71.2ms
（66.2-82.2ms）、`shell prompt` 62.0ms、`show -> first frame` 21.5ms、
`show -> fully visible` 242.1ms。Linux 上冷启动现在的大头是窗口与渲染器创建
（约 37ms），`sdl-init` 约 7ms；popterm 自身的配置、PTY、字体与字形图集合计约
7ms，之后首帧还要等 shell 提示符（`--fast-prompt` 的 `/bin/sh` 约 50ms）。

### 跳过 libdecor-gtk

改动前，这台机器上的 SDL 3.4.2 在 `SDL_Init` 阶段就会加载 `libdecor-gtk` 和它
拉起的 GTK/cairo/pango 依赖栈；窗口本身是无边框的，这些库只增加启动时间与常驻
内存。兼容边界和原因见 [limitations.md](limitations.md)。同一台机器、同一会话
里改动前后各跑 5 次（丢弃 1 次预热）的对照：

| 指标 | 改动前 | 改动后 |
|---|---:|---:|
| 快速提示符 `sdl-init` 中位 | 76.9ms | 7.3ms |
| 快速提示符 `process -> first frame` 中位 | 125.9ms | 61.7ms |
| 默认配置 `process -> first frame` 中位 | 125.7ms | 68.1ms |
| 隐藏常驻 RSS | 134.9MiB | 109.8MiB |
| 隐藏常驻 PSS | 42.6MiB | 36.4MiB |
| 隐藏常驻 Anonymous | 32.8MiB | 27.6MiB |

改动后的启动日志和 `/proc/<pid>/maps` 里不再出现 `libdecor-gtk`、`libgtk-3`、
`libcairo`、`libpango` 等映射，stderr 也没有多出 libdecor 的提示行。本文
Linux 基线的快速提示符表、内存表和唤醒表反映最终集成构建的实测。

### 字体延迟加载前后对比

同一台机器、同一会话、同一份配置和命令：改动前是提交 `e150be8` 的构建，改动后
是本分支；快速提示符各跑 5 次并丢弃 1 次预热，唤醒与内存各跑 20 次并丢弃 2 次
预热。改动后启动只打开主字面和一个按当前语言选定的 CJK 字面，Nerd Font 目录
扫描与其余回退字面移出启动路径（首次缺字时加载并缓存），同一字体文件共享一次
只读映射。

| 快速提示符 `font+atlas`（ms） | min | median | max |
|---|---:|---:|---:|
| 改动前 | 5.9 | 6.6 | 8.9 |
| 改动后 | 1.2 | 1.3 | 1.6 |

| 内存检查点 RSS（MiB） | 改动前 | 改动后 | 差值 |
|---|---:|---:|---:|
| 隐藏启动（`hidden startup`） | 135.4 | 117.5 | -17.9 |
| show/hide 之后隐藏（`hidden after show/hide`） | 144.8 | 125.8 | -19.0 |
| 设置面板打开（`settings open`） | 169.6 | 151.1 | -18.5 |
| 关闭设置后隐藏（`hidden after settings close`） | 149.4 | 131.0 | -18.4 |

同一轮隐藏启动的 PSS 从 43.1 降到 35.9 MiB，Anonymous 从 33.1 降到 24.7 MiB，
Private Dirty 从 35.0 降到 24.9 MiB。首次普通输入（ASCII、当前语言中文）命中的
主字面或预加载 CJK 字面已经打开，不触发额外加载；首次 emoji、符号或 Nerd 图标
触发对应字面或目录扫描一次，之后命中缓存。下表是改动后的实测明细。


### 唤醒与常驻内存

`popterm_bench_wake` 和 `popterm_bench_pty` 一样由 release preset 构建到
`build/`。它在隔离运行目录里启动一个隐藏常驻实例（链接宿主机 Wayland socket，
以 `--log-level 2` 运行并像启动基准一样检查 SDL 实际驱动），等 shell 提示符就绪
后测量两种唤醒方式，再在几个操作节点采样常驻进程内存：

```bash
./build/popterm_bench_wake --config /tmp/popterm-bench-linux.toml \
    --fast-prompt --warmup 2 --runs 20

# 额外测量隐藏态大量输出、隐藏空闲回收和清空回滚
./build/popterm_bench_wake --config /tmp/popterm-bench-linux.toml \
    --heavy-output --warmup 1 --runs 5
```

口径（括号里是本工具输出的英文指标名）：

- **端到端（`end-to-end`）**：从一次唤醒动作开始，到父进程读到常驻进程的
  `bench: show -> first frame` 日志行。命令行客户端（`client --show`）的动作点包含
  `fork`/`exec` 拉起 `popterm --show` 客户端、协议握手和等待常驻进程处理；原始
  IPC（`raw IPC`）是测试程序直接连接 Unix socket 发送 `show` 并等待 `ok` 应答。
  每次唤醒前随机等待 0-55ms，用来打散操作系统调度。隐藏态主循环现在由 IPC、PTY
  和平台描述符的事件驱动，不再靠这个随机等待覆盖轮询相位；仍保留它以便和旧基线
  对比。
- **常驻进程内部阶段（`internal show->frame`）**：日志里的
  `bench: show -> first frame`，从常驻进程收到 show 请求到一次完成的
  `SDL_RenderPresent`；不含客户端启动、握手和主循环等待。
- **动画 CPU（`animation CPU`，仅 Linux）**：发送 show 前和日志出现
  `bench: show -> fully visible` 后，各读取常驻进程所有线程
  `/proc/<pid>/task/*/schedstat` 的运行时间（纳秒）求和再作差。它统计常驻进程的
  CPU 时间，不含客户端、shell 和等待合成器的睡眠时间。调度变化会改变揭示期间
  实际渲染的帧数，比较动画渲染成本时用 `taskset -c 15` 固定核心并取多轮中位数。
- **处理前开销（`pre-handler overhead`）**：端到端减去内部阶段。它覆盖客户端启动、
  握手、隐藏态主循环等待，以及常驻进程写出日志到基准进程读到的管道延迟；最后一
  小段属于测量工具本身，不是 popterm 的延迟。隐藏态空闲时主循环阻塞在 SDL 事件
  等待上，IPC/PTY/热键/托盘描述符就绪会立刻唤醒，不按定时器轮询。
- **命令应答（`command ack`）**：原始 IPC 模式的 `show` 命令从开始发送到收到
  `ok` 应答的时间；命令行客户端模式不做这项统计。
- **内存**只采样常驻主进程（不含它的 shell 子进程），单位 MiB：RSS（常驻内存）
  取 `/proc/<pid>/status` 的 `VmRSS`；PSS（共享页按进程比例分摊后的常驻内存）、
  Anonymous（匿名页）、Private Dirty（进程私有脏页）取
  `/proc/<pid>/smaps_rollup`。检查点是隐藏启动稳定后、完整 show/hide 之后、
  设置面板打开期间、首次关闭设置再次隐藏之后、三轮设置打开/关闭循环之后，以及
  隐藏满 2s（深度空闲回收）之后。`--heavy-output` 换用一个基准 shell：只在控制
  文件出现时向隐藏终端输出 12000 行（约 19MB 单元格文本，超过 8MB 回滚预算），
  采样轮询记录隐藏期峰值，等输出停止后的延迟回收生效后再采样，最后通过普通
  `reload` 把 `scrollback_bytes` 设为 0 清空回滚并采样。

本机 20 次（丢弃 2 次预热），驱动 `wayland`、渲染器为 `opengl`：

| 唤醒指标 (ms) | min | median | max |
|---|---:|---:|---:|
| 命令行客户端端到端（`client --show end-to-end`） | 7.72 | 8.54 | 13.24 |
| 命令行客户端内部 show 到首帧（`client --show internal show->frame`） | 2.90 | 3.38 | 7.26 |
| 命令行客户端处理前开销（`client --show pre-handler overhead`） | 4.52 | 5.02 | 5.98 |
| 命令行客户端动画 CPU（`client --show animation CPU`） | 8.19 | 9.66 | 11.50 |
| 原始 IPC 端到端（`raw IPC show end-to-end`） | 3.25 | 4.52 | 6.39 |
| 原始 IPC 内部 show 到首帧（`raw IPC show internal show->frame`） | 2.93 | 3.90 | 5.73 |
| 原始 IPC 处理前开销（`raw IPC show pre-handler overhead`） | 0.28 | 0.39 | 2.43 |
| 原始 IPC 命令应答（`raw IPC show command ack`） | 2.68 | 3.96 | 5.73 |
| 原始 IPC 动画 CPU（`raw IPC show animation CPU`） | 8.35 | 9.80 | 10.86 |

| 内存检查点 (MiB) | RSS | PSS | Anonymous | Private Dirty |
|---|---:|---:|---:|---:|
| 隐藏启动（`hidden startup`） | 92.0 | 29.1 | 19.1 | 19.1 |
| show/hide 之后隐藏（`hidden after show/hide`） | 99.9 | 31.9 | 20.9 | 20.9 |
| 设置面板打开（`settings open`） | 110.5 | 38.3 | 25.9 | 25.9 |
| 关闭设置后隐藏（`hidden after settings close`） | 102.0 | 33.6 | 21.7 | 21.7 |
| 三轮设置打开/关闭后隐藏（`hidden after 3 settings cycles`） | 102.2 | 33.8 | 21.9 | 21.9 |
| 隐藏满 2s（`hidden after 2s idle`） | 102.2 | 33.8 | 21.9 | 21.9 |
这里的“唤醒到首帧”必须分清口径：常驻进程内部 `show -> first frame` 约 3.4ms，
用户触发 `popterm --show` 的端到端中位约 8.5ms，原始 IPC 约 4.5ms；剩下约 5ms
主要是客户端进程启动、一次兼容性握手、等待 `ok` 与日志管道延迟。旧基线中位约
92ms，其中大头是隐藏态 50ms 轮询等待、等待提示符时的 1ms 忙轮询，以及客户端重复
连接/握手的等待轮次；现在隐藏态空闲阻塞在事件等待上，IPC/PTY/热键/托盘描述符
就绪立即唤醒，客户端在一次连接上完成 hello 和命令。Linux Wayland 的 RSS 含
Wayland/Mesa 共享库与驱动堆，PSS 更低；不要把它和 macOS 的 `footprint` 物理占用
直接比较。设置面板打开的额外内存也要相对同一进程的隐藏启动或 show/hide 后状态
看，不能和 macOS 的绝对值混用。

### 空闲与关闭路径的内存回收

| 隐藏启动（`hidden startup`） | 135.4 | 44.4 | 32.9 | 33.1 |
| show/hide 之后隐藏（`hidden after show/hide`） | 144.0 | 48.0 | 34.5 | 34.8 |
| 设置面板打开（`settings open`） | 169.6 | 73.6 | 59.2 | 59.4 |
| 关闭设置后隐藏（`hidden after settings close`） | 145.5 | 49.5 | 35.1 | 35.4 |
| 三轮设置打开/关闭后隐藏（`hidden after 3 settings cycles`） | 145.7 | 49.7 | 35.4 | 35.6 |
| 隐藏满 2s（`hidden after 2s idle`） | 145.7 | 49.7 | 35.3 | 35.5 |
| 隐藏期大量输出峰值（`hidden heavy output peak`） | 154.9 | 57.4 | 44.7 | 44.9 |
| 大量输出停止后隐藏（`hidden after heavy output`） | 154.6 | 57.5 | 44.4 | 44.6 |
| 清空回滚后隐藏（`hidden after scrollback cleared`） | 144.8 | 49.7 | 35.4 | 35.7 |

最后三行来自上面的 `--heavy-output` 运行；其余行来自 `--fast-prompt` 运行。
关闭设置后隐藏这一行改动前是 149.3 RSS / 53.6 PSS / 39.4 Anonymous /
39.6 Private Dirty：设置面板的 ImGui 图集在关闭时本来就销毁，但字体目录、文本
缓冲和搜索/按键缓存等峰值容量以及空闲堆页仍留在进程里；空闲回收把关闭设置后的
隐藏态拉回到接近 show/hide 之后的水平，三轮打开/关闭没有继续累积。大量输出后
活着的 8MB 回滚会继续驻留，所以“输出停止后隐藏”只比峰值低一点；清空回滚后
RSS/Anonymous 回落到约 144.8/35.4，收回了可归还的高水位。

空闲回收只在窗口隐藏、设置关闭且没有等待中的 show 时执行：进入隐藏的下一个
隐藏回合先回收一次，隐藏输出等活动停止 250ms 后再回收一次，隐藏满 2s 做一次
深度回收，实际回收之间至少隔 500ms，show 和首次呈现路径不调用。深度回收释放
绘制批量缓冲和字形缓存桶余量，但保留已经加载的字形图集和字体，所以下一帧不用
重新栅格化可见字形。定时是一次性 SDL timer 事件，不引入周期性唤醒。Linux/glibc
用 `malloc_trim(0)` 归还空闲堆页，macOS 用 `malloc_zone_pressure_relief`，其他
平台是安全空实现；两者都只作用于调用进程自身，不触碰 PTY 子进程或 helper。

### 字形图集与常驻内存

终端字形图集按需增长。旧实现启动时固定预占纹理：1x/1.25x 为 1024²（4 MiB），
2x 为 2048²（16 MiB）。现在所有缩放都从 256²（256 KiB）开始，可见字形放不下时
按 256 → 512 → 1024 → 2048 逐级翻倍，2048² 是上限；到达上限后如果一帧仍放不下，
会清空旧缓存并在同一纹理上重排。一帧绘制到一半遇到图集满时会丢弃这一帧，扩容或
重排后从头重画，所以当前帧的字形、纯色块采样用的白色 1×1 像素、彩色 emoji 和后续
帧都使用新图集的位置。字形缓存最多保留 2048 条，按最近最少使用淘汰；组合簇缓存
最多保留 1024 条，满了整体清空。

本机（同一台 Ubuntu 26.04.1 / 125% 缩放）实测：

| 场景 | 旧图集 | 新图集 | 实测 |
|---|---|---|---|
| 1.25x 普通隐藏启动（本机 bench） | 1024²，4 MiB | 起始 256²，256 KiB | 保持 256² |
| 1x / 1.25x 默认起始（测试） | 1024²，4 MiB | 起始 256²，256 KiB | 屏幕放不下时开始增长 |
| 2x 默认起始（测试） | 2048²，16 MiB | 起始 256²，256 KiB | 384 个不同字形的屏幕增长到 512²，1 MiB |
| 所有缩放上限 | 固定预占 | 2048²，16 MiB | 到达上限改为重排，不再分配 |

图集纹理在软件渲染器里留在进程内存，可以直接从 `/proc` 看到变化；同一份
`popterm_bench_wake --fast-prompt` 配置、`SDL_RENDER_DRIVER=software` 的隐藏启动内存
从 139.0 MiB RSS（PSS 49.1、Anonymous 36.4、Private Dirty 36.7）降到 134.9 MiB
RSS（PSS 45.2、Anonymous 32.7、Private Dirty 32.9），四个检查点都下降约 4 MiB，
和 4 MiB 纹理换成 256 KiB 纹理的差值一致：

| 检查点 | 改动前 RSS (MiB) | 改动后 RSS (MiB) | 差值 |
|---|---:|---:|---:|
| 隐藏启动 | 139.0 | 134.9 | -4.1 |
| show/hide 之后隐藏 | 159.2 | 155.0 | -4.2 |
| 设置面板打开 | 188.6 | 184.7 | -3.9 |
| 关闭设置后隐藏 | 170.1 | 166.2 | -3.9 |

Wayland 默认的 opengl 渲染器把纹理放在驱动侧，进程 RSS 基本不变（隐藏启动 135.3 →
135.1 MiB），选软件渲染器时上表的差值才体现在进程内存里。图集最大 2048²
（16 MiB）只在真正需要时才分配，继续显示更多不同字符时缓存不会无界增长。

### 设置面板字体映射与扫描缓存

2026-12-20 在同一台开发机上用同一份配置（`/tmp/popterm-bench-linux.toml`）、
`--fast-prompt --warmup 2 --runs 10` 在改动前后各跑了一遍
`popterm_bench_wake`。内存是各检查点的单次采样：

| 检查点 (MiB) | RSS | PSS | Anonymous | Private Dirty |
|---|---:|---:|---:|---:|
| show/hide 之后隐藏（改动前） | 144.7 | 49.0 | 35.5 | 37.5 |
| 设置面板打开（改动前） | 169.5 | 73.8 | 59.4 | 62.2 |
| show/hide 之后隐藏（改动后） | 144.6 | 48.9 | 35.5 | 37.4 |
| 设置面板打开（改动后） | 154.2 | 54.5 | 39.8 | 42.5 |

改动后，设置面板打开的额外 Anonymous 和 Private Dirty 从约 24MB 降到约 4-5MB，
少了约 19MB 的整份 CJK TTC 堆复制。RSS 的差值约 15MB，因为字体文件改成只读
映射后，已读过的映射页仍计入 RSS，但不再复制成堆内存，也不占匿名页；PSS 在这台
共享开发机上会随并行运行的进程波动，看匿名页和私有脏页更稳。面板关闭后映射随
ImGui 上下文销毁一起释放，内存回到隐藏状态。

字体文件由 `FontMappings` 按路径去重并持有只读映射，生命周期覆盖整个 ImGui
上下文：`SettingsWindow` 只在 `ImGui::DestroyContext()` 或 `ClearFonts()` 之后
清理映射。字体目录扫描由 `FontCatalog` 缓存，进程内第一次打开设置时扫描一次，
后续重复打开直接复用结果，不再递归遍历字体目录。同一台机器上用
`popterm_bench_wake --keep-logs` 读日志里的 `bench: settings-ui init`：改动前
12.7ms，改动后 5.6ms（另一轮 20 次循环为 5.8ms）。重复打开由单元测试覆盖扫描
只发生一次；新装的字体要重启 popterm 后才会出现在下拉框里，见
[limitations.md](limitations.md)。

## 回滚历史内存与延迟（Linux）

每个窗格的滚动历史按紧凑行存储：一行保存 UTF-8 文本、样式段，以及宽字符和组合
字符的稀疏信息，不再为每个格保存 16 字节的 `Cell`；行尾默认空白照旧裁剪，被淘汰
行的缓冲回到有界缓冲池复用。`popterm_bench_scrollback` 在独立进程里把单窗格
8 MiB 的 `scrollback_bytes` 预算填满，用 `/proc/self/statm` 的 `VmRSS` 差值
（填满后减去引擎初始化后，不含引擎自身）和 glibc `mallinfo2().uordblks` 记账，
并在 plain80 上测延迟。测于 2026-12-20，与上面 Linux Wayland 基线同一台机器、
CMake Release preset 构建：

```bash
./build/popterm_bench_scrollback plain80 120000 --latency
./build/popterm_bench_scrollback plain40 200000
./build/popterm_bench_scrollback plain20 400000
./build/popterm_bench_scrollback color80 120000
./build/popterm_bench_scrollback wide 100000
./build/popterm_bench_scrollback long 60000
```

plain80 是 80 列纯文本行，plain40/plain20 是 40/20 字符行，color80 每 20 个字符
换一次 SGR 颜色，wide 是中文宽字符加组合重音，long 是 200 列行；每种工作负载都
喂足够多行，使历史达到预算上限并持续淘汰。与同一台机器上旧固定 16 字节 cell
存储（同样 8 MiB 预算）的对比：

| 工作负载 | 旧存储保留行数 | 紧凑存储保留行数 | 旧存储 RSS 增量 (MiB) | 紧凑存储 RSS 增量 (MiB) |
|---|---:|---:|---:|---:|
| plain80 | 6204 | 43690 | 8.0 | 6.8 |
| plain40 | 11781 | 55188 | 15.2 | 6.1 |
| plain20 | 21399 | 63550 | 27.6 | 6.1 |
| color80 | 6204 | 34952 | 8.0 | 7.0 |
| long | 2563 | 26886 | 8.0 | 7.1 |

旧存储给每行按完整屏宽分配 cell 缓冲，行尾裁掉空白后容量仍留在分配里，所以短行
越多，RSS 越超过预算；紧凑存储按实际内容记账并复用淘汰缓冲，满载时每窗格额外
内存约 6-7 MiB。宽字符工作负载保留 29127 行，RSS 增量 7.2 MiB；`mallinfo2`
记账与 RSS 增量一致。plain80 延迟（历史 43690 行、整段文本约 3.5 MB）：

| 操作 | 平均耗时 |
|---|---:|
| 滚到某个历史位置并物化 24 行视口（100 个均匀位置） | 0.004ms |
| 全文搜索无命中（扫完整段历史） | 8.3ms |
| 复制最老的一屏（1943 字节） | 0.02ms |
| 复制整段历史（3540753 字节） | 12.1ms |

旧存储 6204 行（约 0.5 MB 文本）的全文搜索约 1.1ms、复制整段约 1.2ms；按文本
字节折算，搜索吞吐基本持平，复制约慢四成，但换来同样预算下 7 倍的保留行数和
更低的满载内存。滚动、搜索和复制都在毫秒级，大历史下没有明显等待。

### 图片缓存预算与纯文本常驻内存

图片缓存的固定上限和淘汰规则见 [limitations.md](limitations.md)。普通纯文本会话
不创建图片缓冲，也没有图片预算占用；本机同一台机器、同一份配置（上面的
`/tmp/popterm-bench-linux.toml`，`--fast-prompt`）用下面的命令对比改动前后的
常驻内存，单位 MiB：

```bash
./build/popterm_bench_wake --config /tmp/popterm-bench-linux.toml \
    --fast-prompt --warmup 1 --runs 5
```

| 检查点 | 改动前 RSS / PSS | 改动后 RSS / PSS | 差值（RSS / PSS） |
|---|---:|---:|---:|
| 隐藏启动 | 135.1 / 45.5 | 135.0 / 45.5 | -0.1 / 0.0 |
| show/hide 之后隐藏 | 144.3 / 48.9 | 144.4 / 47.9 | +0.1 / -1.0 |
| 设置面板打开 | 169.1 / 73.7 | 169.2 / 73.9 | +0.1 / +0.2 |
| 关闭设置后隐藏 | 149.1 / 53.6 | 149.2 / 53.8 | +0.1 / +0.2 |

差值都在本机跑间波动（约 ±0.2 MiB，PSS 单次 ±1 MiB）之内，纯文本会话的隐藏启动
和常驻内存没有可见增长。图片会话的理论占用上限由每窗格/全局图片预算与纹理缓存
预算封顶，不再随回滚历史里出现的图片数量持续增长。

### 设置面板字形范围

2026-12-20 在同一台开发机、同一份配置和同一组 `popterm_bench_wake
--fast-prompt --warmup 2 --runs 10` 下复测。设置面板的字形集合来自
`src/ui/SettingsGlyphs.cpp`：面板静态文案（含分组标题、标签页标题、字体/主题/快捷键
提示和校验/保存状态）、`ConfigSchema` 里每个键的中英文标签、提示和枚举标签、
各能力组合追加的平台说明、主题 preset 名称和 slug，以及可打印 ASCII。总计 464 个
码点（369 个中文/全角标点 + 95 个 ASCII），不再把 ImGui 的
`GetGlyphRangesChineseSimplifiedCommon()`（约 2500 个常用汉字加假名）作为字形范围。

ImGui 1.93 的 SDL 渲染后端支持动态字体图集，本来就只在字形实际绘制时烘焙；本轮把
范围换成上面的精确集合后，中英文切换不需要重建图集，搜索框、字体筛选和字体路径
状态里的任意中文在显示时从合并的 CJK 字体按需加载。单元测试实测首帧中文界面只加载
57 个字形（含配置路径），把全部中英文界面/配置文案都走一遍共加载 442 个字形，
17px、1x 下最大用到 512×256 图集（`popterm_settings_tests` 断言少于 1200 个字形，
并有任意中文输入不出现缺字的覆盖）。

| 检查点 (MiB) | RSS | PSS | Anonymous | Private Dirty |
|---|---:|---:|---:|---:|
| show/hide 之后隐藏（改动前） | 144.6 | 46.5 | 35.6 | 37.6 |
| 设置面板打开（改动前） | 154.2 | 52.2 | 39.9 | 42.7 |
| 关闭设置后隐藏（改动前） | 149.1 | 51.0 | 39.1 | 41.9 |
| show/hide 之后隐藏（改动后） | 144.6 | 46.4 | 35.5 | 37.5 |
| 设置面板打开（改动后） | 154.4 | 52.2 | 39.9 | 42.7 |
| 关闭设置后隐藏（改动后） | 149.2 | 51.0 | 39.1 | 41.9 |

改动前后的进程内存在测量噪声内（RSS/私有脏页差异不超过 0.2MiB）：因为当前 ImGui
动态图集在改动前也只为实际显示的字形建图集，设置面板打开的额外 Anonymous 和
Private Dirty 一直是约 4-5MB，并没有整份常用汉字图集驻留。本轮确认精确字形集合能
覆盖全部中英文文案和配置提示，把字形源从通用常用汉字表收缩到 464 个码点并留在
可测试的单一来源里，同时没有让打开耗时或内存回退：日志里的
`bench: settings-ui init` 本轮为 5.4ms，上次基线 5.6ms（单次波动约 5-7ms）。

## Linux 渲染后端对比（OpenGL / Vulkan）

测于 2026-12-20，与上一节同一台 Ubuntu 26.04.1 机器（SDL 3.4.2、Mesa 26.2.4、
AMD Radeon 860M、GNOME Wayland 125%）。评估期间机器上还有并行构建和基准任务，
同一配置重复运行的绝对值有波动；下面只看方法和数量级。用同一 Release 二进制
通过 `SDL_RENDER_DRIVER=opengl` / `vulkan` 强制后端，X11 另外设置
`SDL_VIDEO_DRIVER=x11`；配置都是 `/tmp/popterm-bench-linux.toml`（来自
`examples/config.toml`，去掉 macOS 字体路径，`--fast-prompt` 时 shell 换成
`/bin/sh`）。启动测量命令与上一节相同，例如：

```bash
SDL_RENDER_DRIVER=vulkan tools/bench-startup.sh \
    --config /tmp/popterm-bench-linux.toml --fast-prompt --warmup 1 --runs 5

SDL_VIDEO_DRIVER=x11 SDL_RENDER_DRIVER=opengl tools/bench-startup.sh \
    --config /tmp/popterm-bench-linux.toml --fast-prompt --warmup 1 --runs 5

SDL_RENDER_DRIVER=opengl ./build/popterm_bench_wake \
    --config /tmp/popterm-bench-linux.toml --fast-prompt --warmup 2 --runs 20

SDL_VIDEO_DRIVER=x11 SDL_RENDER_DRIVER=vulkan ./build/popterm_bench_wake \
    --config /tmp/popterm-bench-linux.toml --fast-prompt --warmup 2 --runs 10
```

### 启动耗时

单位 ms。Wayland 两行是两次各 5 次（丢弃 1 次预热）测量得到的中位数范围，X11
两行是单轮 5 次的中位数：

| 配置 | `sdl-init` | `window+gfx` | `process -> first frame` | `show -> fully visible` |
|---|---:|---:|---:|---:|
| Wayland OpenGL | 73-78 | 28-29 | 129-131 | 225-232 |
| Wayland Vulkan | 72-80 | 35-38 | 129-141 | 412-422 |
| X11 OpenGL | 10.5 | 69.4 | 109.2 | 229.6 |
| X11 Vulkan | 11.9 | 50.2 | 93.5 | 228.4 |

X11 下 Vulkan 的 `window+gfx`（窗口与 renderer 创建）比 OpenGL 少约 19ms，
`process -> first frame` 少约 16ms；Wayland 下没有这层收益，`window+gfx` 反而
略慢。Wayland Vulkan 的 `show -> fully visible` 明显变慢是因为默认 `auto` 中心
缩放动画收尾时偶尔出现呈现阻塞；显式 `fade`、`slide`、`wipe`、`crt` 约
225-235ms，`scale` 多数约 220-235ms，偶尔单次到 600ms 级。限制见
[limitations.md](limitations.md)。

### 唤醒与常驻内存

唤醒中位数（ms，`popterm_bench_wake`）：

| 指标 | X11 OpenGL | X11 Vulkan |
|---|---:|---:|
| `client --show end-to-end` | 200.9 | 198.8 |
| `client --show internal show->frame` | 118.7 | 115.5 |
| `raw IPC show end-to-end` | 147.5 | 146.3 |
| `raw IPC show internal show->frame` | 119.0 | 118.0 |
| `raw IPC show command ack` | 146.8 | 145.6 |

两种后端在 X11 上的唤醒耗时差别在波动范围内。Wayland OpenGL 沿用上一节的
20 次基线（内部 `show->frame` 中位约 6.8ms，raw IPC 端到端约 19.9ms）；
Wayland Vulkan 的 `popterm_bench_wake` 在隐藏后立即 `show` 时会因合成器断开连接
中断，所以没有完整的 20 次唤醒数据。

内存（MiB，`/proc/<pid>/status` 的 `VmRSS` 和 `/proc/<pid>/smaps_rollup` 的
`Pss` / `Anonymous`，口径与 `popterm_bench_wake` 相同）。隐藏启动是常驻进程
保持隐藏时的值；“连续 8 次显隐”是同一进程反复 `--show`（等 0.9s）和 `--hide`
（等 0.6s）后再采样：

| 场景 | OpenGL RSS / PSS / Anonymous | Vulkan RSS / PSS / Anonymous |
|---|---|---|
| Wayland 隐藏启动 | 135.1 / 45.5 / 33.0 | 123.1 / 37.8 / 25.4 |
| Wayland 连续 8 次显隐后 | 144.8 / 46.6 / 35.5 | 165.4 / 75.8 / 66.1 |
| X11 隐藏启动 | 111.2 / 39.9 / 28.0 | 98.8 / 31.8 / 20.2 |
| X11 连续 8 次显隐后 | 120.4 / 41.0 / 30.4 | 112.6 / 42.4 / 32.6 |
| X11 `bench_wake` 10 次测量之后 | 120.3 / 43.4 / 30.5 | 132.4 / 64.2 / 52.5 |

隐藏启动时 Vulkan 的 RSS 低约 12MB（PSS 低约 7-8MB，Anonymous 低约 8MB）；但
Vulkan 在每次显隐后会继续增长（Wayland 每循环约 +5MB，X11 约 +1.5MB），而
OpenGL 首次显示后基本持平。最后一行是 `popterm_bench_wake` 跑完客户端和原始
IPC 两种唤醒（共 24 个显隐循环）后的常驻值，因此 Vulkan 反而明显高于 OpenGL。
基于这些结果和 [limitations.md](limitations.md) 记录的显隐竞态，默认继续用
OpenGL。

### 首帧与动画渲染复用（本轮改动）

测于同一台机器、同一 Wayland 会话和 release preset，2026-12-20；改动前是提交
`e150be8`，改动后是本轮工作树。默认窗口仍是上面的 1000x620；大网格只把那两个
键改成 `width = 1500`、`height = 900`（当前 125% 缩放下约 187x52 个单元格）：

```bash
sed -e 's/^width = 1000/width = 1500/' -e 's/^height = 620/height = 900/' \
    /tmp/popterm-bench-linux.toml > /tmp/popterm-bench-linux-large.toml

# 冷启动：10 次测量，丢弃 1 次预热；两份二进制用同一个构建目录测
tools/bench-startup.sh --binary <binary> --config <config> --fast-prompt \
    --warmup 1 --runs 10

# 唤醒与动画 CPU：固定一个核，20 次测量，丢弃 2 次预热
taskset -c 15 ./build/popterm_bench_wake --binary <binary> --config <config> \
    --fast-prompt --warmup 2 --runs 20
```

渲染相关的冷启动阶段（`--fast-prompt`，中位毫秒）：

| 指标 | 默认窗口改动前 | 默认窗口改动后 | 大网格改动前 | 大网格改动后 |
|---|---:|---:|---:|---:|
| show -> first frame | 10.7 | 10.2 | 9.9 | 10.3 |
| show -> fully visible | 231.3 | 227.9 | 229.8 | 230.2 |

`process -> first frame` 由 `sdl-init` 与 `/bin/sh` 提示符主导，同一台机器上
±5ms 以上的跑间波动盖过了这里的差异，所以只列绘制路径附近的阶段。`show -> fully
visible` 主要由配置的 220ms 动画时长决定，不是渲染成本。首帧完全被背景遮挡或
整体不可见时只画背景；揭示帧开始复用终端图层的绘制命令，窗口缩放改变像素比例时
按当前比例重新对齐几何，比例不变时直接复用已经对齐好的绘制数据。

固定核心后的唤醒与动画 CPU（中位毫秒）：

| 指标 | 默认窗口改动前 | 默认窗口改动后 | 大网格改动前 | 大网格改动后 |
|---|---:|---:|---:|---:|
| client 内部 show 到首帧 | 8.09 | 8.10 | 9.69 | 9.48 |
| raw IPC 内部 show 到首帧 | 7.69 | 7.63 | 8.83 | 8.29 |
| client 动画 CPU | 14.00 | 12.52 | 14.29 | 10.69 |
| client 端到端 | 93.35 | 91.67 | 91.23 | 92.58 |
| raw IPC 端到端 | 22.64 | 17.61 | 19.89 | 17.32 |

唤醒墙钟指标在不同轮次会上下浮动约 1-2ms，重跑时方向不一致；内部 show 到首帧
没有一致回归。动画 CPU 的下降是稳定的：同一配置重复几组结果，默认窗口约从
14-15.7ms 降到 12.5-13.3ms，大网格约从 13-15.5ms 降到 9.7-12.9ms。220ms 的动画
墙钟不变，但渲染 CPU 明显下降。

## macOS 冷启动基线

测于 Darwin 27.2.0 arm64（Apple Silicon）、AppleClang C++23、CMake Release
（`-O3`）、Homebrew 的 SDL3/FreeType、ad-hoc 签名的 `.app`。6 次运行（丢弃 1 次
预热，测 5 次），页面缓存已热，默认 `examples/config.toml`（`zsh`、
`prewarm = true`）。这台机器是开发机不是测试台：把这些数字当作本机的回归基线，
在其他硬件或系统构建上绝对数值会不同。跑与跑之间的波动大约 ±2-4ms。字体发现
取决于装了什么字体；要跨机器比较，就在基准配置里固定 `[font] path`。

| 阶段 | min (ms) | median (ms) | max (ms) |
|---|---:|---:|---:|
| process -> run | 0.1 | 0.1 | 0.2 |
| config.load | 0.8 | 0.8 | 0.9 |
| config.paths | 0.0 | 0.0 | 0.0 |
| config.lang | 2.8 | 2.9 | 3.0 |
| config.keys | 0.0 | 0.0 | 0.0 |
| pty | 9.6 | 9.6 | 9.7 |
| spawn at (绝对值) | 0.8 | 0.8 | 0.9 |
| sdl-init | 55.9 | 56.7 | 58.5 |
| window+gfx | 19.4 | 19.8 | 20.9 |
| font+atlas | 2.1 | 2.1 | 2.3 |
| engine | 0.1 | 0.1 | 0.1 |
| ipc+hotkey | 0.8 | 0.8 | 0.8 |
| tray setup（首帧之后） | 8.0 | 8.2 | 8.3 |
| shell prompt | 160.2 | 160.9 | 163.3 |
| **process -> first frame** | **164.2** | **165.1** | **167.5** |
| first frame (App::run) | 164.1 | 165.0 | 167.3 |
| show -> first frame | 71.3 | 72.4 | 72.6 |
| show -> fully visible | 291.0 | 296.2 | 305.0 |

新进程的第 1 次运行，在二进制页面已经缓存之后通常和后面几次一样。**重新编译会
打破这一点**：链接后的第一次启动要付代码签名和页面缓存的钱（早前一次运行里
`SDL_Init` 单独就花了约 446ms），所以重新构建后用 `--warmup 1` 再测。

应用自己的初始化约 94ms：`SDL_Init` 约 57ms、窗口与渲染器约 20ms、PTY 拉起约
10ms、配置约 4ms、字体图集约 2ms、引擎和 IPC 约 1ms。之后首帧要等 prewarmed
shell 吐出提示符：这台机器上 zsh 要约 161ms。换提示符框架改变的是首帧，不是
popterm。

### 两种配置：默认受 shell rc 制约，快速提示符受初始化制约

默认配置用 `examples/config.toml`（`shell = "/bin/zsh"`），所以约 165ms 首帧里有
约 161ms 是用户的 zsh、`.zshrc` 和提示符设置。这个数字**受 shell rc 制约**，说明
不了 popterm 本身。

`--fast-prompt` 会复制配置并把 `[term] shell` 换成 `/bin/sh`，它不加载用户 rc：

```bash
tools/bench-startup.sh --fast-prompt --warmup 1 --runs 5
```

这是同一个二进制的**应用初始化下限**：首帧中位约 107.3ms（`process -> first
frame` 约 107.4ms），shell 提示符约 102.8ms。与默认配置约 58ms 的差距是 shell
配置，不是 popterm。用一个立刻打印然后挂起的假 shell，可以量到完全不含 shell
启动的硬下限：

```bash
printf '#!/bin/sh\nprintf "ready\\n"\nsleep 30\n' > /tmp/fastshell.sh
chmod +x /tmp/fastshell.sh
sed 's|shell = "/bin/zsh"|shell = "/tmp/fastshell.sh"|' \
    examples/config.toml > /tmp/instant-prompt.toml
tools/bench-startup.sh --config /tmp/instant-prompt.toml --warmup 1 --runs 5
```

提示符立刻可用时，下限是**中位约 106.8ms（104.6-108.5ms）**：约 94ms 初始化，加
约 13ms 从 show 请求到第一次 present。剩下的初始化几乎全是 SDL3/Cocoa
（`SDL_Init` 约 57ms，窗口与渲染器约 20ms）；终端特有的工作（PTY 约 10ms、字体
图集约 2ms、引擎 0.1ms）合计约 12ms。

### 拉起 shell 的顺序（本轮改动）

`resolveUiLanguage`（macOS 上中位约 2.9ms：`CFLocaleCopyPreferredLanguages` 加
`CFLocaleCopyCurrent` 加 `CFPreferences`）、配置路径规范化（不到 0.1ms）和
`loadBindings`（不到 0.1ms）以前跑在 prewarm 的 `newSession()` 之前。它们只用于
界面文案、IPC hello 和按键事件，启动 shell 并不需要，所以现在紧接着拉起之后、
在 SDL 初始化之前执行。单实例探测仍在拉起之前，`cfg_` 在它之前已经完整加载。

同一台机器、同一会话的前后对比（测 5 次加 1 次预热，默认配置）：

| | 改动前 | 改动后 | 差值 |
|---|---:|---:|---:|
| spawn at（App::run 到拉起）中位 | 3.7ms | 0.8ms | **-2.9ms** |
| first frame (App::run) 中位 | 165.9ms | 165.0ms | -0.9ms |
| process -> first frame 中位 | 166.0ms | 165.1ms | -0.9ms |
| shell prompt 中位 | 162.0ms | 160.9ms | -1.1ms |
| pty 阶段中位 | 9.7ms | 9.6ms | ~0 |

拉起的收益是稳定的（每组 A/B 都是约 2.9ms）。端到端首帧的收益约 1ms，落在这台
机器 ±2-3ms 的跑间波动之内，因为 shell 启动本身就有几毫秒起伏；在交替的 A/B 运行
里它从未变差。用户可见行为没有变化：同一个 shell、同一套环境、同样的失败信息。

## 更早的启动改动（托盘与提示符等待）

有两项只影响计时的改动：

1. **托盘放到首帧之后。** `setupTray()` 以前在循环之前运行。`NSStatusItem` 和
   菜单构建花约 8ms，而绘制并不需要它。现在它跑在呈现首帧的那一轮循环末尾；隐藏
   启动时跑在第一个空闲回合（此时没有待画的帧，所以菜单不会迟到）。热键和 IPC 的
   注册仍然保持尽早。单独看：`ipc+hotkey` 从约 9.1ms 降到约 0.8ms，首帧之后多出
   一行约 8.1ms 的 `tray setup`。
2. **提示符等待的 tick（已被事件驱动唤醒取代）。** 当时窗口隐藏时事件循环用 50ms
   超时，排在 shell 首次输出后面的 show 可能比提示符晚最多 50ms；先用
   `wc_.isPendingShow()` 的 1ms 超时消除了旧数字里的量化（首帧 168-223ms，双峰
   分布）。后来事件循环改为等待 IPC/PTY/平台描述符，隐藏态空闲不再有定时唤醒，
   等待提示符时也由 PTY 输出直接唤醒，1ms 忙轮询已删除；修改前约 92ms 的端到端
   唤醒见上面的“唤醒与常驻内存”。

同一台机器、同一会话的前后对比（各 5 次，默认配置）：

| | 改动前 | 改动后 | 差值 |
|---|---:|---:|---:|
| 首帧中位 | 217.9ms | 162.9ms | **-55.0ms** |
| 首帧 min-max | 168.5-222.6ms | 161.8-168.7ms | 波动收窄 |
| ipc+hotkey 中位 | 9.1ms | 0.8ms | -8.3ms |
| tray setup | （含在 ipc+hotkey 里） | 首帧后 7.9ms | 移位 |

提示符立刻可用时，前后是从约 113.8ms 到约 103.7ms 中位（约 10ms），就是托盘移位
加上去掉 50ms 等待的量化（提示符在循环开始时已经在了）。

### 没有移走的候选

决定之前，在同一份构建上用临时探针量过下面这些（单次运行值，亚毫秒的条目当作
上界看）：

| 候选 | 成本 | 决定 |
|---|---:|---|
| `applyWindowChrome`（圆角、投影） | 0.4ms | 保持尽早：否则首帧的圆角和投影明显不对 |
| `SDL_StartTextInput` | 0.2ms | 现在不在隐藏启动时调用，改由 IME 状态机在首次可见并聚焦时启动（原测量说明它本就不是启动瓶颈） |
| 第一次 `updateTextInputArea` | < 0.01ms | 保持：一次比较，最多一次 SDL 调用 |
| `registerHotkey` | 0.1ms | 保持尽早：进入循环前必需 |
| `single_.listen` | 0.1ms | 保持尽早：IPC 必须在进入循环前就绪 |
| 窗口创建 / 渲染器 / 字体图集 | 约 19 + 约 2ms | 无法推迟：绘制需要 |

用的规则是：只搬走那一帧看不见、**并且**至少值 1-2ms 的工作。托盘是唯一同时满足
两条的。

## 为什么不做原生后端

剩下的冷启动时间不是终端模拟的工作：

- 约 76ms 是 SDL3/Cocoa 初始化以及窗口与渲染器创建（`SDL_Init` 约 57ms，隐藏
  窗口加渲染器约 20ms）。SDL 视频驱动在能画任何东西之前先建 `NSApplication`、
  隐藏窗口和 Metal 后端渲染器。配置、PTY、字体图集和网格再加约 16ms。
- 默认配置下，之后首帧还要等 prewarmed shell 的提示符（这台机器约 161ms）。那是
  用户的 zsh 和提示符配置，不是 popterm；`prewarm = true` 已经把拉起和 SDL 初始化
  重叠了，而 1.2 秒的 `kPromptWaitMs` 截止时间保证沉默的 shell 不会让窗口永远
  不出现。
- 终端特有的工作在那之后约 12ms（PTY prewarm、字体图集、网格）。

想把时间压到约 100ms 以下，得用直接调 AppKit + Metal 的实现替掉 SDL 的窗口、事件
和渲染层，多半还要自己写字体图集和 GPU 提交路径。那是平台和渲染层的重写，不是
启动优化，v1 不做。与 Ghostty 等终端的对比见下一节。

## PTY 创建与 tab 回收

`popterm_bench_pty` 在没有 SDL 的情况下测量创建和回收路径（先
`cmake --build build --target popterm_bench_pty`，再运行它）。下面是 3 次运行、
`-O3`、同一台机器的数字；「改动前」一列来自 `c1b36c6`（重新执行辅助进程之前的
那次提交）：

| 阶段 | 改动前（`fork`，阻塞） | 改动后（辅助进程 + 回收器） |
|---|---|---|
| 创建（均值） | 2.85ms | 4.22ms |
| 有并发分配线程时的创建 | 1.77ms | 3.02ms |
| 关 tab，子进程收到 SIGHUP 退出 | 界面阻塞 10.9ms | 0.02ms |
| 关 tab，子进程忽略 SIGHUP | 界面阻塞 174.4ms | 0.04ms（约 171ms 时在别的线程回收） |

辅助进程让每次创建多花约 1.4ms（多一次 exec），换来的是：多线程进程里不再有
`fork()`，也避开了在 Darwin 上打开控制终端时的文件动作顺序陷阱。关 tab 不再阻塞
界面；150ms 的 SIGHUP 宽限和 SIGKILL 升级都在回收线程上完成。

## 与其他终端的启动对比

各家报告的数字随硬件和方法差 3-5 倍，只看数量级：

- **Ghostty（macOS）**：社区基准约 45-95ms；它用的是原生 AppKit + Metal 外壳，
  不是跨平台工具包。
- **Ghostty（Linux，GTK）**：维护者说正常冷启动 300-500ms，几乎全是 GTK 初始化，
  Ghostty 对此「无能为力」（[讨论 #8475](https://github.com/ghostty-org/ghostty/discussions/8475)、
  [单实例文档](https://ghostty.org/docs/help/gtk-single-instance)）。
- **Alacritty / foot / st**：在几份独立对比里，Linux 上大致 50-100ms；Alacritty
  通常是最快的主流终端。
- **popterm**：macOS arm64、默认 zsh 提示符下，进程入口到首帧约 165ms
  （`--fast-prompt` 立即起 `/bin/sh` 时约 107ms），其中约 94ms 是应用初始化，
  含约 76ms 的 SDL3/Cocoa。大约是 Ghostty-macOS 的两倍，比 GTK 版 Ghostty 快
  数倍，但不替换 macOS 上的 SDL 就到不了原生 AppKit 的水平。

对常驻热键终端来说，真正的指标是唤醒延迟（到首帧约 12-23ms），这已经和最快的
终端同一档。`prewarm = true`（默认）在启动时就拉起 shell 并保持温热；
`prewarm = false` 把这笔开销推到第一次唤出。
