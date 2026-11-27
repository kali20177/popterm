# 已知限制与缺口

这份文档列出当前构建没有实现的行为、平台限制，以及在开发环境里没做端到端验证的
路径。命令见 [usage.md](usage.md)，构建见 [building.md](building.md)。

- Wayland 在运行时判断（`SDL_GetCurrentVideoDriver()` 加 `WAYLAND_DISPLAY`）。纯
  Wayland 的 toplevel 会报 `nativePlacement=false`、`layerShell=false`、
  `globalShortcutsPortal=false`、`hotkey=false`；`xdgActivation=true`，因为 SDL3
  的 Wayland 后端用 xdg-activation 实现 `SDL_RaiseWindow`。X11 和 XWayland 报
  `nativePlacement=true`，并尝试 `XGrabKey`。兜底方案见
  [Wayland（Linux）](usage.md#wayland-linux)；layer-shell 和 portal 都还没实现。
- 托盘按构建和平台可选。macOS 始终带 NSStatusItem（bundle 是 `LSUIElement`，
  菜单栏是它唯一的入口）。Linux 上只有 `pkg-config` 找到 `dbus-1` 时才编译
  StatusNotifierItem 后端；libdbus-1 从不是必需依赖。没有它的构建会在第一次要
  图标时记一行日志，并报 `capabilities().tray=false`。GNOME 还需要
  AppIndicator/SNI 扩展才能显示 SNI 图标。
- PTY 通过重新执行自身创建：`posix_spawn(self, "--pty-helper", ...)` 起一个新
  进程，那个进程调用 `setsid()`、打开 slave，然后 `execve()` 成 shell，所以 pid
  始终有效，也不会在多线程进程里 `fork()`。**任何链接了 `Pty` 的可执行文件都必须
  在 `main` 顶部派发 `isPtyHelperInvocation()`/`runPtyHelper()`**（`popterm`、
  `popterm_pty_tests`、`popterm_bench_pty` 都这么做）。`POPTERM_PTY_HELPER_DEPTH`
  递归保护会把漏掉的派发变成一次 spawn 失败，而不是让进程表被递归自执行耗尽。
- 关闭 tab（或最后一个 shell 退出）会关闭 master，并把子进程交给
  `ChildReaper`：立即发 SIGHUP，150ms 宽限后还在就发 SIGKILL，在专用线程里回收。
  所以不会留下僵尸进程，界面也不会卡在回收上。
- 文字按窗口后备存储的密度光栅化（用 `SDL_GetWindowSizeInPixels` /
  `SDL_GetWindowSize` 测得，钳到 1 到 4 倍）：1x 屏用 1x 位图，Retina/HiDPI 用
  2x 位图，但都画进同一套逻辑网格。启动日志会打印测得的比例和最终字面
  （`display: raster density …`、`font: … -> cell …`）。同步路径由
  `popterm_font_tests` 和一次强制密度的渲染覆盖，但没有物理 2x 屏可做目视验收。
- 字体自带粗体字面时用自带的；只有没有粗体的字体（多数 CJK 回退）才做合成加粗。
- shell 退出会收起窗口：窗口隐藏，下次按热键重新拉起一个 shell，所以 `exit`
  或 `q` 退出的行为跟普通终端一样，不会留一个死窗口在屏幕上。开了多个 tab 时
  只关掉那个 tab，最后一个关掉时窗口隐藏。设 `[app] quit_on_shell_exit = true`
  改成退出整个进程（常驻守护进程和热键一起消失）。
- 每个窗格有自己的 shell 和滚动历史预算，所以内存随窗格数增长
  （`scrollback_bytes` 是每个窗格的）；tab 之间各自持有自己的窗格树。
- 窗格分屏只做拆分、焦点移动、关闭、拖分隔线和键盘调整大小。pane zoom、swap、
  把窗格移到别的 tab、duplicate、read-only、profile/自定义启动命令、继承当前
  工作目录、布局跨重启保存、双击分隔线复位 50/50、右键菜单里的分屏项、tab 栏
  分屏按钮都没有做。每个窗格最小 20 列 × 3 行，分不下时按键没有效果。标记条在
  窗格窄于 30 列或高度装不下两条命令时隐藏。Linux 的窗格路径只做了构建和
  headless 测试，没有真机验证。
- 设置面板把一份 CJK 字体（约等于简体常用字范围）合并进 ImGui 图集，以便运行时
  在中英文之间切换。上下文和图集在面板打开时创建、关闭时销毁（包括「取消」、
  Esc、失焦隐藏和程序退出），所以那块约 25MB 的 RGBA8888 图集只在面板显示期间
  驻留。下次打开要重新构建图集；冷启动和终端网格从不承担这份开销。
- 预设名或主题文件变化时，`Config::diff` 会重写 `theme.palette`（只写前 16 个
  颜色），自定义色板本身变了也会写。因为重新加载时从默认预设起步，而自定义主题
  没有预设可以恢复这些颜色，所以换名或换文件时它还会把四个基础颜色一起写出去。
  这样切换预设可以覆盖更早导入的色板，而文件里显式写的 `[colors.*]` 块在加载时
  仍然优先。在设置面板里选预设还会清掉 `theme.file`，免得外部配色在重载后压过
  预设；选「自定义」则同时清掉 `theme.name` 和 `theme.file`，并保留当前颜色。
- Kitty/sixel 图形是有意做的 v1 子集。Kitty：`f=24`/`f=32` 原始负载、`a=t`/`a=T`、
  分块 `m=` 传输、`a=d` 删除。Sixel：`#n;2;r;g;b` 调色板、重复、raster attributes
  和透明背景。PNG（`f=100`）、文件与共享内存传输（`t=f`/`t=t`/`t=s`）、zlib
  （`o=z`）、动画帧、逐 placement id 和 kitty 键盘协议都没实现，每个不支持的特性
  只记一次日志。placement 在解析时锚定到实时屏幕的格子，遇到整屏擦除（CSI 2 J）、
  RIS、切到备用屏幕和网格尺寸变化都会被清掉；它们不跟随滚动历史，视口滚上去时
  隐藏。图片数据上限 8192x8192、总计 64 MiB，placement 上限 256 个（最早的先
  淘汰），渲染器的纹理缓存上限 32 MiB / 64 张。
- 窗口缩放、移动和层级有平台限制。macOS 用一个透明浮层加宽 AppKit 原生的缩放
  带：8pt 的边带、14pt 的角，包含 tab 上方的顶部条。X11/Wayland 用 SDL 的命中
  测试带（5px 边、12px 角，其余正常）。Wayland 不允许应用给 toplevel 定位，所以
  那里禁用 tab 栏拖动，tab 点击保持按下即生效；缩放仍由合成器处理。
  `[tabs] show = false` 会去掉唯一的应用内拖动手柄：macOS 上窗口就没法移动了
  （Linux 的窗口管理器还提供 Super/Alt 拖动）。调整过的尺寸和位置只在本次进程内
  有效；重启回到 `[window]` 的 `width`/`height` 加 `placement`，改 `placement`
  或 `margin` 会立刻重新落位。唤出时，被拖到屏幕外的窗口会被拉回它自己所在的那块
  显示器（从不拉回指针所在的屏幕，所以留在副屏上的窗口不会跑掉）；拖动过程中不
  处理，窗口可以跟着指针离开屏幕，直到收起后再唤出。
- `[window] always_on_top` 默认 `false`：被唤出时窗口到前台，但点了别的应用就会
  落到后面（除非设了 `hide_on_focus_loss`，否则仍然可见）。没有这个键的旧配置
  升级后行为会变；想要过去那种始终置顶，写 `always_on_top = true`。
- 整窗透明走合成器的逐窗口 alpha，文字会跟着背景一起淡。只让背景透明没有实现。
- 动画风格有平台限制。`slide` 的内容偏移和 `wipe` 的裁剪在渲染层完成。`wipe` 把
  窗口清成透明，通过裁剪露出桌面，所以需要透明窗口：macOS 支持，X11 需要合成器，
  Wayland 取决于合成器的 alpha 支持。没有透明时未揭示的那条是黑的，但擦除照常
  播放。`crt` 同样清成透明，所以撑开中的扫描线上下是桌面，不支持透明时是黑色；
  它既不依赖窗口 alpha，也不依赖窗口定位。`auto` 对边缘落点仍然移动窗口，但
  AppKit 会把部分越界的窗口拉回屏幕内，所以 macOS 上这套动作看起来就是淡入；
  这是既有行为，不是新增的降级。Wayland 根本不能给 toplevel 定位，所以 `auto`
  的边缘移动在那里也不动。`fade`、`scale`、`slide` 都会改变窗口透明度，需要逐
  窗口 alpha；合成器不提供 `wp_alpha_modifier_v1` 时，淡入退化成用主题背景色
  盖住内容，窗口矩形直接整块出现，桌面透不出来。GNOME/Mutter 是否提供
  `wp_alpha_modifier_v1` 没有保证。启动日志会记下当前风格和两项能力；设置面板
  不显示平台警告，降级路径也不算错误。
- `prewarm = true`（默认）时，shell 在 SDL 初始化之前就被拉起，而唤出请求会等它
  第一次输出（最多 1.2 秒），这样 prompt 框架加载期间不会先弹出一个空矩形。热启动
  下窗口加 prompt 约 250ms。`animation = "crt"` 是唯一的例外：它立刻出现，因为
  那张假画面正是用来盖住这段等待的；动画结束时 shell 还没出声，窗口就停在空的
  终端背景上。
- 静止的窗口按 1:1 渲染：没有动画在跑时，SDL 逻辑尺寸与窗口尺寸保持一致。任何不
  一致都会让 SDL 重新缩放整帧，每个字形都被重采样，看起来发虚。
- `SDL_SetWindowOpacity` 的语义随合成器变化；要完全不透明就保持
  `opacity = 1.0`。
- macOS 的 `[input] mac_option_as_meta` 只在 macOS 生效：Linux 会解析、校验并
  原样写回，但运行时忽略，设置面板也不显示这一行。默认 `false` 时
  `Option+字母` 走键盘布局合成（`Option+B` = `∫`），打开 Meta 后改发 ESC
  前缀，组合字符随之失去，两者不能同时要。默认窗格焦点下，`Option+←/→` 在两种
  取值下都发 `ESC b`/`ESC f`；`Option+Shift+方向键` 仍编码成带修饰的方向键，
  继续用于调整窗格大小。macOS 自带的 zsh 5.9 和 bash 3.2 默认不认
  `CSI 1;3D` / `CSI 1;5D`，所以那里 `Ctrl+←/→` 不会按词移动，按词移动只有
  `ESC b`/`ESC f` 能用。
- `modifyOtherKeys` 和 kitty 键盘协议都没有实现，`Ctrl+Shift+字母` 仍退化成
  `Ctrl+字母`。`Ctrl+I`/`Ctrl+J`/`Ctrl+M` 现在分别等价于 Tab、LF、回车，
  `Ctrl+Enter` 等价于回车；它们和传统终端一致，但不再能和这些键本身区分。
- 本批没有实现：`Shift+方向键`/`Shift+Home`/`Shift+End` 的终端键盘选择、
  `Cmd+±`/`Cmd+0` 字号缩放、`Cmd+1..9`/`Ctrl+1..9` 按序号切 tab、
  `Option+click` 移动 shell 光标、Linux 中键粘贴和 `Shift+Insert` 粘贴、选中
  即复制、`Option+Shift+方向键` 让给 shell（现在仍用于调整窗格大小）。
- 键盘输入通过 libvterm 的编码单测验证；端到端注入按键需要一个带辅助功能权限的
  GUI 会话。`OptionKeyMode` 的三种策略也有单测覆盖，但设置面板切换
  `mac_option_as_meta` 后 SDL 的 `SDL_HINT_MAC_OPTION_AS_ALT` 是否立即停止
  合成字符，还没在 macOS 真机确认；未确认前按“可能要重启常驻实例”处理。
- 滚动历史视口、选择和复制粘贴由 `popterm_term_tests` 覆盖（`scrollback_bytes`
  的字节记账、软换行拼接、宽字符保持、粘性滚动、备用屏幕）。
- 滚动条由 `popterm_scrollbar_tests` 覆盖（滑块比例与 16px 下限、到底为偏移 0 /
  顶部为最早、轨道点击与反向映射、零历史和退化轨道），`popterm_input_tests`
  覆盖拖动归属、悬停、在条外松手被吞掉、以及不把事件转发给开了鼠标上报的应用。
- 终端内搜索实现在 `ScreenView::search()`/`revealRow()`，由
  `popterm_term_tests` 覆盖：ASCII 字母忽略大小写，其他码点精确比较，匹配永不
  跨行（含软换行），宽字符的右半边跳过，结果上限 10,000 条。搜索框打开时查询为
  空（不恢复上次的查询），只接收 SDL 提交后的文本输入（输入法预编辑不会在栏里
  预览），点在面板外会先关掉它再让点击落到网格上。
- 字体回退与彩色 emoji 由 `popterm_font_tests` 覆盖。回退链是平台默认（macOS 上
  Hiragino/Arial Unicode/Apple Color Emoji，Linux 上 Noto CJK/Noto Color
  Emoji）；`FontSpec::fallbackPaths` 是扩展点，但没有配置键暴露它。
- 字素簇按**每格**整形：libvterm 把基字符和它的组合标记（以及 ZWJ）合并进一个
  `VTermScreenCell`，引擎通过 `ScreenView::cellCluster()` 暴露这串序列，构建里
  有 HarfBuzz 就用它整形，否则用 FreeType 分层叠标记。覆盖范围：
  `popterm_term_tests`（实时格、宽基字符、ZWJ、feed/resize/scroll/备用屏幕时的
  缓存失效、滚动历史存活、复制保真）、`popterm_shaping_tests`（缓存键互异、字形
  索引光栅化、整形与分层两条路径）、`popterm_painter_tests`（截断不会把基字符和
  标记拆开）。仍然缺：run 级整形（阿拉伯/印度语系跨格连写）、bidi 重排、跨格
  ZWJ emoji 连字。libvterm 在第一个非组合码点处结束一个字素簇，所以 `👩‍💻`
  占两个宽格，每格各自整形；彩色 ZWJ 序列因此取决于字体是否提供格内那个序列。
  搜索仍然只匹配基字符。
- 输入法路径（预编辑浮层、候选窗定位、随焦点启停）已实现，预编辑浮层在渲染出的
  帧上验证过，但这个环境里没有跑通真实输入法会话（需要输入源和 GUI 自动化）。
- 上下文菜单由应用自己绘制和命中测试；复制/粘贴动作与键盘路径共用
  （`copySelection` / `pasteClipboard`），但鼠标点击在这个环境里没有做端到端
  注入。
- 窗口圆角与投影仅 macOS 支持（`NSWindow` 图层）；Linux 上两者归合成器管，
  `corner_radius` 和 `shadow` 被忽略。
- 快捷键的解析和匹配由 `popterm_hotkey_tests` 覆盖；从系统按键事件到动作的端到端
  路径仍需要 GUI 注入。
- Nerd Font 图标来自用户和系统字体目录里自动发现的 `*NerdFont*Mono*Regular*`
  文件；仍然没有按家族名查找，装在非标准位置的字体需要 `[font] path`。设置面板
  的字体下拉框扫描同样的标准目录（加上 Linux 常见的字体根），每个家族一行：
  扩展名和 `Regular`/`Bold`/`Italic` 后缀会被去掉，保存的是常规字面（光栅化器
  自己会加载同族样式）。这些目录之外的路径会作为自定义行保留可选。用
  JetBrainsMono NFM 和 CaskaydiaMono NFM 验证过（Powerline 拼接、devicons、
  Font Awesome、plane-15 Material Design 图标，以及混合 CJK）。
- 设置面板提供中文和英文，可以拖标题栏、可以缩放，每次提交的改动立即生效并写盘
  （没有应用/取消这一步）；「关闭」或 Esc 收起它。快捷键行捕获下一个组合（Esc
  取消捕获，「清除」关闭绑定）；组合的格式化和解析往返由 `popterm_hotkey_tests`
  覆盖。`Cmd/Ctrl+,` 这类带修饰键的组合没法用合成按键事件验证（macOS 给注入
  事件报的修饰位是 0）；菜单项和 `popterm --settings` 做过端到端验证，关闭面板
  后的实时字体文件选择、字号生效和终端打字也验证过。
- ImGui 只用于设置浮层；终端网格从不经过它（见设计红线）。
- PTY 自己拥有 `TERM`（`xterm-256color`）、`COLORTERM` 和 `TERM_PROGRAM`
  （`popterm`），启动者的取值被忽略，所以从 `TERM=dumb` 或 tmux/screen 里启动
  popterm 不会改变子 shell 的提示符或颜色行为。
