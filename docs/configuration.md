# 配置 popterm

带注释的完整示例在 [`examples/config.toml`](../examples/config.toml)。命令和
终端按键见 [usage.md](usage.md)。

## 配置文件从哪里读

1. `--config <path>`
2. `POPTERM_CONFIG`
3. macOS：`~/Library/Application Support/popterm/config.toml`
4. Linux：`$XDG_CONFIG_HOME/popterm/config.toml`，未设置则为
   `~/.config/popterm/config.toml`

写回都是原地修改：注释、键的顺序，以及界面不认识的键都会保留。`--reload` 和
IPC 的 reload 命令会让常驻实例重新读取文件；没有文件监听。

## 窗口与动画

| 键 | 取值 | 含义 |
|---|---|---|
| `placement` | `center`、`cursor-screen`、`dropdown-top`、`bottom`、`left`、`right` | 窗口落在哪；纯 Wayland 下由合成器决定位置，这里只影响 `slide` 动画的滑入方向（`auto` 的窗口移动也不生效） |
| `animate` | `true` / `false` | 总开关；`false` 时忽略风格 |
| `animation` | `auto`、`fade`、`scale`、`slide`、`wipe`、`crt` | 怎么出现（默认 `auto`） |
| `duration_ms` | int | 0 表示瞬间 |
| `ease` | `linear`、`outcubic`、`outquint`、`inoutcubic`、`outback` | 缓动曲线 |
| `margin` | int | 距屏幕边缘的距离（下拉/侧边落点用）；只在应用能自行摆放窗口的平台生效，纯 Wayland 下不生效，设置面板不显示此项 |
| `opacity` | 0..1 | 窗口透明度；设置面板的滑块只覆盖 0.30..1.00；拿不到逐窗口 alpha 时由渲染器合成，两者都不可用时设置面板禁用此项，见 [limitations.md](limitations.md) |

`placement` 决定窗口停在哪，`animation` 决定它怎么到那儿。`auto` 保持历来的
按落点动作，所以不改配置的话观感与从前一致。

- `fade` 只改窗口透明度。
- `scale` 以目标中心为锚从 90% 放大进来，同时淡入。
- `slide` 把内容从落点对应的边缘移入，居中落点从上方进；窗口本身不动。偏移和
  视口都按逻辑窗口坐标计算，分数缩放下速度与 1x 相同。
- `wipe` 从左往右揭示整窗，未揭示的部分是透明的，露出桌面。裁剪覆盖整幅场景
  （底色、字形、图片、分隔条、搜索栏、tab 条、菜单和悬浮预览），不会只裁到
  终端网格。
- `crt` 在动画期间显示一张假画面而不是终端：从窗口中央的一条扫描线长到满高，
  被横向撕开，最后由白闪过曝溶解成真实画面。占位画面和真实终端都只在中央
  扫描线带内绘制，随扫描线带一起展开；整个终端窗口都盖在假画面下面，直到白闪散去。
  设置窗口是独立窗口，不在动画覆盖范围内。被扭曲的是合成出来的图，所以不需要
  离屏纹理或着色器。它也是唯一不等待 shell 首次输出就出现的风格，因为那张假
  画面正是用来盖住这段等待的。

所有风格共用 `duration_ms` 和 `ease`，没有按风格拆分的参数，也没有独立的入场和
退场时长。

`auto` 对边缘落点仍然移动窗口。AppKit 会把部分越界的窗口拉回屏幕内，所以 macOS
上这套旧动作看起来就是淡入。`slide` 的内容偏移和 `wipe` 的裁剪都在渲染层完成。
`wipe` 需要透明窗口（macOS 自带，Linux 取决于合成器）；没有透明时未揭示的部分
是黑的。`crt` 同样清成透明，所以撑开中的扫描线上下是桌面，不支持透明时那部分是
黑色。

拿不到逐窗口透明度时，`auto`、`fade`、`scale`、`slide` 的淡入会退化成用主题
背景色盖住内容，窗口矩形直接整块出现；静止窗口的 `opacity` 仍由渲染器在透明
窗口缓冲上合成。`crt` 的占位层只带自己的覆盖/白闪透明度，配置里的整窗
`opacity` 只应用一次：有逐窗口 alpha 时由合成器统一乘，没有时由渲染器最后一
遍整帧混合乘，播放期间和结束落定都不会跳变。启动日志会记下当前风格和两项窗口
能力，平台回退见 [limitations.md](limitations.md)。

新增一种落点要改两处：`src/core/Transition.h` 里的枚举值，以及目标和隐藏状态
的 switch。`src/app/PresentationController.cpp` 的状态机和 SDL 适配层不用动。

## 其他键

| 键 | 取值 | 含义 |
|---|---|---|
| `[app] hide_on_focus_loss` | `true` / `false` | 别的窗口拿到焦点时隐藏（默认 `false`） |
| `[app] hide_delay_ms` | 0..10000 | 隐藏前的宽限期（0 表示立即） |
| `[app] prewarm` | `true` / `false` | 启动时就拉起 shell，让第一次唤出更快（默认 `true`）；`false` 把这份开销推到第一次唤出 |
| `[app] language` | `auto` / `zh` / `en` | 设置面板语言；`zh-CN`、`zh_CN`、`Chinese`、`en-US` 这类区域写法也接受并存成规范形式，`auto` 跟随系统 |
| `[app] quit_on_shell_exit` | `true` / `false` | `true` 时 shell 退出就退出整个程序；`false`（默认）只收起窗口，保留热键和常驻进程 |
| `[app] config_version` | int | 迁移时写入的版本号，不要手改 |
| `[window] always_on_top` | `true` / `false` | 让窗口压在其他应用上面（默认 `false`；被唤出时仍会到前台；纯 Wayland 的 xdg-shell 不支持，这个键会被忽略） |
| `[window] width`、`height` | int | 初始窗口大小，单位 pt；只在下次启动创建窗口时生效，首次绘制时网格重新吸附；设置面板标注为「下次启动生效」，当前窗口尺寸可直接拖动边缘调整 |
| `[window] screen_padding` | int | 窗口四周保留多少可用屏幕空间 |
| `[window] corner_radius` | 0..64 | 圆角（macOS 原生窗口层；Linux 由渲染器遮罩四角；需要透明窗口，超出短边一半按一半算）；当前渲染器不支持自定义混合时设置面板会禁用 |
| `[window] shadow` | `true` / `false` | 投影（仅 macOS）；Linux 上由合成器决定，设置面板会禁用此项 |
| `[term] shell` | 命令或 `""` | 要拉起的 shell；空则用 `$SHELL` |
| `[term] scrollback_bytes` | int | 历史预算，默认 8 MiB；0 关闭滚动历史 |
| `[term] cursor_style` | `block` / `underline` / `bar` | 默认光标；应用发的 DECSCUSR 优先 |
| `[term] cursor_blink` | `true` / `false` | 光标闪烁 |
| `[term] bell` | `visual` / `audible` / `off` | BEL 怎么处理：`visual` 在应用未聚焦时显示应用内提醒边框；`audible` 用系统提示音（macOS、X11/XWayland），没有可用声音路径时退回提醒边框并记一次警告；`off` 静默，见 [limitations.md](limitations.md) |
| `[term] osc52` | `off` / `write` / `read-write` | 程序通过 OSC 52 访问剪贴板的策略（默认 `write`）：`off` 拒绝写入，`write` 只允许写，`read-write` 还允许读；主选区目标依赖合成器的 primary selection 协议，缺失时回退普通剪贴板（见 [usage.md](usage.md#剪贴板与链接)） |
| `[term] copy_on_select` | `true` / `false` | 鼠标松开即把选区写入剪贴板（默认 `false`）；Linux 同时写主选区，主选区协议不可用时只写普通剪贴板 |
| `[term] notifications` | `true` / `false` | 应用未聚焦（终端和设置窗口都没有焦点）时显示 OSC 9 / OSC 777 桌面通知（默认 `true`）；没有通知能力、没有权限、守护进程不可达或发送失败时退回应用内提醒边框并尝试平台闪窗；关闭后完全静默 |
| `[input] mac_option_as_meta` | `true` / `false` | 仅 macOS：`true` 时 Option 是 Meta 键，`Option+字母` 发 ESC 前缀；默认 `false`，保留键盘布局合成的字符（见下文「macOS 的 Option 键」） |
| `[update] check` | `true` / `false` | 每天在后台自动检查一次发布清单（默认 `true`）；`false` 只关闭自动检查，手动检查仍可用 |
| `[update] url` | HTTPS URL 或 `""` | 更新清单地址；空则使用内置 GitHub Release 清单地址，非空时必须是 `https://` URL，用于镜像或代理 |
| `[misc] padding` | 0..10000 | 终端网格四周的内边距，单位 pt（默认 8） |
| `[keys] hotkey` | 组合键 | 全局显隐热键（macOS 默认 `super+grave`，Linux 默认 `ctrl+alt+grave`，避开 GNOME 50 的 `Super+grave`）；纯 Wayland 下作为 GlobalShortcuts portal 的首选触发键，首次绑定时由桌面确认；portal 失败或取消后自动按有界退避重试，见 [usage.md](usage.md#wayland-linux) |
| `[keys] clear_screen` | 组合键或 `""` | 清空本地回滚历史和选区，再向 shell 发送 `Ctrl+L` 重画屏幕（macOS 默认 `super+k`，Linux 默认 `ctrl+shift+k`；空即关闭） |
| `[keys] scroll_up`、`scroll_down`、`page_up`、`page_down`、`scroll_top`、`scroll_bottom`、`copy`、`paste`、`search`、`settings`、`new_tab`、`close_tab`、`next_tab`、`prev_tab` | 组合键或 `""` | 终端快捷键（空即关闭） |
| `[keys] split_vertical`、`split_horizontal`、`focus_pane_left`、`focus_pane_right`、`focus_pane_up`、`focus_pane_down`、`resize_pane_left`、`resize_pane_right`、`resize_pane_up`、`resize_pane_down` | 组合键或 `""` | 窗格分屏、焦点和大小（分屏和调整大小默认跟 Windows Terminal；焦点在 macOS 默认 `super+alt+方向键`，Linux 默认 `alt+方向键`；`split_vertical` = 新窗格在右，`split_horizontal` = 新窗格在下；空即关闭） |
| `[keys] toggle_pane_zoom` | 组合键或 `""` | 放大 / 恢复聚焦窗格（默认 `alt+shift+z`）；单窗格 tab 不放大 |
| `[keys] font_zoom_in`、`font_zoom_out`、`font_zoom_reset` | 组合键或 `""` | 本次进程内放大 / 缩小 / 重置字号（macOS 默认 `super+equal`、`super+minus`、`super+0`；Linux 默认 `ctrl+shift+equal`、`ctrl+shift+minus`、`ctrl+shift+0`；空即关闭） |
| `[keys] toggle_zoom`、`minimize_window`、`hide_window`、`quit_app` | 组合键或 `""` | 窗口管理：最大化/还原、最小化、隐藏、退出（macOS 默认 `super+ctrl+m`、`super+m`、`super+h`、`super+q`；Linux 默认 `ctrl+alt+f10`、`alt+f9`、空、`ctrl+shift+q`，其中缩放避开 GNOME 50 的 `Alt+F10`；最小化和隐藏都收起弹窗，全局热键再次召出） |
| `[tabs] show` | `true` / `false` | 显示 tab 条；右端带设置齿轮，整条也是应用内拖动手柄。关闭后两者一起去掉，设置仍可用 `Cmd/Ctrl+,`、右键菜单、`popterm --settings` 或托盘菜单打开 |
| `[tabs] height` | 0..200 | 条带高度，单位 pt；0 表示按字体行高 |
| `[rail] show` | `true` / `false` | 滚动条旁的命令标记条，配合 OSC 133 shell 集成；固定行距的阶梯，失败命令标红 |
| `[font] path` | 文件路径 | 终端字体文件；为空使用系统等宽字体，字体不在标准目录里或要让 Nerd Font 当主字体时才需要 |
| `[font] size`、`line_height` | int、float | 终端字号与行距 |
| `[ui_font] path` | 文件路径 | 设置面板的字体文件；为空使用系统界面字体，与 `[font]` 互不影响 |
| `[ui_font] size` | int | 设置面板正文字号，默认 17；小字、标题和等宽数值按比例缩放 |
| `[theme] name` | 预设 slug | 基础主题，带完整 16 色板（默认 `catppuccin-mocha`） |
| `[theme] file` | 文件路径 | 加载外部主题（Alacritty、Windows Terminal JSON、iTerm2） |
| `[theme] background`、`foreground`、`cursor`、`selection` | `#rrggbb` / `#rrggbbaa` | 基础颜色；覆盖预设，alpha 被忽略 |
| `[theme] palette` | 16 个颜色 | ANSI 色板覆盖；第 16 个之后的条目会被忽略 |
| `[colors.*]` | Alacritty 块 | `[colors.primary]`、`[colors.normal]`、`[colors.bright]`、`[colors.cursor]`、`[colors.selection]` |

字号缩放只改本次进程内生效的字号，不写回配置文件。步长 1 像素，范围 6–72；
到边界后按键无效。配置里的 `[font] size` 本来就在范围外时，第一次缩放先夹到
最近的边界；重置清除覆盖，回到 `[font] size`。缩放保持窗口矩形不变，只改格子
数和 PTY 尺寸；新字号让窗口装不下窗格最小尺寸（20 列 × 3 行）时拒绝这次缩放。
重新加载配置时，只有 `[font] size` 变了才清掉缩放；在设置面板里提交字号也按
配置变更处理。按序号切 tab 是固定绑定（macOS `Cmd+1`..`Cmd+9`，Linux
`Ctrl+Shift+1`..`Ctrl+Shift+9`），不新增配置键，超出范围时按键被吞掉。本批
只新增配置键，没有改名或改语义，所以 `config_version` 仍是 1。

`[update] check` 默认开启：常驻实例画完首帧 30 秒后做第一次自动检查，成功检查后
每 24 小时一次，失败按约 30 分钟起步、上限 24 小时的退避重试；检查在后台执行，
自动检查失败只写日志。手动检查、设置面板「更新」页和 `popterm --check-update`
不受开关影响。`[update] url` 为空时使用内置的 GitHub Release 清单地址；填了
非空值时必须是 `https://` URL，否则加载配置时会记警告并拒绝该值，设置面板提交时
会显示校验错误。检查成功后的已知版本、发布页和说明保存在状态文件里，重启后直接
显示。

分屏和调整大小的默认绑定跟 Windows Terminal 一致：`alt+shift+equal`
（Alt+Shift+=，即 WT 的 Alt+Shift++）、`alt+shift+minus`、`alt+shift+方向键`。
焦点分平台：macOS 是 `super+alt+方向键`（Cmd+Option），Linux 是 `alt+方向键`。
macOS 这样把 `Option+方向键` 留给 shell 的按词移动。已经显式写了
`focus_pane_*` 的配置保持用户的值，不会迁移；想用平台默认值就删掉那几行。
SDL3 的按键事件上报未按 Shift 的键码，所以配置里写 `equal` 而不是 `plus`。
`close_tab` 先关聚焦窗格，最后一个窗格时关 tab。

## macOS 的 Option 键

`[input] mac_option_as_meta` 决定 macOS 上 Option 的语义，默认 `false`：

- `false`：Option 是打字键。`Option+字母` 按当前键盘布局合成字符，例如
  `Option+B = ∫`、`Option+E = ´`；中文输入法下可能什么都不发生。
- `true`：Option 是 Meta 键。`Option+字母` 发 ESC 前缀，`Option+B/F/D` 就是
  `ESC b`/`ESC f`/`ESC d`，shell 的按词后退、前进、删词直接可用；这一步之后
  不再有组合字符。

`Option+←/→` 与开关无关：默认窗格焦点下，两种取值都发 `ESC b`/`ESC f`。方向键
的特判是独立的：不会因为打开 Meta 就把按词移动弄坏。`Option+↑/↓` 和
`Option+Shift+方向键` 不在此列，仍发带修饰的方向键序列，窗格调整大小继续用
后者。

这个键只在 macOS 上生效。macOS 的设置面板里有对应的勾选框；Linux 会照常解析、
校验并原样写回，运行时忽略，设置面板也不显示这一行，所以同一份配置可以在两台
机器间同步。按词移动、删词和历史这些行编辑快捷键由 shell 的 readline/ZLE
提供，不是终端实现的；终端只负责编码和送达，细节见
[usage.md](usage.md#终端按键)。运行时切换是否立即生效见
[limitations.md](limitations.md)。

## 传统控制字节与 macOS 的 Cmd 编辑键

Ctrl 组合在传统终端里发送的是**控制字节**，也就是 0x00–0x1F 和 0x7F 这些
单字节编码。没有程序请求键盘协议时，popterm 在终端引擎里按这套规则编码，而
不是让 libvterm 发送 `CSI u`（`ESC [ 码 ; 修饰 u` 形式的现代键盘协议），因为
默认的 zsh/bash readline 不认识 `CSI u`。映射只在 Ctrl 置位、Alt 和 Cmd 都不
置位时生效。
Shift 允许：字母、数字和多数符号仍按未按 Shift 的键码匹配，只有 Slash 和
Minus 用 Shift 决定发哪个字节。

| 按键 | 发送 | 含义 |
|---|---|---|
| `Ctrl+I` | `0x09` | Tab |
| `Ctrl+J` | `0x0A` | LF（换行） |
| `Ctrl+M` | `0x0D` | CR（回车） |
| `Ctrl+2`、`Ctrl+Space` | `0x00` | `Ctrl+@` |
| `Ctrl+4` | `0x1C` | `Ctrl+\` |
| `Ctrl+6` | `0x1E` | `Ctrl+^` |
| `Ctrl+[` | `0x1B` | Esc |
| `Ctrl+]` | `0x1D` | |
| `Ctrl+\` | `0x1C` | |
| `Ctrl+/`、`Ctrl+_` | `0x1F` | zsh/readline 的 undo |
| `Ctrl+?` | `0x7F` | DEL |
| `Ctrl+Backspace` | `0x08` | 退格（xterm 惯例） |
| `Ctrl+Enter` | `0x0D` | 回车 |

表里写的是美式布局的键：`Ctrl+_` 是 Shift+Minus，`Ctrl+?` 是 Shift+Slash。
非美式布局可能把 Shift+数字映射成别的字符，那些组合不一定命中。`Ctrl+Minus`
（不带 Shift）不在表里，仍走原有编码。Alt 或 Cmd 参与的组合也不在表里，保留
原有编码。

`Ctrl+Backspace` 只发一个退格字节，不会按词删除。按词删除用 `Alt+⌫` 或
shell 的 `Ctrl+W`。没有程序请求键盘协议时，`Ctrl+I`/`Ctrl+J`/`Ctrl+M` 也
因此和 Tab、LF、回车不可区分。程序请求 kitty flag 1 或 modifyOtherKeys 第 2
级后，这些组合改用协议编码；两套协议各支持到什么程度见
[usage.md](usage.md#键盘协议)。

macOS 上（`[input] mac_option_as_meta` 取 `false` 或 `true` 都一样）还会把
Cmd 编辑键翻译成行编辑控制字节，和系统文本框的行为一致：

| 按键 | 发送 | 动作 |
|---|---|---|
| `Cmd+←` | `0x01` | 回到行首（`^A`） |
| `Cmd+→` | `0x05` | 到行尾（`^E`） |
| `Cmd+⌫` | `0x15` | 删到行首（`^U`） |
| `Cmd+Delete` | `0x0B` | 删到行尾（`^K`） |

只在 Cmd 置位、Ctrl 和 Option 不置位时生效，Shift 允许。`Cmd+Option+方向键`
仍按窗格焦点绑定处理，`Cmd+Ctrl+...` 回到原有编码。Linux 不处理 Cmd。

## 主题

`[theme] name` 从内置配色里选一套，同时带上完整的 16 色 ANSI 色板：

`catppuccin-mocha`、`catppuccin-latte`、`nord`、`solarized-dark`、
`gruvbox-dark`、`tokyo-night`。

显式写的 `background`/`foreground`/`cursor`/`selection`/`palette` 和 Alacritty
的 `[colors.*]` 块会覆盖预设，不管它们出现在文件的哪个位置：粘进来的一段颜色块
就是一次手动覆盖。选中 `theme.name` 或 `theme.file` 时，设置面板还会把前 16 个
色板颜色写回文件，这样切换预设不会被更早导入的色板在下次加载时覆盖。基础主题
变化时，四个基础颜色遵循同样的规则，所以选「自定义」会保留屏幕上当前的颜色，
而不是弹回默认预设。在面板里选一个预设还会清掉 `theme.file`。

优先级是 `theme.name`，然后 `theme.file`，最后是显式写的 `[theme]` 和
`[colors.*]`。加载失败的文件从不被当作生效：`theme.file` 保持为空，预设或默认
主题继续用。

`theme.palette` 可以分行写：

```toml
[theme]
palette = [
  "#45475a",
  "#f38ba8",  # 注释没问题
  # ...
]
```

写坏的键会被跳过并记日志，文件其余部分照常生效。可编辑的色板就是 16 个 ANSI
颜色：第 16 个之后的条目会记一条警告后忽略，不保存，也不会塞进 256 色的解析槽。

### 直接粘贴 Alacritty 主题

`alacritty-theme` 收藏里的颜色块可以原样使用：

```toml
[colors.primary]
background = "#1e1e2e"
foreground = "#cdd6f4"

[colors.normal]
black = "#45475a"
red = "#f38ba8"
# ... green/yellow/blue/magenta/cyan/white

[colors.bright]
black = "#585b70"
# ...

[colors.cursor]
cursor = "#f5e0dc"     # "text" 也接受，会被忽略

[colors.selection]
background = "#585b70"
```

### 外部主题文件

`[theme] file = "~/themes/nord.toml"` 可以加载 Alacritty TOML、Windows Terminal
的配色 JSON，或 iTerm2 的 `.itermcolors`。相对路径按配置文件所在目录解析，
`~` 和 `~user` 会展开。格式先按文件扩展名判断（目录名里的点不算），再按内容
判断；UTF-8 BOM 会被忽略。Windows Terminal 文件至少要有一套配色；如果是完整
的 `settings.json`、`"schemes"` 下有好几套，就指定一套：

```sh
popterm --import-theme settings.json --scheme "One Half Dark"
```

一个颜色都认不出来的文件会被拒绝，而不是悄悄换掉当前主题。

### 导入到配置里

```sh
popterm --import-theme ~/Downloads/Nord.itermcolors
popterm --import-theme ~/Downloads/tokyo-night.json
popterm --import-theme ~/Downloads/settings.json --scheme "One Half Dark"
```

导入会原地修改 `[theme]`，保留注释、行内注释、CRLF 换行和不认识的键。没有常驻
实例时导入也照样成功。如果有实例在监听，随后的 reload 走与 `--reload` 相同的
`hello` 握手，所以说法不同的守护进程会被连协议版本一起报出来，需要用
`popterm --restart` 重启，而不是给它发一条它可能读错的命令。协议 2 起，握手还会
带上常驻实例实际加载的配置文件。当它与刚被修改的文件不一致时，导入会跳过这次
无意义的 reload，报出两个路径，并建议
`popterm --restart --config <patched-file>`，或者去改常驻实例用的那份文件。
协议 2 之前的守护进程报不出自己的配置文件，必须重启一次。
`--import-theme` 后面没有非空路径算用法错误（退出码 2）。

## 字体

终端网格和设置面板各有一套字体配置，互不影响：

- `[font]` 只作用于终端网格（路径、字号、行高）。
- `[ui_font]` 只作用于设置面板（路径、正文字号）。`path` 留空时通过系统字体服务
  解析界面字体：macOS 用 CoreText 取系统界面字体，Linux 用 fontconfig 查
  `sans-serif`（中文环境按语言选到支持中文的字体）和 `monospace`；
  设置面板的 CJK 回退同样由系统字体服务优先选简体中文字面，字形范围只覆盖当前
  界面文案和配置描述用到的中英文；
  输入框和字体路径里的任意中文按需加载；`size` 默认 17，小字、标题和数值用的等宽字号
  按正文 17、小字 14、标题 23、等宽 13 的比例推算。面板里的下拉框扫描的字体
  目录与终端相同。

没有 `[font] path` 时，程序按顺序探测下面的路径，用第一个存在的：

| 平台 | 主字体候选 | 回退（按字形查找） |
|---|---|---|
| macOS | `/System/Library/Fonts/Menlo.ttc`、`SFNSMono.ttf`、`Supplemental/Andale Mono.ttf` | Hiragino Sans GB、Arial Unicode、Apple Symbols、Apple Color Emoji |
| Linux | `/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf`、`.../liberation/LiberationMono-Regular.ttf`、`.../noto/NotoSansMono-Regular.ttf` | Noto Sans CJK（三种布局）、DejaVu Sans、Noto Color Emoji、Symbola |

终端主字体与回退链的这份列表仍按路径写死，不走 fontconfig。发行版把字体装在
别处（Fedora 的 `dejavu-sans-mono-fonts`、Arch、NixOS）时，需要写
`[font] path`。配置的路径打不开
时，启动会记一条警告并退回这里的默认主字体；主字体候选都不可用时才失败并说明。
启动时只打开主字体的常规字面和按当前界面语言选定的一个 CJK 字面（中文优先
简体 SC/GB 字面，其他语言取集合里的第一个常规 CJK 字面）；其余集合字面、粗体/
斜体、emoji、符号和 Nerd Font 都在第一次需要它时（缺字或粗/斜体样式）打开并
缓存。同一个字体文件只做一次只读映射，集合里后续打开的字面共用这份映射。
启动日志会打印实际加载的字面数和选中的 CJK 字面，例如：

```
font: Menlo-Regular at 14px -> cell 8x18, ascent 13.0 (raster 1.00x, 2 loaded faces, 0 bold, 0 italic, CJK Hiragino Sans GB)
```

粗体和斜体优先用家族自带的字面：`.ttc` 里的集合字体，或主字体旁边的同族文件
（`DejaVuSansMono-Bold.ttf`、`LiberationMono-Bold.ttf`、`Arial Narrow Bold.ttf`）。
这些字面也按首次使用加载。只有家族没有对应字面时才做合成加粗（1px 横向重描），
多数 CJK 回退字体属于这种情况。

### 字形图集与缓存

终端字形图集按实际用到的字形增长：启动只分配较小的纹理，屏幕上出现更多不同字符时
逐级放大，到上限后清掉旧缓存并在原纹理上重排。字形缓存和组合簇缓存都有固定上限，
长时间显示大量不同字符也不会无界吃掉内存。各缩放下的起始图集和内存实测见
[performance.md](performance.md#字形图集与常驻内存)。

### Nerd Fonts

Nerd Font 的图标放在 Unicode 私有区，只有打过补丁的字体才有。`~/Library/Fonts`
和 `/Library/Fonts`（Linux 上是 `/usr/share/fonts`、`/usr/local/share/fonts`、
`~/.local/share/fonts`）下的 Nerd Font **Mono** 文件会被自动发现，并插到回退链
最前面，所以 `lsd`/`eza` 图标、Powerline 分隔符、devicons、Font Awesome 和
Material Design 图标不用配置就能显示。目录扫描不在启动时进行：第一次遇到已加载
字面都没有的缺字才会扫描并加入回退链，结果在本次字体加载内缓存；找不到任何可用
字面时在本次字体加载内对每个缺字码点记一条警告（最多 16 个码点），终端继续运行。

把 `[font] path` 指向 Nerd Font 可以用它当主字体，度量也来自它：

```toml
[font]
path = "/Users/you/Library/Fonts/JetBrainsMonoNerdFontMono-Regular.ttf"
size = 16
```

Mono 变体把每个图标都放在一格之内。等宽的「Propo」变体也能用，但宽图标会被缩到
一格。用 Nerd Font 当主字体时，CJK 和彩色 emoji 回退照常工作。字形允许少量溢出
（Powerline 分隔符比格子宽 1px、高几个像素），这样拼接出来的状态栏没有缝隙。

### 设置面板字体

设置面板默认用系统界面字体，不需要配置。想换字体时单独写 `[ui_font]`：

```toml
[ui_font]
path = "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf"
size = 17
```

`[ui_font] path` 和 `[font] path` 是两条独立的路径，改一个不会动另一个。
`[ui_font] size` 是面板正文的字号，设置面板里改完会立即重建字体图集；字体文件
不存在时设置面板会拒绝提交，启动或 `--reload` 时遇到找不到的路径则退回系统界面
字体并记一条警告。界面字体同样会合并 CJK 回退，中文标签不会变成方块；字形范围
只覆盖当前面板文案和配置描述，输入框里的任意中文按需加载，见
[limitations.md](limitations.md) 和 [performance.md](performance.md#设置面板字形范围)。
