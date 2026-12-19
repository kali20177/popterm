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
| 打开设置（`--settings` 或齿轮） | 约 30ms（热缓存，2026-12-05 在本机测得 25-37ms），含创建独立设置窗口与 renderer、建 ImGui 上下文并载入字体，以及面板首帧；每次打开都付，因为关闭时这些都销毁。字体目录第一次扫描受磁盘缓存影响，可能明显更慢 |
| 冷启动，默认配置 | 见下面的基线 |

## 内存与二进制体积（macOS）

| 指标 | 数值 |
|---|---|
| 二进制 | 约 1.4MB（SDL3 和 FreeType 是动态库；ImGui 静态链接） |
| 物理占用 | 从未打开设置面板时约 23MB；带满 8MB 滚动历史和回退字体约 27MB。面板打开期间额外占用约 50MB 的 ImGui 字体数据与图集，关闭即释放 |
| 线程 | 3 个（主线程、I/O、子进程回收） |

内存数字取自同一份 Release 构建的物理占用（`footprint`，与活动监视器的「内存」
接近）。它会随安装的回退字体和 `scrollback_bytes` 变化。

## 冷启动基准

`tools/bench-startup.sh` 是可重复的冷启动检查。它用 `POPTERM_BENCH=1` 启动应用，
等首帧和 shell 提示符，通过正常的 `--quit` IPC 命令退出，然后打印每个 `bench:`
阶段的 min / median / max。每次运行用自己的 `TMPDIR`（Linux 上还有
`XDG_RUNTIME_DIR`）和一份复制出来的配置，所以不会碰到真实的 popterm 实例，也不
留下进程或临时目录。Linux Wayland 会话下，脚本会把真实的 Wayland socket 软链进
这个隔离目录，并打印每次运行实际选中的 SDL 视频驱动；如果 Wayland 会话静默回退
到 X11，本次运行会失败（显式设置 `POPTERM_XWAYLAND=1` 或 `SDL_VIDEODRIVER` 时
按显式选择只报告驱动）。Linux 上的完整基线见后面的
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
| `font+atlas` | 字体发现、FreeType 字面、字形图集、渲染器初始化 |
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
| process -> run | 0.2 | 0.2 | 0.3 |
| config.load | 0.1 | 0.2 | 0.2 |
| config.paths | 0.0 | 0.0 | 0.0 |
| config.lang | 0.0 | 0.0 | 0.0 |
| config.keys | 0.0 | 0.0 | 0.0 |
| pty | 3.3 | 3.6 | 4.5 |
| spawn at (绝对值) | 0.1 | 0.2 | 0.2 |
| sdl-init | 70.1 | 73.3 | 81.4 |
| window+gfx | 28.7 | 29.1 | 37.5 |
| font+atlas | 4.9 | 6.6 | 8.9 |
| engine | 0.1 | 0.1 | 0.2 |
| ipc+hotkey | 1.2 | 1.4 | 2.1 |
| tray setup（首帧之后） | 3.5 | 5.0 | 10.4 |
| shell prompt | 112.5 | 114.7 | 120.8 |
| **process -> first frame** | **126.5** | **129.1** | **136.8** |
| first frame (App::run) | 126.2 | 128.9 | 136.6 |
| show -> first frame | 10.9 | 12.4 | 15.0 |
| show -> fully visible | 224.3 | 226.8 | 233.5 |

默认配置（本机 `/bin/zsh`）的中位数是：`process -> first frame` 124.6ms
（123.7-128.8ms）、`shell prompt` 112.9ms、`show -> first frame` 10.2ms、
`show -> fully visible` 232.8ms。Linux 上冷启动的大头是 `sdl-init`（约 73ms）
和窗口/渲染器创建（约 29ms）；popterm 自身的配置、PTY、字体内核合计约 12ms。

### 唤醒与常驻内存

`popterm_bench_wake` 和 `popterm_bench_pty` 一样由 release preset 构建到
`build/`。它在隔离运行目录里启动一个隐藏常驻实例（链接宿主机 Wayland socket，
并像启动基准一样检查 SDL 实际驱动），等 shell 提示符就绪后测量两种唤醒方式，再
在几个操作节点采样常驻进程内存：

```bash
./build/popterm_bench_wake --config /tmp/popterm-bench-linux.toml \
    --fast-prompt --warmup 2 --runs 20
```

口径：

- **end-to-end**：从一次唤醒动作开始，到父进程读到 daemon 的
  `bench: show -> first frame` 日志行。`client --show` 的动作点包含 fork/exec
  `popterm --show` 客户端、协议握手和等待 daemon 处理；`raw IPC show` 是测试程序
  直接连接 Unix socket 发送 `show` 并等待 `ok`。每次唤醒前随机等待 0-55ms，覆盖
  隐藏态主循环的轮询相位。
- **internal show->frame**：daemon 日志里的 `bench: show -> first frame`，从 daemon
  收到 show 请求到一次完成的 `SDL_RenderPresent`；不含客户端启动、握手和主循环
  等待。
- **pre-handler overhead** = end-to-end − internal show->frame，是客户端和隐藏态
  主循环在 daemon 处理命令之前花掉的时间。
- **内存**只采样常驻主进程（不含它的 shell 子进程），单位 MiB：RSS 取
  `/proc/<pid>/status` 的 `VmRSS`，PSS、Anonymous、Private Dirty 取
  `/proc/<pid>/smaps_rollup`。检查点是隐藏启动稳定后、完整 show/hide 之后、
  设置面板打开期间，以及关闭设置再次隐藏之后。

本机 20 次（丢弃 2 次预热），驱动 `wayland`、renderer `opengl`：

| 唤醒指标 (ms) | min | median | max |
|---|---:|---:|---:|
| client --show end-to-end | 17.64 | 90.61 | 112.74 |
| client --show internal show->frame | 5.73 | 6.73 | 10.34 |
| client --show pre-handler overhead | 10.14 | 83.77 | 104.55 |
| raw IPC show end-to-end | 7.82 | 16.76 | 56.08 |
| raw IPC show internal show->frame | 6.37 | 7.15 | 9.46 |
| raw IPC show pre-handler overhead | 0.32 | 10.09 | 49.10 |
| raw IPC show command ack | 7.19 | 16.23 | 55.24 |

| 内存检查点 (MiB) | RSS | PSS | Anonymous | Private Dirty |
|---|---:|---:|---:|---:|
| 隐藏启动 | 134.2 | 45.3 | 33.0 | 33.3 |
| show/hide 之后隐藏 | 144.7 | 49.0 | 35.5 | 35.8 |
| 设置面板打开 | 169.5 | 73.8 | 59.4 | 59.7 |
| 关闭设置后隐藏 | 149.4 | 53.7 | 39.3 | 39.6 |

这里的“唤醒到首帧”必须分清口径：内部 `show -> first frame` 只有约 7ms，而用户
触发 `popterm --show` 的端到端中位约 91ms，差距来自客户端进程启动、兼容性握手、
隐藏态轮询唤醒和等待 ack。Linux Wayland 的 RSS 含 Wayland/GTK/Mesa 共享库与驱动
堆，PSS 更低；不要把它和 macOS 的 `footprint` 物理占用直接比较。设置面板打开的
额外内存也要相对同一进程的隐藏启动或 show/hide 后状态看，不能和 macOS 的绝对值
混用。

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
2. **提示符等待的 tick。** 窗口隐藏时事件循环用 50ms 超时。排在 shell 首次输出
   后面的 show 正是这个状态，而 I/O 泵在事件等待之后才跑，所以首帧可能比提示符
   晚最多 50ms。现在 `wc_.isPendingShow()` 会选 1ms 超时；等待仍受既有的 1.2 秒
   提示符截止时间限制，之后回到正常的 16/50ms tick。这消除了旧数字里的量化
   （首帧 168-223ms，双峰分布），也是真实提示符下改善的大头。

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
