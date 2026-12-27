# 已知限制与缺口

这份文档列出当前构建没有实现的行为、平台限制，以及在开发环境里没做端到端验证的
路径。命令见 [usage.md](usage.md)，构建见 [building.md](building.md)。

- Wayland 在运行时判断（`SDL_GetCurrentVideoDriver()` 加 `WAYLAND_DISPLAY`）。纯
  Wayland 的 toplevel 会报 `nativePlacement=false`、`layerShell=false`；
  `xdgActivation` 只有在 Wayland 会话、构建链接了 `wayland-client`、且合成器
  实际提供并绑定 `xdg_activation_v1` 全局对象时才为 `true`，缺少链接库或协议时
  为 `false`。该能力只说明 token 激活路径可用；没有 token 的路径（托盘、无 token
  IPC、关闭设置窗回到弹窗）仍只调用 `SDL_RaiseWindow` 并记一条尽力而为的日志，
  Wayland 下返回成功不代表合成器一定给焦点。Linux 的 `activateApp` 能力位为
  `false`（没有单独实现，macOS 为 `true`）。构建时找到 `dbus-1` 时还会报
  `hotkey=true`、`globalShortcutsPortal=true`，热键走
  `org.freedesktop.portal.GlobalShortcuts`：首次绑定时由桌面确认（GNOME 50
  会弹出确认框），失败、用户取消或会话总线断开后会按有界退避自动重试，重试用尽
  后需要 `popterm --reload` 才会再试；GNOME 50.1 已验证，其他桌面尚未逐一验证；
  没有 `dbus-1` 时两者为 `false`，退回桌面快捷键加 IPC。portal 按应用 ID 保存
  绑定，构建或安装时缺少 `popterm.desktop` 时应用 ID 可能退回启动它的终端，首次
  确认框可能按那个终端归类，通知和图标也可能无法按 `popterm` 找到桌面条目。
  构建时找到 `wayland-client` 时还会报
  `compositorMove=true`，用合成器的 `xdg_toplevel.move` 拖动窗口。Wayland 没有
  标准的工作区协议，SDL 的 `SDL_GetDisplayUsableBounds` 在纯 Wayland 下退化为整块
  显示器边界，面板、任务栏/Dock 占用的区域不会从可用区里扣掉；popterm 按窗口
  实际所在的输出选择显示器边界（不依赖鼠标位置或旧的窗口矩形），缩放、窗口尺寸
  约束和设置窗口上限都按这块边界计算。显示器切换、输出拔掉或可用区域变化时，
  即使缩放比例没变也会刷新这些边界、缩放目标和夹取范围；SDL 缓存的是已经不存在
  的输出时改用主屏或仍存在的显示器，不退回固定的 1920×1080 尺寸。应用身份显式
  声明为 `popterm`（SDL 应用元数据里的名称、版本和 app ID，与 `popterm.desktop`
  和 GlobalShortcuts portal 登记一致）；窗口图标是尽力而为：Wayland 需要合成器
  支持 `xdg_toplevel_icon_v1`，GNOME 50.1 没有该协议，所以不会显示窗口图标，找
  不到 PNG 资产时同样跳过并继续。X11 和 XWayland 报
  `nativePlacement=true`，并尝试 `XGrabKey`；XWayland 下 `XGrabKey` 只在某个
  X11/XWayland 窗口持有键盘焦点时可靠，焦点在原生 Wayland 窗口上时抓不到按键，
  建议优先使用 GlobalShortcuts portal 或桌面快捷键加 IPC。兜底方案见
  [Wayland（Linux）](usage.md#wayland-linux)；layer-shell 还没实现。
- 纯 Wayland 的主选区依赖合成器宣告 `zwp_primary_selection_device_manager_v1`。
  协议缺失时 SDL 自己的主选区接口只把文本保存在进程内并仍返回成功，所以 popterm
  改为直接让主选区读写回退到普通剪贴板（中键粘贴、`[term] copy_on_select` 和
  OSC 52 的 `p`/`q` 共用这条路径），不会把进程内副本当成系统主选区。X11/XWayland
  始终有主选区；macOS 没有主选区，主选区目标直接映射到普通剪贴板。
- Linux Wayland 启动会跳过 libdecor 的 GTK 装饰插件。实测本机 SDL 3.4.2 上，
  即使按文档在 `SDL_Init` 前设置 `SDL_HINT_VIDEO_WAYLAND_ALLOW_LIBDECOR` 和
  `SDL_HINT_VIDEO_WAYLAND_PREFER_LIBDECOR`，`SDL_Init` 仍会加载 `libdecor-gtk`
  及其拉起的 GTK/cairo/pango 依赖栈，拖慢启动并增加常驻内存（数值见
  [performance.md](performance.md)）；popterm 的窗口本身是无边框的，不需要这些装饰。现在的做法是在 Linux 的 `SDL_Init` 调用
  期间把 `LIBDECOR_PLUGIN_DIR` 临时指向 `/dev/null`，让 libdecor 找不到插件并走
  无装饰回退，同时在这段时间捕获 stderr、丢掉 libdecor 因此打印的
  `No plugins found, falling back on no decorations` 和
  `Couldn't open plugin directory:` 两行，其他诊断照常输出。`SDL_Init` 返回后立即
  恢复原来的环境变量值和 stderr，同一个作用域内不会拉起 shell（预热 shell 在
  `SDL_Init` 前，其他 tab 在之后），所以子 shell 看不到这个临时值。兼容边界：
  该做法依赖 SDL 在 `SDL_Init` 内完成 libdecor 插件探测、libdecor 遵守
  `LIBDECOR_PLUGIN_DIR` 且上述提示文本不变；本机验证组合是 SDL 3.4.2 +
  libdecor 0.2.5（Ubuntu 26.04.1 系统包）。升级 SDL 或 libdecor 后要检查启动
  日志和 `/proc/<pid>/maps` 是否仍无 `libdecor-gtk`/GTK 映射，并注意 stderr 是否
  出现新的插件提示；如果 SDL 修复了官方 hints 或把探测推迟到第一次建窗，需要改用
  官方 hint，或把隔离范围移到对应调用并重新确认子进程环境。`POPTERM_XWAYLAND=1`
  选 X11 驱动时不涉及 libdecor，这个隔离只是短暂设置后恢复，无副作用。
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
  2x 位图，但都画进同一套逻辑网格。分数缩放会让这个比值随窗口整数尺寸抖动
  （125% 下 898×584 点是 1.250557，900×600 点是 1.25），所以和当前密度相差
  不到 0.02 时按同一块屏处理，不重建字体图集；真正的缩放变化才重建。设置面板的
  ImGui 字体密度也用同一容差稳定在显示缩放上，拖动或缩放设置窗口时不会因为原始
  比值的小数变化反复重烘字体图集；设置渲染器仍按实测比值缩放几何和吸附字形顶点，
  并且只吸附文字顶点，不改动 ImGui 画出的线、圆角和实心形状。终端网格在分数缩放
  下按当前渲染目标“逻辑坐标到后备像素”的实际比例吸附：格子边界按同一个列/行
  索引取整，相邻格共享边界，不留缝也不重叠；背景、选区、搜索高亮、下划线、预输入
  和光标都跟随这条边界；字形按左上角吸附、宽高取整到物理像素，裁剪时仍按原纹理
  比例截取 UV。1x 和整 2x 屏的像素坐标保持不变。启动日志会打印显示缩放、实测
  比值和最终字面（`display: raster density …`、`font: … -> cell …`）。这条路径
  由 `popterm_font_tests`、`popterm_pixel_density_tests`、`popterm_painter_tests`、
  `popterm_render_animation_tests`（SDL dummy 渲染器 125% 网格回读）和一次强制
  密度的渲染覆盖；终端网格之外的覆盖层（标签栏、菜单、搜索栏、分隔条和图片）仍按
  逻辑坐标绘制，不做物理像素吸附。没有物理 150%/200% 屏做目视验收。
- 字体自带粗体字面时用自带的；只有没有粗体的字体（多数 CJK 回退）才做合成加粗。
- shell 退出会收起窗口：窗口隐藏，下次按热键重新拉起一个 shell，所以 `exit`
  或 `q` 退出的行为跟普通终端一样，不会留一个死窗口在屏幕上。开了多个 tab 时
  只关掉那个 tab，最后一个关掉时窗口隐藏。设 `[app] quit_on_shell_exit = true`
  改成退出整个进程（常驻守护进程和热键一起消失）。
- 每个窗格有自己的 shell 和滚动历史预算，所以内存随窗格数增长
  （`scrollback_bytes` 是每个窗格的）；tab 之间各自持有自己的窗格树。
- 窗格分屏只做拆分、焦点移动、关闭、拖分隔线、键盘调整大小和每个 tab 一个
  放大窗格（`Alt+Shift+Z`，再按一次恢复）。窗格交换、把窗格移到别的 tab、
  duplicate、read-only、布局跨重启保存、双击分隔线复位 50/50、会话恢复和
  多窗口都没有做。每个窗格最小 20 列 × 3 行，分不下时按键没有效果；单窗格
  tab 不放大。标记条在窗格窄于 30 列或高度装不下两条命令时隐藏。设置面板的
  Shell 集成一键安装只支持 bash、zsh、fish；`sh`/`dash` 没有可移植的命令钩子，
  其他 shell 需要手动接入能发 OSC 133 的第三方集成；zsh 的 `ZDOTDIR` 是相对
  路径时也无法自动安装（相对路径按 shell 自己的当前目录解析）。Linux 的窗格
  路径只做了构建和 headless 测试，没有真机验证。
- 设置面板把平台 CJK 回退字体合并进 ImGui 字体；字形范围只覆盖当前面板文案、
  配置标签/提示/枚举值和平台说明实际使用的中英文，来源见 `src/ui/SettingsGlyphs.cpp`，
  不按简体常用汉字全集预加载。ImGui 1.93 的图集按需加载：界面只烘焙实际画出的
  字形，搜索框、字体筛选和字体路径状态里的任意中文在显示时从合并的 CJK 字体
  加载，不会显示成缺字方框；找不到 CJK 字体时中文文案会缺字并记一条警告。设置
  窗口、上下文和图集在面板打开时创建、关闭时销毁（完成、右上角的 ×、Esc、系统
  关闭按钮、失焦隐藏和程序退出），所以图集只在面板显示期间驻留。字体文件在面板
  打开期间以只读映射交给图集，不再整份复制进堆，内存见 [performance.md](performance.md)。
  下次打开要重新映射并构建图集；冷启动和终端网格从不承担这份开销。字体下拉框的
  目录扫描结果按进程缓存，新装的字体要重启 popterm 后才会出现，配置里显式写的
  `[font] path` / `[ui_font] path` 不受影响。
- 空闲内存回收只把当前进程里已经不用的大容器容量和空闲堆页归还系统，不会丢掉
  仍活着的回滚历史、当前屏幕或已加载的字形图集；因此隐藏态 RSS 不会降到低于
  存活内容，大量输出后仍保留的回滚要清空（或配置把 `scrollback_bytes` 调小）才会
  回落。只有 Linux/glibc 用 `malloc_trim`，macOS 用 `malloc_zone_pressure_relief`，
  其他平台（例如 musl）是安全空实现。回收只影响 popterm 常驻主进程，不回收 PTY
  子进程；为了不在窗口反复显示/隐藏时抖动，500ms 内的多次回收请求会合并。
- 预设名或主题文件变化时，`Config::diff` 会重写 `theme.palette`（只写前 16 个
  颜色），自定义色板本身变了也会写。因为重新加载时从默认预设起步，而自定义主题
  没有预设可以恢复这些颜色，所以换名或换文件时它还会把四个基础颜色一起写出去。
  这样切换预设可以覆盖更早导入的色板，而文件里显式写的 `[colors.*]` 块在加载时
  仍然优先。在设置面板里选预设还会清掉 `theme.file`，免得外部配色在重载后压过
  预设；选「自定义」则同时清掉 `theme.name` 和 `theme.file`，并保留当前颜色。
- Kitty/sixel 图形是有意做的 v1 子集。Kitty：`f=24`/`f=32` 原始负载、`a=t`/`a=T`、
  分块 `m=` 传输、`a=d` 删除。Sixel：`#n;2;r;g;b` 调色板、重复、raster attributes
  和透明背景。PNG（`f=100`）、文件与共享内存传输（`t=f`/`t=t`/`t=s`）、zlib
  （`o=z`）、动画帧和逐 placement id 都没实现，每个不支持的特性只记一次日志；
  kitty 键盘协议只实现了 flag 1，见下面的键盘协议限制。placement 在解析时锚定
  到实时屏幕的格子，遇到整屏擦除（CSI 2 J）、RIS、切到备用屏幕和网格尺寸变化
  都会被清掉；它们不跟随滚动历史，视口滚上去时隐藏。整屏擦除、RIS、备用屏幕
  切换、网格尺寸变化、清空滚动历史和回滚淘汰掉行时，没有 placement 引用的图片
  会立即释放；切走标签、关闭窗格或标签时，该窗格/标签的图片和对应渲染纹理一起
  释放。placement 上限 256 个（最早的先淘汰）。
- 图片在解码和存入前按目标显示尺寸缩小。kitty 的目标尺寸是 `c=`/`r=` 指定的
  格子数乘以当前字体格子像素（没有指定时按源像素尺寸），sixel 按 raster 属性
  与绘制范围算出的源尺寸；长边超过 1536 像素时再等比缩到 1536，解码器直接按
  缩小后的尺寸采样，不会先把整张源图展开。源图本身的上限是长边 8192 像素、
  解码后 32 MiB，超过的负载直接拒绝。解码后的图片每窗格最多 12 MiB / 64 张，
  所有窗格合计最多 24 MiB / 128 张；超出任一上限时淘汰最久未使用的图片并移除
  它的 placement，而不是拒绝新图。渲染纹理缓存每窗格最多 12 MiB / 8 张、全局
  24 MiB / 16 张，同样按最久未绘制淘汰，并只保留当前可见窗格的纹理。没有图片的
  纯文本会话不创建图片缓冲，也不占用这份预算。
- 动态颜色 OSC 4（调色板）和 OSC 10/11/12（前景、背景、光标）没有实现：
  程序不能覆盖运行时调色板，也拿不到这些颜色的查询结果。主题仍是暗色时影响
  有限，TUI 程序会退回自己的默认值。
- 窗口缩放、移动和层级有平台限制。macOS 用一个透明浮层加宽 AppKit 原生的缩放
  带：8pt 的边带、14pt 的角，包含 tab 上方的顶部条。X11/Wayland 用 SDL 的命中
  测试带（5px 边、12px 角，其余正常）。Wayland 不允许应用给 toplevel 定位，所以
  移动交给合成器的 `xdg_toplevel.move`：tab 条和设置窗口标题区按下后先留在应用
  里，超过 4pt 阈值再请求移动，因此 tab、关闭叉、加号、齿轮的点击在松开时生效，
  双击空白区仍能缩放。这需要构建时 `pkg-config` 找到 `wayland-client`；没找到的
  构建禁用拖动，点击保持按下即生效，设置标题区也不会退回每帧调用无效的 SDL 定位。
  拖动辅助对象在启动时没有 seat 也会保留并继续监听 registry，之后 seat 和指针能力
  出现就能拖动；seat 被移除或重建后能力会实时更新，不会一直沿用启动时的缓存。
  合成器接手拖动后 popterm 立即清掉旧的拖动占用状态，tab 悬停、关闭叉和提示不用
  再点一下就能恢复；那次拖动对应的松开仍被 tab 条吞掉。纯 Wayland 创建设置窗口
  时也跳过会被拒绝的 SDL 定位，只由合成器按弹窗子窗口摆放。
  X11/macOS 的设置标题区保持应用内拖动。只在 GNOME 50.1 的隔离 headless Wayland
  会话里做过端到端验证，Sway 等其他合成器没有验证；缩放仍由合成器处理。
  `[tabs] show = false` 会同时去掉应用内拖动手柄和设置面板齿轮：macOS 上窗口就
  没法移动了（Linux 的窗口管理器还提供 Super/Alt 拖动），设置仍可从
  `Cmd/Ctrl+,`、终端右键菜单、`popterm --settings` 或托盘菜单打开。调整过的尺寸
  和位置只在本次进程内有效；重启回到 `[window]` 的 `width`/`height` 加
  `placement`。设置面板里改 `width`/`height` 也只在下次启动创建窗口时生效，面板
  标签和提示都标成「下次启动生效」，不会调整当前窗口；当前尺寸可拖动窗口边缘修改。
  改 `placement` 或 `margin` 在能自行摆放窗口的平台会立刻重新落位，纯 Wayland 下
  `margin` 不生效，`placement` 只保留滑入动画方向的选择。纯 Wayland 下设置面板把
  `always_on_top` 禁用并说明原因，`placement` 保留并标注只影响动画方向。唤出时，
  被拖到屏幕外的窗口会被拉回它自己所在的那块显示器（从不拉回指针所在的屏幕，所以
  留在副屏上的窗口不会跑掉）；拖动过程中不处理，窗口可以跟着指针离开屏幕，直到
  收起后再唤出。
- `[window] always_on_top` 默认 `false`：被唤出时窗口到前台，但点了别的应用就会
  落到后面（除非设了 `hide_on_focus_loss`，否则仍然可见）。没有这个键的旧配置
  升级后行为会变；想要过去那种始终置顶，写 `always_on_top = true`。纯 Wayland
  的 xdg-shell 没有置顶请求，这个键在纯 Wayland 下被忽略，popterm 也不会调用
  SDL 的置顶接口假装成功；X11、XWayland 和 macOS 照常生效。
- Linux 的 SDL 渲染器默认仍是 OpenGL，本轮没有把 Vulkan 设为默认。评估时在 SDL
  3.4.2、Mesa 26.2.4、AMD Radeon 860M、GNOME Wayland 125% 下用离屏回读对比
  OpenGL：主窗口的文字、CJK、emoji、组合字素、光标、选区、搜索高亮、链接、图片、
  分隔条、标签栏、菜单、标记条与提示、整窗透明度与圆角遮罩以及分数缩放下的格线/
  字形吸附都能正确绘制，设置窗口除圆角边缘个别像素有 1 个色阶的抗锯齿差外一致。
  这是评估时的手动对比；仓库里的渲染器自动化测试固定使用 SDL dummy 驱动（不支持
  Vulkan），不能覆盖 Vulkan 后端。Linux 上 `scale` 和 `auto` 居中缩放已统一改为
  在固定尺寸窗口内由渲染器缩放场景，不再逐帧调用 `SDL_SetWindowSize`：Wayland
  不必让合成器逐帧重配窗口，Wayland 和 X11 的 Vulkan 也不再逐帧重建 swapchain。
  XWayland 探针与 Xvfb 上显隐多轮后内存都已持平，X11 不再是默认后端的阻塞；此前
  X11 Vulkan 的显隐后逐轮增长来自逐帧窗口尺寸变化。Wayland Vulkan 仍需
  关闭 vsync 以避开 SDL 3.4.2 的 FIFO 提交屏障在隐藏后快速重显时触发的
  `xdg_wm_base` error 4（`wl_surface already has a buffer committed`），关闭
  vsync 后动画和持续输出期间的重绘都由主循环按 16ms 限速（约 60fps），持续输出
  时 CPU 仍高于 OpenGL。当前构建的动画和唤醒基准可以完整跑通，但仍建议只在排查
  时用 `SDL_RENDER_DRIVER=vulkan` 手动验证；等 SDL/Mesa 修复 FIFO 问题并补上
  Vulkan 自动化覆盖后再评估默认后端。具体数字见 [performance.md](performance.md)。
- 整窗透明优先走合成器的逐窗口 alpha（`SDL_SetWindowOpacity`），文字会跟着背景
  一起淡。合成器没有逐窗口 alpha 协议（GNOME 50.1 Wayland 没有
  `wp_alpha_modifier_v1`）时，渲染器在已经透明的窗口缓冲上把整帧的 RGB 和 alpha
  都乘上 `opacity`；这要求合成器能合成透明窗口，SDL 软件渲染器不支持自定义混合
  模式时仍不生效。只让背景透明没有实现。配置里的 `opacity` 每帧只应用一次，
  `crt` 的占位层不会预先乘上它再被逐窗口 alpha 或整帧混合乘第二遍。设置面板在
  合成器没有逐窗口 alpha 且当前渲染器不支持自定义混合（例如软件渲染器）时禁用
  `opacity` 和 `corner_radius`，并提示原因。
- 动画风格有平台限制。`slide` 的内容偏移和 `wipe` 的裁剪在渲染层完成；`slide`
  的偏移和视口按逻辑窗口坐标计算，分数缩放不改变速度和位移。Wayland 和 X11 下
  `scale` 与 `auto` 居中缩放也不逐帧改变 toplevel 尺寸：窗口保持目标大小，渲染器
  在窗口内围绕中心缩放整幅场景，四周是透明区域（合成器不支持透明时是黑色）。
  X11 下 `auto` 的边缘落点仍保持目标尺寸，只逐帧移动窗口位置。固定窗口里的缩放
  不能超过 100%，所以 `ease = "outback"` 不做过冲回弹，而是把接近 100% 的单调段
  铺满整个时长（macOS 仍按窗口尺寸缩放，保留原有回弹）。`wipe` 把窗口清成透明，
  通过裁剪露出桌面，裁剪覆盖整幅场景与所有覆盖层，所以需要透明窗口：macOS 支持，
  X11 需要合成器，Wayland 取决于合成器的 alpha 支持。没有透明时未揭示的那条是
  黑的，但擦除照常播放。
  `crt` 同样清成透明，占位画面和真实终端
  只在中央扫描线带内绘制，所以撑开中的扫描线上下是桌面，不支持透明时是黑色；
  它既不依赖窗口 alpha，也不依赖窗口定位。`auto` 对边缘落点仍然移动窗口，但
  AppKit 会把部分越界的窗口拉回屏幕内，所以 macOS 上这套动作看起来就是淡入；
  这是既有行为，不是新增的降级。Wayland 根本不能给 toplevel 定位，所以 `auto`
  的边缘移动在那里也不动。`fade`、`scale`、`slide` 都会改变窗口透明度，需要逐
  窗口 alpha；合成器不提供 `wp_alpha_modifier_v1` 时，淡入退化成用主题背景色
  盖住内容，窗口矩形直接整块出现，桌面透不出来。GNOME/Mutter 是否提供
  `wp_alpha_modifier_v1` 没有保证。启动日志会记下当前风格和两项能力；设置面板
  会禁用或标注当前平台无效的窗口设置，降级路径也不算错误。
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
- kitty 键盘协议只实现 flag 1（区分转义码），modifyOtherKeys 只实现第 2 级。
  flag 2/4/8/16（按键释放事件、交替键码、关联文本）没有实现，查询只回 1；
  modifyOtherKeys 第 1 级和第 3 级不支持。`Shift+Enter` 单靠 kitty flag 1 仍
  分不开，需要程序改用 modifyOtherKeys 第 2 级；纯 Shift 的可打印键仍走
  文本输入，不编成 `CSI 27`。RIS 不清 kitty 栈和
  modifyOtherKeys 级别：程序在主屏幕开启协议后异常退出且没有弹栈时，后续输入
  会保持协议编码，直到切到备用屏幕再回来或关闭 tab。没有程序请求协议时，
  `Ctrl+I`/`Ctrl+J`/`Ctrl+M` 仍分别等价于 Tab、LF、回车，`Ctrl+Enter` 等价于
  回车；这是传统终端的兼容行为，不是缺陷。
- 终端键盘选择只支持纯 `Shift+方向键`、`Shift+Home`、`Shift+End`；带
  Cmd/Super、Alt 或 Ctrl 的组合不进入选择。`Ctrl+Shift+方向键` 不选择：上下
  默认是 `scroll_up`/`scroll_down`，左右按终端编码发给 shell；
  `Ctrl+Shift+Home`/`Ctrl+Shift+End` 也默认是滚动绑定。键盘选择不会自动滚动
  视口，扩展到视口外的部分要用滚动键查看。鼠标拖出网格时每 50ms 自动滚动
  一行；备用屏幕没有回滚历史，所以不滚动。
- 字号缩放是进程内状态，不写配置，范围 6–72；到边界后按键无效，窗口装不下
  20 列 × 3 行时拒绝。缩放期间设置面板仍显示配置里的 `[font] size`，因为它
  编辑的是配置文件；在面板里提交字号会清掉缩放覆盖。缩放会清掉选区、右键菜单
  和悬停链接，重启后回到配置字号。
- 按序号切 tab、中键关闭 tab、`Cmd/Ctrl+拖动` 排序、选中即复制、中键粘贴和
  `Shift+Insert` 都是固定行为，不占新的 `[keys]` 配置键。
- OSC 52 默认 `write`：程序可以写系统剪贴板，但读剪贴板要显式改成
  `read-write`。这是有意的隐私取舍：默认允许远程复制，同时不让任何输出
  OSC 52 查询的程序读走本机剪贴板；不受信任的会话应设 `off`。单次传输上限
  1 MiB，超出丢弃；内容不写日志。
- OSC 8 链接按“光标区间”记录：打开时记下起点，空 URI 关闭时记下终点，区间
  内的格子都属于这条链接。区间里的文字被部分擦除或覆盖时，链接不会逐格收缩；
  整屏擦除和备用屏幕切换会丢掉实时网格里无法安全映射的区间，历史里的区间保留
  到被淘汰，RIS 清空全部链接。链接最多 4096 条、单条 URI 最多 2048 字节；
  悬停只给指针所在的那一行画下划线，链接的 `id` 参数不暴露。只有 http、
  https、ftp、file 和裸 `www.` 会交给系统打开，其他协议按普通文本处理。
- 响铃的提醒是弹窗四边一条约 1.8 秒、逐渐淡出的主题光标色边框，由 popterm 自己
  绘制，不依赖任务栏或标题栏闪烁；同时调用 `SDL_FlashWindow` 作为补充，纯 Wayland
  上后者可能被合成器忽略。`[term] bell = "visual"` 只在应用未聚焦（终端和设置
  窗口都没有焦点才算失焦）时显示这条边框。`[term] bell = "audible"` 在 macOS 调用
  `NSBeep`；Linux 通过临时 X11 连接调用 `XBell`，需要能打开 X display。没有可用
  声音路径或运行时调用失败时，无论当前是否有焦点都退回这条提醒边框并记警告：纯
  Wayland 没有 X11/XWayland 时，启动和首次需要退回时会记一条包含
  `[term] bell = "visual"` 与 `POPTERM_XWAYLAND=1` 的可操作警告，之后每次 BEL
  退回提醒边框；平台报告有声音路径但运行时调用失败也同样退回。`off` 完全静默。
- 桌面通知只在应用未聚焦、`[term] notifications = true` 且平台有能力时发送；
  平台没有能力、没有授权、连接或发送失败时退回上面同一条应用内提醒边框，并尝试
  `SDL_FlashWindow`。macOS 走 `UNUserNotificationCenter`，需要 bundle 标识和一个
  系统接受的签名身份；它是异步提交接口，请求交给系统后 `notify()` 就回报成功，
  之后的投递失败只能记警告日志，无法再显示回退。本仓库的开发构建是链接器/ad-hoc
  签名，系统直接以 `UNErrorDomain error 1`（notificationsNotAllowed）拒绝授权，
  不会出现授权弹窗，通知退回提醒边框；通常需要 Developer ID 或 Apple Development
  证书签名才能请求授权，本机没有签名凭据，所以授权弹窗、系统横幅和点击行为仍未
  验证。授权结果未知时第一条通知本来就退回提醒边框，同时触发授权查询或请求。
  Linux 走 D-Bus 的 `org.freedesktop.Notifications`，只在编译了 dbus 后端时可用，
  只能检测会话总线、服务所有者或发送失败，守护进程之后的处理结果不在可检测范围，
  且没有在本机真机/守护进程环境验证；伪造守护进程的测试覆盖了 `Notify` 载荷里的
  `app_name=popterm`、`app_icon=popterm`、`desktop-entry=popterm` 提示，以及没有
  守护进程时退回提醒边框。通知全局限流 500ms 一条，每个窗格队列最多 16 条，
  标题和正文各截断 4096 字节。OSC 9 的 ConEmu 进度约定（`9;4;...`）会被当成
  普通消息弹出来。
- 新 tab/分屏的目录继承按进程目录 → OSC 7 → `$HOME` 逐级回退。进程目录读取
  失败（权限、进程已退出、目录已删除）时依赖 OSC 7；shell 没装 OSC 7 钩子时
  直接落到 `$HOME`。popterm 不会自动修改 shell 配置，钩子示例见
  [usage.md](usage.md#工作目录)。OSC 7 只接受 `file://主机/路径`，路径百分号
  解码后上限 4096 字节；主机名被忽略，远端 shell 报告的路径在本机不存在时会
  被跳过。
- 没有实现：`Option+click` 移动 shell 光标、拖放文件或图片粘贴、
  `Option+Shift+方向键` 让给 shell（现在仍用于调整窗格大小）、tab 重命名、
  关闭 tab 后恢复、profile/自定义启动命令/`-e`、Windows 平台。
- 键盘输入通过 libvterm 的编码单测验证；端到端注入按键需要一个带辅助功能权限的
  GUI 会话。`OptionKeyMode` 的三种策略也有单测覆盖，但设置面板切换
  `mac_option_as_meta` 后 SDL 的 `SDL_HINT_MAC_OPTION_AS_ALT` 是否立即停止
  合成字符，还没在 macOS 真机确认；未确认前按“可能要重启常驻实例”处理。
- 滚动历史视口、选择和复制粘贴由 `popterm_term_tests` 覆盖（`scrollback_bytes`
  的字节记账、紧凑行存储与样式/宽字符/组合字符往返、行尾空白裁剪、软换行拼接、
  粘性滚动、历史行回填实时网格、淘汰锚点、备用屏幕和淘汰缓冲复用）；历史满载内存与延迟
  由 `popterm_bench_scrollback` 测量，数字见 [performance.md](performance.md)。
- 滚动条由 `popterm_scrollbar_tests` 覆盖（滑块比例与 16px 下限、到底为偏移 0 /
  顶部为最早、轨道点击与反向映射、零历史和退化轨道），`popterm_input_tests`
  覆盖拖动归属、悬停、在条外松手被吞掉、以及不把事件转发给开了鼠标上报的应用。
- 终端内搜索实现在 `ScreenView::search()`/`revealRow()`，由
  `popterm_term_tests` 覆盖：匹配按逻辑行进行，软换行续行拼成一行，硬换行
  断开；ASCII 字母忽略大小写，其他码点精确比较，宽字符的右半边跳过，允许
  重叠，结果上限 10,000 条。高亮按匹配跨过的每一行绘制，当前匹配颜色更重。
  没有正则、整词或大小写开关，也不能跨硬换行。搜索框打开时查询为空（不恢复
  上次的查询），只接收 SDL 提交后的文本输入（输入法预编辑不会在栏里预览），
  点在面板外会先关掉它再让点击落到网格上。
- 字体回退与彩色 emoji 由 `popterm_font_tests`、`popterm_shaping_tests` 和
  `popterm_lazy_font_tests` 覆盖。回退链是平台默认（macOS 上 Hiragino/Arial
  Unicode/Apple Color Emoji，Linux 上 Noto CJK/Noto Color Emoji）；
  `FontSpec::fallbackPaths` 是扩展点，但没有配置键暴露它。启动只打开主字面和
  按界面语言选定的一个 CJK 字面，其余按首次缺字加载并共享同一文件的只读映射；
  非 CJK 码点缺字时不会把同一个 CJK 集合的其余语言字面全部打开，只有 CJK 范围的
  缺字才会继续探测集合里的其他字面。每次字体加载最多对 16 个不同码点各记一条
  缺字警告，之后的缺字静默按空白绘制。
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
- 输入法路径（预编辑浮层、候选窗定位、随焦点与可见性启停，以及切换窗格/tab、
  搜索、设置、隐藏和失焦时取消组合）已实现。Wayland 下依赖合成器提供
  `text-input-v3`（`zwp_text_input_v3`）：缺少协议时第一次启用文本输入失败会
  记一条一次性可操作警告，提示换用支持协议的合成器或设置
  `POPTERM_XWAYLAND=1` 退回 X11/XIM，不会每次焦点变化都重复记录。取消组合在
  Wayland 上走 `SDL_StopTextInput` 加 `SDL_StartTextInput`（发送 disable/commit
  再 enable/state，并重置 XKB compose），不依赖在 Wayland 上是空操作的
  `SDL_ClearComposition`；重置时会按时间戳丢弃此前排队的预编辑/提交事件，避免
  串到新窗格、tab 或搜索框。状态切换、事件过滤、预编辑/提交、搜索输入和一次性
  警告由 `popterm_text_input_tests` 覆盖，预编辑浮层在渲染出的帧上验证过；但这
  个环境里没有跑通真实输入法会话（需要输入源和 GUI 自动化），缺少协议的合成器
  也只靠单测模拟。
- 上下文菜单由应用自己绘制和命中测试，固定九项（复制、粘贴、新建标签页、
  向右/向下分屏、关闭窗格、清屏、放大/恢复窗格、设置），按有无选区、tab、
  可分屏空间和会话状态禁用；动作与键盘路径共用（`copySelection` /
  `pasteClipboard` 等），但鼠标点击在这个环境里没有做端到端注入。
- 窗口圆角：macOS 用 `NSWindow` 图层裁剪，Linux 由渲染器遮罩四个角（需要合成器
  能合成透明窗口，SDL 软件渲染器不生效，设置面板在其中一种路径不可用时禁用该项
  并说明）。圆角只改变绘制形状，窗口的命中区域仍按矩形处理。投影仅 macOS 支持，
  Linux 上 `shadow` 被忽略，设置面板在 Linux 禁用该项并说明原因。
- 快捷键的解析和匹配由 `popterm_hotkey_tests` 覆盖；从系统按键事件到动作的端到端
  路径仍需要 GUI 注入。
- Nerd Font 图标来自用户和系统字体目录里自动发现的 `*NerdFont*Mono*Regular*`
  文件；仍然没有按家族名查找，装在非标准位置的字体需要 `[font] path`。扫描推迟
  到第一次缺字，结果只在本次字体加载内缓存：重新加载配置、字号缩放等重建字体
  加载后会重新按需扫描。设置面板
  的字体下拉框扫描同样的标准目录（加上 Linux 常见的字体根），每个家族一行：
  扩展名和 `Regular`/`Bold`/`Italic` 后缀会被去掉，保存的是常规字面（光栅化器
  自己会加载同族样式）。这些目录之外的路径会作为自定义行保留可选。用
  JetBrainsMono NFM 和 CaskaydiaMono NFM 验证过（Powerline 拼接、devicons、
  Font Awesome、plane-15 Material Design 图标，以及混合 CJK）。
- 设置面板提供中文和英文，是无边框的独立设置窗口：拖顶部标题区移动，拖边缘或
  角缩放。macOS/X11 用应用内拖动，Wayland 用 SDL 命中测试带缩放，标题区在带
  `wayland-client` 的构建里超过 4pt 后交给合成器移动；没有该依赖时标题区不移动
  且不尝试无效定位。每次提交的改动立即写盘（没有应用/取消这一步）；除
  `[window] width`/`height` 只在下次启动创建窗口时生效并在面板标注外，其余改动
  立即生效；平台或渲染器做不到的项会禁用或带原因说明。「完成」、右上角的 × 或
  Esc 收起它。快捷键行捕获下一个组合（Esc 取消捕获，右侧的 × 清除
  绑定）；组合的格式化和解析往返由 `popterm_hotkey_tests` 覆盖。`Cmd/Ctrl+,`
  这类带修饰键的组合没法用合成按键事件验证（macOS 给注入事件报的修饰位是 0）；
  菜单项和 `popterm --settings` 做过端到端验证，设置窗口打开时的实时字号生效、
  终端打字、两个窗口互相切换焦点和都失焦后一起隐藏也验证过。
- 更新功能首版只做 HTTPS 加清单 `sha256` 完整性校验，不签名更新清单，也不声称
  发布包已经签名或公证；清单被篡改时无法发现。清单只发布正式版，没有预发布/测试
  通道，不做降级。macOS 上只检查更新并打开 GitHub 发布页，不下载、不安装、不
  集成 Sparkle；Linux 的下载安装仅在精确匹配的 Ubuntu 22.04/24.04/26.04 amd64
  deb 安装上可用，其他发行版、架构和开发构建只显示原因与发布页入口。`pkexec`
  授权弹窗和真实 apt 安装没有在无头 CI 里验证，需要图形会话手动确认。清单解析和
  调度由 `popterm_update_tests`、`popterm_update_service_tests` 覆盖，libcurl
  传输由本地回环 `popterm_http_tests` 覆盖；`--check-update` 只测了失败路径，
  真实联网成功路径依赖人工验证。
- macOS 签名与公证、Linux 真实 `pkexec`/apt 安装链路和 apt 仓库不在当前验证
  范围：没有签名、公证和仓库凭据的机器只能验证构建和脚本语法，不能说明安装
  链路可用。CI（`.github/workflows/ci.yml`）只覆盖 macOS 与 Ubuntu
  22.04/24.04 的构建和 ctest，产物未签名，也不代表 `.dmg`/`.deb` 可以安装；
  结果以远端运行记录为准。见 [packaging.md](packaging.md)。
- ImGui 只用于独立的设置窗口；终端网格从不经过它（见设计红线）。
- PTY 自己拥有 `TERM`（`xterm-256color`）、`COLORTERM` 和 `TERM_PROGRAM`
  （`popterm`），启动者的取值被忽略，所以从 `TERM=dumb` 或 tmux/screen 里启动
  popterm 不会改变子 shell 的提示符或颜色行为。
