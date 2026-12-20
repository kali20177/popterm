# 性能

这份文档只记录关键指标和复现方法。数字来自本机 Release 构建，换硬件、字体、
桌面合成器或 SDL 版本都会变化，不应当当作跨机器保证值。

除特别注明外，“延迟概览”“内存与二进制体积”里的数字是 macOS 本机基线；
Linux Wayland 的实测见 [Linux Wayland 基线](#linux-wayland-基线)。

## 延迟概览（macOS）

| 指标 | 数值 |
|---|---|
| 唤醒到首帧 | 约 12-23ms |
| 唤出到完全可见 | 约 235-245ms，其中动画按 `examples/config.toml` 的 220ms |
| 打开设置（`--settings` 或齿轮） | 约 30ms（热缓存，含创建独立设置窗口与 renderer、建 ImGui 上下文并载入字体，以及面板首帧；每次打开都付，字体文件只读映射，字体目录只在进程内第一次打开时扫描） |
| 冷启动，默认配置 | 见下面的基线 |

## 内存与二进制体积（macOS）

| 指标 | 数值 |
|---|---|
| 二进制 | 约 1.4MB（SDL3 和 FreeType 是动态库；ImGui 静态链接） |
| 物理占用 | 从未打开设置面板时约 23MB；带满 8MB 滚动历史和回退字体约 27MB。面板打开期间额外占用 ImGui 字体映射与图集（字体文件不再整份复制进堆），关闭即释放；Linux Wayland 的实测见下 |
| 线程 | 4 个（主线程、I/O、子进程回收、事件唤醒等待） |

物理占用取自同一份 Release 构建的 `footprint`，与活动监视器的「内存」接近；
它会随安装的回退字体和 `scrollback_bytes` 变化。滚动历史改为紧凑行存储后的
实测见 [回滚历史内存与延迟](#回滚历史内存与延迟linux)。上面的 macOS 物理占用
还没有重新测量。

## 冷启动基准

`tools/bench-startup.sh` 是可重复的冷启动检查。它用 `POPTERM_BENCH=1` 启动应用，
等首帧、shell 提示符和登场动画结束，通过正常的 `--quit` IPC 命令退出，再打印每个
`bench:` 阶段的 min / median / max。每次运行使用自己的 `TMPDIR`（Linux 上还有
`XDG_RUNTIME_DIR`）和一份复制出来的配置，不会碰到真实实例或留下临时目录。

Linux Wayland 会话下，脚本会把真实的 Wayland socket 软链进隔离目录，并打印每次
运行实际选中的 SDL 视频驱动；如果 Wayland 会话静默回退到 X11，本次运行会失败。
显式设置 `POPTERM_XWAYLAND=1` 或 `SDL_VIDEO_DRIVER`（旧的 `SDL_VIDEODRIVER` 也认）
时按该选择运行，只在结果里报告实际驱动，不按 Wayland 强制报错。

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
`--budget-ms` 时只有缺少首帧、Wayland 静默回退 X11 或未能退出实例等硬错误会返回
非零；给了 `--budget-ms <n>` 时，它比对中位 `process -> first frame`（没有进程
入口值的二进制退回 `first frame`），超标就退出码 1 并打印
`bench-startup: budget exceeded`。它不是 ctest 目标：共享机器和 CI 上计时噪声太
大，必然不稳。

## 各阶段含义

| 阶段 | 覆盖什么 |
|---|---|
| `process -> run` | `main()` 顶部到 `App::run()` 入口：参数解析和子进程回收器启动；与首帧一起打日志 |
| `config.load` | 定位并解析 `config.toml`（出错则用默认值） |
| `config.paths` | 规范化为 IPC hello 公布配置路径；在 prewarm 拉起之后、`listen()` 之前执行 |
| `config.lang` | 解析界面语言（macOS 的 `CFLocale`/`CFPreferences`）；在 prewarm 之后、任何渲染之前执行 |
| `config.keys` | 解析 `[keys]` 绑定；在 prewarm 之后、进入事件循环之前执行 |
| `pty` | 单实例探测，以及在 PTY 上拉起 shell |
| `spawn at` | 从 `App::run()` 到调用拉起 shell 的绝对时间 |
| `sdl-init` | `SDL_Init(SDL_INIT_VIDEO \| SDL_INIT_EVENTS)`；macOS 上会建 `NSApplication` 和 Cocoa 视频驱动 |
| `window+gfx` | 隐藏的无边框窗口（只有配置了才置顶）、文本输入、`SDL_CreateRenderer`、vsync、像素密度 |
| `font+atlas` | 打开主字面和当前语言选定的一个 CJK 字面（共享只读映射）、FreeType 初始化、字形图集与渲染器初始化；其余字面、emoji 和 Nerd Font 在首次缺字时加载 |
| `engine` | 网格几何、逻辑呈现尺寸、把 prewarm 的 tab 调到真实网格 |
| `ipc+hotkey` | 平台层、窗口控制器与窗口装饰、全局热键、单实例 socket；托盘不在这个阶段 |
| `tray setup` | `NSStatusItem` 加菜单构建；放在首帧呈现之后（隐藏启动时放在第一个空闲回合） |
| `shell prompt` | prewarmed shell 输出的第一个字节，在应用读到它时打时间戳；提示符在 I/O 泵启动前就被读走时也会记录 |
| `process -> first frame` | `main()` 顶部到一次完成的 `SDL_RenderPresent` |
| `first frame` | `App::run()` 开始到一次完成的 `SDL_RenderPresent`，含等待 shell 提示符的时间 |
| `show -> first frame` | 从最初的 show 请求算起；提示符已经就绪的唤醒场景下就是真实的唤出延迟 |
| `show -> fully visible` | 从 show 请求到登场动画结束 |

阶段时间戳从 `App::run()` 起算；`process -> run` 和 `process -> first frame`
从 `main()` 顶部起算。`config.paths`、`config.lang` 和 `config.keys` 不需要在
拉起 shell 前完成，所以排在 prewarm 的 `newSession()` 之后。

## Linux Wayland 基线

测于 2026-12-20，Ubuntu 26.04.1（内核 7.0）、GNOME Wayland 会话、125% 缩放
（逻辑 1536×960 / 物理 1920×1200）、AMD Radeon 860M、系统 SDL3 3.4.2，CMake
Release preset 构建。

`examples/config.toml` 的 `[font] path` 指向作者的 macOS 字体路径，Linux 上先
复制一份去掉这一行：

```bash
sed '/^path = .*Library\/Fonts/d' examples/config.toml > /tmp/popterm-bench-linux.toml
```

### 启动与唤醒

快速提示符（`--fast-prompt`，shell = `/bin/sh`）各跑 5 次、丢弃 1 次预热的中位数
（每次实际视频驱动都是 `wayland`）：

```bash
tools/bench-startup.sh --config /tmp/popterm-bench-linux.toml --fast-prompt \
    --warmup 1 --runs 5

# 隐藏常驻实例的唤醒与内存采样
./build/popterm_bench_wake --config /tmp/popterm-bench-linux.toml \
    --fast-prompt --warmup 2 --runs 20
```

| 阶段 | 中位 (ms) |
|---|---:|
| `pty` | 4.7 |
| `sdl-init` | 7.2 |
| `window+gfx` | 36.9 |
| `font+atlas` | 1.6 |
| `shell prompt` | 49.9 |
| `process -> first frame` | 58.7 |
| `show -> first frame` | 7.9 |
| `show -> fully visible` | 224.1 |

默认配置（本机 `/bin/zsh`）的中位数是 `process -> first frame` 71.2ms、
`shell prompt` 62.0ms、`show -> first frame` 21.5ms。Linux 冷启动的大头是窗口与
渲染器创建（约 37ms）和 `sdl-init`（约 7ms）；popterm 自身的配置、PTY、字体与
字形图集合计约 7ms，之后首帧还要等 shell 提示符。跳过 libdecor-gtk 后
`sdl-init` 从约 77ms 降到约 7ms，隐藏 RSS 下降约 25MB；兼容边界见
[limitations.md](limitations.md)。

常驻实例的唤醒指标（20 次、丢弃 2 次预热）：

| 唤醒指标 (ms) | 中位 |
|---|---:|
| 命令行客户端端到端（`client --show end-to-end`） | 8.54 |
| 命令行客户端内部 show 到首帧（`client --show internal show->frame`） | 3.38 |
| 命令行客户端处理前开销（`client --show pre-handler overhead`） | 5.02 |
| 原始 IPC 端到端（`raw IPC show end-to-end`） | 4.52 |
| 原始 IPC 内部 show 到首帧（`raw IPC show internal show->frame`） | 3.90 |
| 原始 IPC 处理前开销（`raw IPC show pre-handler overhead`） | 0.39 |
| 原始 IPC 命令应答（`raw IPC show command ack`） | 3.96 |

口径：端到端从 `popterm --show` 客户端 `fork`/`exec` 或原始 IPC 开始，到父进程
读到常驻进程的 `bench: show -> first frame` 日志行；内部阶段从常驻进程收到 show
请求到一次完成的 `SDL_RenderPresent`；处理前开销是两者差值，主要是客户端进程
启动、握手和日志管道延迟。隐藏态事件循环阻塞在描述符等待上，IPC、PTY、热键和
托盘事件就绪立即唤醒，不按定时器轮询。客户端和原始 IPC 的动画 CPU 中位约
7ms（见 [渲染复用与动画 CPU](#渲染复用与动画-cpu)）。

### 常驻内存与回收

内存采样只包含常驻主进程（不含 shell 子进程），单位 MiB。RSS 取
`/proc/<pid>/status` 的 `VmRSS`，PSS、Anonymous 和 Private Dirty 取
`/proc/<pid>/smaps_rollup`：

| 检查点 (MiB) | RSS | PSS | Anonymous | Private Dirty |
|---|---:|---:|---:|---:|
| 隐藏启动（`hidden startup`） | 92.0 | 29.1 | 19.1 | 19.1 |
| show/hide 之后隐藏（`hidden after show/hide`） | 99.9 | 31.9 | 20.9 | 20.9 |
| 设置面板打开（`settings open`） | 110.5 | 38.3 | 25.9 | 25.9 |
| 关闭设置后隐藏（`hidden after settings close`） | 102.0 | 33.6 | 21.7 | 21.7 |
| 三轮设置打开/关闭后隐藏（`hidden after 3 settings cycles`） | 102.2 | 33.8 | 21.9 | 21.9 |
| 隐藏满 2s（`hidden after 2s idle`） | 102.2 | 33.8 | 21.9 | 21.9 |

与 `e150be8` 相比，隐藏启动 RSS 从约 135MiB 降到 92MiB，PSS 从约 44MiB 降到
29MiB；设置面板打开的额外匿名内存从约 24MB 降到 4-5MB。Linux Wayland 的 RSS
包含 Wayland/Mesa 共享库与驱动堆，不能和 macOS 的 `footprint` 绝对值直接比较。

`popterm_bench_wake --heavy-output` 会换用一个只在控制文件出现时向隐藏终端输出
48000 行（约 4.6MB 文本，紧凑行存储下超过 8MB 回滚预算）的基准 shell，采样隐藏期
峰值、输出停止后的回收，以及通过普通 `reload` 清空回滚后的内存。清空回滚后
RSS/Anonymous 回落到接近 show/hide 之后的水平，见
[空闲与关闭路径的内存回收](#空闲与关闭路径的内存回收)。

### 字形图集与常驻内存

终端字形图集按需增长：所有缩放都从 256²（256 KiB）开始，屏幕上的字形放不下时
按 256 → 512 → 1024 → 2048 逐级翻倍，2048² 是上限；到达上限后仍放不下会清空
旧缓存并在原纹理上重排。字形缓存最多 2048 条按 LRU 淘汰，组合簇缓存最多 1024 条
满了整体清空。

旧实现启动时固定预占纹理（1x/1.25x 为 1024²，2x 为 2048²）。新实现默认只占
256 KiB；需要时才增长，2x 下 384 个不同字形增长到 512²（1 MiB）。软件渲染器下
隐藏启动 RSS 因此下降约 4 MiB，Wayland 默认的 OpenGL 渲染器把纹理放在驱动侧，
进程 RSS 基本不变。

### 设置面板字形范围

设置面板的字形集合来自 `src/ui/SettingsGlyphs.cpp`：面板静态文案、`ConfigSchema`
里每个键的中英文标签/提示/枚举标签、平台说明、主题 preset 名称和 slug，以及可
打印 ASCII，共 464 个码点。ImGui 1.93 的动态图集本来就只在字形实际绘制时烘焙，
所以这轮收缩范围后进程内存在测量噪声内（RSS/私有脏页差异不超过 0.2MiB）；它
确认的是全部中英文文案和配置提示都有覆盖，搜索框、字体筛选和字体路径里的任意
中文在显示时从合并的 CJK 字体按需加载，不出现缺字方框。日志里的
`bench: settings-ui init` 约 5.4-5.8ms。

字体文件改为只读映射后，设置面板打开的额外 Anonymous 和 Private Dirty 从约
24MB 降到 4-5MB（RSS 差值约 15MiB，因为映射页仍计入 RSS 但不复制成堆内存）。
字体目录扫描结果按进程缓存，重复打开不再递归遍历字体目录；新装字体要重启
popterm 后才会出现在下拉列表。细节见 [configuration.md](configuration.md) 和
[limitations.md](limitations.md)。

### 空闲与关闭路径的内存回收

关闭设置、清空回滚或隐藏空闲一段时间后，进程释放大容器余量并归还空闲堆页：

- 进入隐藏的下一个隐藏回合先回收一次，隐藏输出等活动停止 250ms 后再回收一次，
  隐藏满 2s 做一次深度回收；实际回收之间至少隔 500ms，show 和首次呈现路径不
  调用。定时是一次性 SDL timer 事件，不引入周期性唤醒。
- Linux/glibc 用 `malloc_trim(0)`，macOS 用 `malloc_zone_pressure_relief`，其他
  平台是安全空实现；只作用于调用进程自身，不触碰 PTY 子进程或 helper。
- 深度回收释放绘制批量缓冲、窗格缓存和字形缓存桶余量，但保留已加载的字形图集
  和字体；仍活着的回滚历史、当前屏幕和已加载图集不会被丢掉，所以隐藏态 RSS
  不会低于存活内容。

### 渲染复用与动画 CPU

首帧完全被背景遮挡或整体不可见时只绘制背景；揭示帧开始复用终端图层的绘制命令，
窗口缩放改变像素比例时按当前比例重新对齐几何，比例不变时直接复用已对齐的数据。
Linux 下（Wayland 与 X11）`scale`/`auto` 居中缩放改由渲染器在固定窗口内缩放
整幅场景，不再逐帧 `SDL_SetWindowSize`：Wayland 合成器无需逐帧重配窗口，Wayland
和 X11 的 Vulkan 也不再逐帧重建 swapchain，动画卡顿和逐轮内存增长随之消失。测法
是 `popterm_bench_wake --fast-prompt --warmup 1 --runs 3`，动画 CPU 取发送 show
前后常驻进程所有线程 `/proc/<pid>/task/*/schedstat` 的运行时间差；220ms 的动画
墙钟不变。当前构建在 Wayland 上默认窗口动画 CPU 中位约 OpenGL 8.0ms、Vulkan
7.3ms；Vulkan 内部 `show -> first frame` 中位约 3.3ms（OpenGL 约 4.0ms；不同
轮次随机器负载在毫秒级浮动）。

## 回滚历史内存与延迟（Linux）

每个窗格的滚动历史按紧凑行存储：一行保存 UTF-8 文本、样式段，以及宽字符和组合
字符的稀疏信息，不再为每个格保存 16 字节的 `Cell`；行尾默认空白裁剪，被淘汰
行的缓冲回到有界缓冲池复用。`popterm_bench_scrollback` 在独立进程里把单窗格
8 MiB 的 `scrollback_bytes` 预算填满，用 `/proc/self/statm` 的 `VmRSS` 差值
（填满后减去引擎初始化后，不含引擎自身）和 glibc `mallinfo2().uordblks` 记账，
并在 plain80 上测延迟：

```bash
./build/popterm_bench_scrollback plain80 120000 --latency
./build/popterm_bench_scrollback plain40 200000
./build/popterm_bench_scrollback plain20 400000
./build/popterm_bench_scrollback color80 120000
./build/popterm_bench_scrollback wide 100000
./build/popterm_bench_scrollback long 60000
```

同一台机器上 8 MiB 预算的对比（喂足行数直到持续淘汰）：

| 工作负载 | 旧存储保留行数 | 紧凑存储保留行数 | 旧存储 RSS 增量 | 紧凑存储 RSS 增量 |
|---|---:|---:|---:|---:|
| plain80 | 6204 | 43690 | 8.0 MiB | 6.8 MiB |
| plain40 | 11781 | 55188 | 15.2 MiB | 6.1 MiB |
| plain20 | 21399 | 63550 | 27.6 MiB | 6.1 MiB |
| color80 | 6204 | 34952 | 8.0 MiB | 7.0 MiB |
| long | 2563 | 26886 | 8.0 MiB | 7.1 MiB |

宽字符工作负载保留 29127 行、RSS 增量 7.2 MiB。紧凑存储按实际内容记账并复用
淘汰缓冲，满载时每窗格额外内存约 6-7 MiB；短行越多，旧存储超出预算越多。
plain80（43690 行、约 3.5MB 文本）延迟：

| 操作 | 平均耗时 |
|---|---:|
| 滚到某个历史位置并物化 24 行视口 | 0.004ms |
| 全文搜索无命中（扫完整段历史） | 8.3ms |
| 复制最老的一屏（1943 字节） | 0.02ms |
| 复制整段历史（3540753 字节） | 12.1ms |

搜索吞吐与旧存储基本持平，复制按文本字节折算约慢四成，换来同样预算下 7 倍的
保留行数和更低的满载内存。图片缓存的固定上限和淘汰规则见
[limitations.md](limitations.md)；普通纯文本会话不创建图片缓冲，常驻内存没有
可见增长。

## Linux 渲染后端对比（OpenGL / Vulkan）

2026-12-20 在同一台 Ubuntu 26.04.1 机器（SDL 3.4.2、Mesa 26.2.4、AMD Radeon
860M、GNOME Wayland 125%）上用 `SDL_RENDER_DRIVER=opengl|vulkan` 和
`SDL_VIDEO_DRIVER=wayland|x11` 对照，并在当前构建上复测了启动与显隐内存：

- 当前构建在 Wayland 复测：`popterm_bench_wake --fast-prompt --warmup 1 --runs 3`
  完整跑通，内部 `show -> first frame` 中位 Vulkan 约 3.3ms、OpenGL 约 4.0ms，
  动画 CPU 中位 Vulkan 约 7.3ms、OpenGL 约 8.0ms；`show -> fully visible` 两者
  都在约 224-230ms（220ms 动画本身）。
- Wayland 隐藏启动 Vulkan 的 RSS 约低 12MB（本机复测 80.5MiB 对 92.4MiB，
  PSS 22.0 对 28.0MiB，Anonymous 11.5 对 19.1MiB），显隐后内存持平（80.5→
  81.4MiB）。早先观察到的逐轮增长来自 Scale 动画逐帧重设 Wayland 窗口尺寸导致
  的 swapchain 重建，已改为渲染器内缩放。
- X11 下 Vulkan 的窗口与 renderer 创建约快 20ms（本机复测 `window+gfx` 中位
  37.5ms 对 60.4ms），`process -> first frame` 也相应更快；Wayland 下没有这层
  收益，创建反而慢约 10ms。
- X11 下 `scale`/`auto` 居中缩放原先同样逐帧 `SDL_SetWindowSize`，Vulkan 的常驻
  内存随每次显隐增长（评估时 `auto` 每轮约 3MiB，`fade` 首轮后持平，关闭 vsync
  也不消失；最小 SDL Vulkan 程序只有首显约 12MiB 的一次性分配）；现在 X11 也改
  由渲染器在固定窗口内缩放，不再逐帧改窗口尺寸。XWayland 探针
  （`SDL_VIDEO_DRIVER=x11`、`auto` 居中、220ms、12 轮 show/hide）修复前 RSS 从
  81.4MiB 涨到 101.2MiB
  （约 +1.5MiB/轮），修复后首显 82.7MiB 后 12 轮持平；`scale` 8 轮从 81.2MiB
  到 82.5MiB 后持平，OpenGL `auto` 101.2MiB 持平，Vulkan `fade` 82.6MiB 持平。
  Xvfb 原生 X11 服务（软件 Vulkan/OpenGL）复测也首显后持平：Vulkan `auto`
  91.1→116.2MiB（10 轮），OpenGL `auto` 111.9→124.7MiB（8 轮）。XWayland 唤醒
  基准 Vulkan 隐藏 81.3→82.6MiB、OpenGL 93.7→101.5MiB，内部 `show -> first
  frame` 均约 11.5ms，动画 CPU Vulkan 约 6.4ms、OpenGL 约 6.7ms；XWayland 只
  用于联合调试，原生 X11 路径以 Xvfb 复测。
- 默认继续用 SDL 的 OpenGL 后端，只在排查时用 `SDL_RENDER_DRIVER=vulkan` 手动
  验证。X11 的逐轮内存增长已解除，但 Wayland Vulkan 仍需关闭 vsync 以避开
  SDL 3.4.2 FIFO 提交屏障在隐藏后快速重显时的 `xdg_wm_base` error 4
  （`wl_surface already has a buffer committed`，原因见
  [limitations.md](limitations.md)）；关闭 vsync 后动画和持续输出期间的重绘都由
  主循环按 16ms 限速（约 60fps），持续输出时 CPU 仍高于 OpenGL（此前测得 17.7%
  对 8.0%），而且现有渲染器自动化测试固定使用 SDL dummy 驱动，不能覆盖 Vulkan
  后端。等 SDL/Mesa 修复 FIFO 提交屏障问题并补上 Vulkan 覆盖后再评估默认后端。
- 兼容性：评估时手动离屏回读与 OpenGL 一致（主窗口逐像素一致；设置窗口圆角
  边缘个别像素有 1 个色阶的抗锯齿差）。现有渲染器自动化测试固定使用 SDL dummy
  驱动，不支持 Vulkan，不能自动复测后端兼容性，见 [limitations.md](limitations.md)。

## macOS 冷启动基线

测于 Darwin 27.2.0 arm64（Apple Silicon）、AppleClang C++23、CMake Release
（`-O3`）、Homebrew 的 SDL3/FreeType、ad-hoc 签名的 `.app`。5 次运行（丢弃 1 次
预热），页面缓存已热，默认 `examples/config.toml`（`zsh`、`prewarm = true`）。
跑与跑之间的波动约 ±2-4ms；字体发现取决于安装的字体，跨机器比较时固定
`[font] path`。

| 阶段 | min (ms) | median (ms) | max (ms) |
|---|---:|---:|---:|
| `process -> run` | 0.1 | 0.1 | 0.2 |
| `config.load` | 0.8 | 0.8 | 0.9 |
| `config.lang` | 2.8 | 2.9 | 3.0 |
| `pty` | 9.6 | 9.6 | 9.7 |
| `sdl-init` | 55.9 | 56.7 | 58.5 |
| `window+gfx` | 19.4 | 19.8 | 20.9 |
| `font+atlas` | 2.1 | 2.1 | 2.3 |
| `ipc+hotkey` | 0.8 | 0.8 | 0.8 |
| `tray setup`（首帧之后） | 8.0 | 8.2 | 8.3 |
| `shell prompt` | 160.2 | 160.9 | 163.3 |
| `process -> first frame` | 164.2 | 165.1 | 167.5 |
| `show -> first frame` | 71.3 | 72.4 | 72.6 |
| `show -> fully visible` | 291.0 | 296.2 | 305.0 |

重新编译后第一次启动要付代码签名和页面缓存的钱（早前一次运行里 `SDL_Init`
单独约 446ms），所以重新构建后用 `--warmup 1` 再测。约 165ms 首帧里有约 161ms
是用户的 zsh、`.zshrc` 和提示符配置；`--fast-prompt`（shell 为 `/bin/sh`）下
首帧中位约 107ms，提示符立刻可用时约 106.8ms 是初始化下限。应用初始化约 94ms：
`SDL_Init` 约 57ms、窗口与渲染器约 20ms、PTY 拉起约 10ms、配置约 4ms、字体
图集约 2ms、引擎和 IPC 约 1ms。

托盘菜单放到首帧之后构建，事件循环的空闲等待改由 IPC、PTY 和平台描述符的事件
驱动（不再有 50ms 周期轮询和等待提示符时的 1ms 忙轮询）；这些改动已包含在上面
的基线里。

## PTY 创建与回收

`popterm_bench_pty` 在没有 SDL 的情况下测量创建和回收路径（先
`cmake --build build --target popterm_bench_pty`，再运行它）。3 次运行、`-O3`、
同一台机器的数字：

| 阶段 | 改动前（`fork`，阻塞） | 改动后（辅助进程 + 回收器） |
|---|---:|---:|
| 创建（均值） | 2.85ms | 4.22ms |
| 有并发分配线程时的创建 | 1.77ms | 3.02ms |
| 关 tab，子进程收到 SIGHUP 退出 | 界面阻塞 10.9ms | 0.02ms |
| 关 tab，子进程忽略 SIGHUP | 界面阻塞 174.4ms | 0.04ms（约 171ms 时在别的线程回收） |

辅助进程让每次创建多花约 1.4ms（多一次 exec），换来多线程进程里不再有 `fork()`，
且关 tab 不阻塞界面；150ms 的 SIGHUP 宽限和 SIGKILL 升级都在回收线程上完成。

## 与其他终端的启动对比

各家报告的数字随硬件和方法差 3-5 倍，只看数量级：

- **Ghostty（macOS）**：社区基准约 45-95ms；使用原生 AppKit + Metal 外壳。
- **Ghostty（Linux，GTK）**：维护者说正常冷启动 300-500ms，几乎全是 GTK 初始化
  （[讨论 #8475](https://github.com/ghostty-org/ghostty/discussions/8475)、
  [单实例文档](https://ghostty.org/docs/help/gtk-single-instance)）。
- **Alacritty / foot / st**：独立对比里 Linux 上大致 50-100ms；Alacritty 通常是
  最快的主流终端。
- **popterm**：macOS arm64、默认 zsh 提示符下进程入口到首帧约 165ms
  （`--fast-prompt` 时约 107ms），其中约 94ms 是应用初始化，含约 76ms 的
  SDL3/Cocoa。常驻热键终端更关心唤醒延迟，到首帧约 12-23ms；`prewarm = true`
  （默认）在启动时就拉起 shell 并保持温热，`prewarm = false` 把这笔开销推到
  第一次唤出。
