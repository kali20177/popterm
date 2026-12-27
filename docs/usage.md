# 使用 popterm

配置键、主题和字体在 [configuration.md](configuration.md)。平台限制在
[limitations.md](limitations.md)。

## 命令

| 参数 | 作用 |
|---|---|
| （无参数） | 启动，或复用已在运行的常驻实例 |
| `--toggle` | 显示或隐藏正在运行的实例 |
| `--show`、`--hide` | 显示或隐藏正在运行的实例 |
| `--settings` | 打开设置面板 |
| `--reload` | 让正在运行的实例重新读取配置 |
| `--restart` | 让正在运行的实例退出，然后启动当前这个二进制；默认显示窗口，配合 `--hide` 时新实例保持隐藏，配合 `--show` / `--settings` 时按对应命令显示 |
| `--quit` | 退出正在运行的实例 |
| `--import-theme <file>` | 把 Alacritty、Windows Terminal 或 iTerm2 主题导入配置并重载，见 [configuration.md](configuration.md) |
| `--scheme <name>` | 从含多套配色的 `settings.json` 里指定一套 |
| `--config <path>` | 指定配置文件，作用同 `POPTERM_CONFIG` |
| `--log-level <n>` | 日志级别：0 错误、1 警告、2 信息、3 调试 |
| `--check-update` | 检查新版本并打印当前版本、最新版本和发布页；不启动常驻实例，检查完成退出 0，失败退出 1 |
| `--version` | 打印版本 |
| `--help`、`-h` | 打印这份列表 |

常驻实例一直跑着它启动时那个二进制。`--show` 和 `--toggle` 通过 Unix socket
的 IPC 端点跟它说话，不会加载重新编译的副本。重新构建后用 `--restart`：它让旧
进程退出，再启动当前二进制。

同时只能有一个常驻进程。再直接启动一个只会打一行
`another popterm instance is running` 然后退出，不会抢占 socket。

环境变量：

| 变量 | 作用 |
|---|---|
| `POPTERM_CONFIG` | 配置文件路径，作用同 `--config` |
| `POPTERM_LOG` | 日志级别：0 错误、1 警告、2 信息、3 调试 |
| `POPTERM_LOG_FILE` | 日志文件路径；设为 `none` 或 `0` 关闭。默认位置见下文 |
| `POPTERM_XWAYLAND` | 仅 Linux：设为 `1` 先请求 X11（XWayland）驱动，XWayland 不可用时退回 Wayland，见 [Wayland](#wayland-linux) |
| `POPTERM_BENCH` | 设为 `1` 打印各阶段耗时，见 [performance.md](performance.md) |

Linux 上默认沿用 SDL 的 OpenGL 渲染器；启动日志的 `renderer:` 行会打印实际选中
的后端，设置窗口打开时也会打印 `settings: renderer`。SDL 自带的
`SDL_RENDER_DRIVER` 环境变量可用于排查时强制后端（例如
`SDL_RENDER_DRIVER=vulkan` 或 `opengl`）；Vulkan 当前不默认启用，原因和限制见
[limitations.md](limitations.md)。

日志写到 stderr，格式是 `12:34:56 [ERROR] [pid 1234 tid 5678] 内容`，每行带
进程 ID 和线程 ID。级别标签固定用大写方括号，Maple Mono 这类字体开启连字后会把
`[DEBUG]`、`[INFO]`、`[WARN]`、`[ERROR]` 显示成胶囊形。标签在终端里按级别着色
（ERROR 红、WARN 黄、INFO 绿、DEBUG 灰）；stderr 不是终端、设置 `NO_COLOR` 或
`TERM=dumb` 时不着色。

常驻实例和 `--import-theme` 还会把同一行写进日志文件，文件行带完整日期和毫秒。
默认位置：macOS 是 `~/Library/Logs/popterm/popterm.log`，Linux 是
`${XDG_STATE_HOME:-~/.local/state}/popterm/popterm.log`。文件超过 5 MiB 时轮转，
保留一个 `.1` 备份。用 `POPTERM_LOG_FILE` 改路径（支持 `~/` 开头），设为 `none`
或 `0` 关闭。`--toggle`、`--show`、`--quit` 这类短命令不写文件。

进程和线程也带名字，排查时可以直接按名字找：Linux 用 `ps -T -p <pid>` 或
`top -H -p <pid>`，主线程是 `popterm`，工作线程是 `popterm:io`、
`popterm:reaper` 和 `popterm:wake`（等待 IPC、PTY 输出和平台事件描述符，用来
立即唤醒主循环）；macOS 用 `sample <pid> 1 1`，能看到 `popterm:io`、
`popterm:reaper` 和 `popterm:wake`，主线程在采样里标成
`com.apple.main-thread`，它的 pthread 名字仍是 `popterm:main`。PTY helper 在
exec shell 之前，线程名是 `popterm:helper`。Linux 的线程名上限是 15 字节；macOS
的进程名由 bundle/可执行文件名决定，公开接口改不了，所以 `ps`/活动监视器里的
进程名仍是 `popterm`。

热键由程序自己抓取或向桌面申请：macOS 用 Carbon `RegisterEventHotKey`，X11 用
`XGrabKey`，纯 Wayland 用 desktop portal 的
`org.freedesktop.portal.GlobalShortcuts`。macOS 上不需要辅助功能权限。默认绑定
分平台：macOS 是 `super+grave`（Cmd 加 Tab 上方那个键），Linux 是
`ctrl+alt+grave`，避开 GNOME 50 已经占用的 `Super+grave`（switch-group）；示例
配置在两边都用 `ctrl+alt+grave`。见 [configuration.md](configuration.md) 的
`[keys] hotkey`。

## 终端按键

下表的键盘动作都是默认值，可以在 `[keys]` 里改。鼠标动作（滚轮、滚动条、右键、
中键粘贴、tab 栏点击与拖动、点击窗格、拖动窗格分隔线）是固定约定；`Shift+Insert`
和按序号切 tab 也是固定绑定，不占 `[keys]` 配置键。

| 输入 | 动作 |
|---|---|
| 滚轮 | 滚动历史；在备用屏幕且应用未开启鼠标上报时，发送上/下方向键 |
| 拖动滚动条 / 点击它的轨道 | 在历史里跳转（仅在有历史且不在备用屏幕时显示） |
| `Ctrl+Shift+Up` / `Ctrl+Shift+Down` | 上下滚动一行（`scroll_up` / `scroll_down`） |
| `Shift+PageUp` / `Shift+PageDown` | 上下滚动一页（`page_up` / `page_down`） |
| `Ctrl+Shift+Home` / `Ctrl+Shift+End` | 跳到最早的历史 / 回到实时画面（`scroll_top` / `scroll_bottom`） |
| `Cmd+F` / `Ctrl+Shift+F` | 搜索历史和实时画面（`search`）；回车与 Shift+回车上下一个，Esc 或同一组合键关闭 |
| 拖动、双击、三击 | 选择范围、单词、整条逻辑行（软换行的续行一起选中） |
| `Shift+方向键`、`Shift+Home`、`Shift+End` | 扩展选区；只认纯 Shift，键盘选择不会自动滚动视口 |
| `Cmd+click` / `Ctrl+click` | 打开指针下的 OSC 8 链接或可见文本 URL（http、https、ftp、file、裸 `www.`）；普通点击仍然是选择，按住 Shift 保留旧行为 |
| `Cmd+C` / `Ctrl+Shift+C` | 复制选区（`copy`） |
| `Cmd+V` / `Ctrl+Shift+V` | 粘贴（`paste`） |
| `Shift+Insert` | 粘贴普通剪贴板（固定绑定；搜索框打开时由搜索框消费） |
| 网格中键 | 粘贴（Linux 优先主选区；程序开启鼠标上报时交给程序，按住 Shift 强制本地粘贴） |
| tab 主体中键 | 关闭该 tab（关闭叉、加号、齿轮和空白处不响应中键） |
| `Cmd+拖动` / `Ctrl+拖动` tab 主体 | 重新排序 tab；普通拖动仍然是移动窗口 |
| 右键 | 九项上下文菜单（复制、粘贴、新建标签页、向右/向下分屏、关闭窗格、清屏、放大/恢复窗格、设置）；全屏应用占住鼠标时用 Shift+右键 |
| `Cmd+,` / `Ctrl+,` | 打开设置面板（`settings`） |
| 点击 tab / `×` / `+` | 切换、关闭、新建 tab（条带在终端网格上方） |
| `Cmd+1`..`Cmd+9`（macOS）/ `Ctrl+Shift+1`..`Ctrl+Shift+9`（Linux） | 按序号切换 tab；超出范围时按键被吞掉，不占 `[keys]` 配置键 |
| `Alt+Shift+Z` | 放大 / 恢复聚焦窗格（`toggle_pane_zoom`） |
| `Cmd+=` / `Cmd+-` / `Cmd+0`（macOS） | 本次进程内放大 / 缩小 / 重置字号（`font_zoom_in` / `font_zoom_out` / `font_zoom_reset`） |
| `Ctrl+Shift+=` / `Ctrl+Shift+-` / `Ctrl+Shift+0`（Linux） | 同上，放大 / 缩小 / 重置字号 |
| 双击 tab 栏（标签或空白处） | 铺满当前显示器的可用区域，再双击恢复；不是 macOS 全屏 |
| `Cmd+Ctrl+M` / `Ctrl+Alt+F10` | 最大化 / 还原窗口（`toggle_zoom`），等同双击 tab 栏；Linux 避开 GNOME 50 的 `Alt+F10` |
| `Cmd+M` / `Alt+F9` | 最小化窗口（`minimize_window`）：收起弹窗，全局热键再召出 |
| `Cmd+H` | 隐藏窗口（`hide_window`，macOS 惯例；Linux 默认不绑定） |
| `Cmd+Q` / `Ctrl+Shift+Q` | 退出常驻进程（`quit_app`），关闭所有 shell |
| tab 条上滚动滚轮 | 条带放不下时横向滚动 |
| `Cmd+T` / `Ctrl+Shift+T` | 新建 tab（`new_tab`） |
| `Cmd+W` / `Ctrl+Shift+W` | 关闭聚焦窗格；最后一个窗格时关闭 tab（`close_tab`） |
| `Ctrl+Tab` / `Ctrl+Shift+Tab` | 下一个 / 上一个 tab（`next_tab` / `prev_tab`） |
| `Alt+Shift+=` / `Alt+Shift+-` | 向右 / 向下分屏（`split_vertical` / `split_horizontal`），新 shell 出现在右侧 / 下方 |
| `Cmd+Option+方向键`（macOS）/ `Alt+方向键`（Linux） | 在窗格之间移动焦点（`focus_pane_left` / `right` / `up` / `down`） |
| `Alt+Shift+方向键` | 调整聚焦窗格的大小（`resize_pane_left` / `right` / `up` / `down`），按住连续调整 |
| `Ctrl+←/→` | 发送 `CSI 1;5D` / `CSI 1;5C`；GNU readline 8 认这套做按词移动，macOS 自带的 zsh 和 bash 默认不认 |
| `Ctrl+/` / `Ctrl+_` | 发送 `0x1F`，zsh/readline 的 undo（撤销当前行的编辑）；`Ctrl+?`（Shift+Slash）发送 `0x7F`（DEL） |
| `Ctrl+Backspace` | 发送 `0x08`，等于退格，不按词删除；按词删除用 `Alt+⌫` 或 `Ctrl+W` |
| `Ctrl+Enter` | 发送 `0x0D`，等于回车 |
| `Ctrl+I` / `Ctrl+J` / `Ctrl+M` | 分别发送 `0x09` / `0x0A` / `0x0D`，等价 Tab / LF / 回车 |
| `Ctrl+2` / `Ctrl+Space` | 发送 `0x00`（`Ctrl+@`） |
| `Ctrl+4` / `Ctrl+\` | 发送 `0x1C` |
| `Ctrl+6` / `Ctrl+^` | 发送 `0x1E` |
| `Ctrl+[` / `Ctrl+]` | 发送 `0x1B`（Esc）/ `0x1D` |
| `Cmd+←` / `Cmd+→`（macOS） | 发送 `0x01` / `0x05`，回到行首 / 到行尾 |
| `Cmd+⌫` / `Cmd+Delete`（macOS） | 发送 `0x15` / `0x0B`，删到行首 / 删到行尾 |
| `Cmd+K`（macOS）/ `Ctrl+Shift+K`（Linux） | 清屏（`clear_screen`）：清空本地回滚历史和选区，再向 shell 发送 `Ctrl+L` |
| `Option+←/→`（macOS） | 发送 `ESC b` / `ESC f`，默认 zsh/bash 直接按词移动；窗格焦点默认是 `Cmd+Option+方向键`，两者不冲突 |
| `Option+字母`（macOS） | 默认按键盘布局合成字符（`Option+B` = `∫`）；`[input] mac_option_as_meta = true` 后改发 ESC 前缀（`Option+B` 发 `ESC b`），readline/ZLE 的按词快捷键生效 |
| 点击窗格 | 聚焦该窗格；这次点击照常发给它的 shell |
| 拖动窗格之间的分隔线 | 调整两侧大小，两侧 PTY 实时 resize |

这些 Ctrl 组合按未按 Shift 的键码匹配，用的是美式布局的对应关系；非美式布局
的 Shift+数字可能落到别的字符上。表里的传统字节只在没有程序请求键盘协议时
适用；程序开启 kitty flag 1 或 modifyOtherKeys 第 2 级后，带修饰的键改用协议
编码，见下文的[键盘协议](#键盘协议)。完整的字节表和 macOS 的 Cmd 编辑键见
[configuration.md](configuration.md#传统控制字节与-macos-的-cmd-编辑键)。

按词移动、删词、历史这些行编辑快捷键由 shell 的行编辑器提供：bash 用
readline，zsh 用 ZLE。popterm 只负责把组合键编码成字节并原样送达，按键本身
不算终端功能。macOS 自带的 zsh 5.9 和 bash 3.2 默认只认 `ESC b`/`ESC f`，
不认 `CSI 1;3D` 这类带修饰的方向键，所以 macOS 上 `Option+←/→` 特判成前一种，
`Ctrl+←/→` 发的是后一种。Linux 的 GNU readline 8 两种都认。

复制和粘贴在 macOS 上默认是 `super+c` / `super+v`，其他平台是
`ctrl+shift+c` / `ctrl+shift+v`。绑定写成空字符串即关闭该动作。`settings`
打开设置面板（macOS `super+comma`，其他平台 `ctrl+comma`）；`search` 打开搜索
栏（macOS `super+f`，其他平台 `ctrl+shift+f`）。

按其他任何键都会把视口拉回实时画面并取消选区；单独按修饰键（Cmd、Ctrl、
Option、Shift）不算，否则 Cmd+C 里先按下的 Cmd 会把要复制的选区清掉。在
`[term]` 里设 `scrollback_bytes = 0` 则关闭历史。

## 键盘协议

popterm 只实现两套键盘协议的一小部分：kitty 的 flag 1（区分转义码）和 xterm
modifyOtherKeys 的第 2 级。两套都由运行中的程序用转义序列自己打开；默认的
zsh/bash 不请求，终端仍按传统控制字节发送。

- kitty：`CSI > flags u` 压栈、`CSI < n u` 弹栈、`CSI = flags ; mode u` 设置、
  `CSI ? u` 查询；主屏幕和备用屏幕各有一套栈，栈深 16。popterm 只认 flag 1，
  查询只回 `CSI ? 1 u`（未开启回 `0`），请求 2、4、8、16 会被屏蔽。
- kitty flag 1 生效时，`Esc` 发 `CSI 27 u`，Ctrl/Alt 加可打印键发
  `CSI 键码 ; 修饰 u`，方向键发 `CSI 1 ; 修饰 A/B/C/D`。`Enter`、`Tab`、
  `Backspace` 按协议例外保留传统字节，所以仅靠 flag 1 仍分不开
  `Shift+Enter`；`Ctrl+Shift+Tab` 按 fixterms 发 `CSI 9 ; 6 u`。
- modifyOtherKeys 第 2 级把带修饰的 `Enter`、`Tab`、`Backspace` 和 Ctrl/Alt
  加可打印键编成 `CSI 27 ; 修饰 ; 键码 ~`，因此能区分 `Shift+Enter`
  （`27;2;13~`）和 `Ctrl+Enter`（`27;5;13~`）。第 1 级和其他级别不支持。
- 修饰值按 kitty 公式 `1 + Shift(1) + Alt(2) + Ctrl(4) + Super(8)`。
- macOS 的 Option 合成字符和 Cmd 编辑键仍先于两套协议处理；协议不会把合成
  字符变回 Meta，是否发 ESC 前缀仍由 `[input] mac_option_as_meta` 决定。
- 程序没请求协议时，`Ctrl+I`/`Ctrl+J`/`Ctrl+M` 仍分别等价于 Tab/LF/回车；
  没有被应用绑定消费的 `Ctrl+Shift+字母` 仍退化成 `Ctrl+字母`。

应用层的快捷键先于终端编码。Linux 默认的 `Ctrl+Shift+C`/`Ctrl+Shift+V`
（复制/粘贴）和 `Ctrl+Tab`/`Ctrl+Shift+Tab`（下/上一个 tab）会在输入路由里被
消费，程序收不到这些组合；要让程序拿到，需要在 `[keys]` 里改绑定或写成空串。
macOS 的 `Cmd+C`/`Cmd+V` 同理。清屏这类宿主动作不算用户按键，向 shell 发的
`Ctrl+L` 永远走传统 `0x0C`。

程序在主屏幕开启协议后异常退出且没有弹栈时，后续输入会保持协议编码，直到
切到备用屏幕再回来或关闭 tab。RIS 不会清理协议状态；这一点见
[limitations.md](limitations.md)。

## 鼠标、选区与剪贴板

选区用绝对行坐标记录：拖出网格上下边缘时每 50ms 自动滚一行，可以跨越多屏，
复制拿到完整文本。拖动过程中视口滚动不会把选区带跑。备用屏幕没有回滚历史，
拖出网格不自动滚动。

- 双击选单词，仍限制在一行内；三击选整条逻辑行，软换行续行一起选中。
- `Shift+方向键`、`Shift+Home`、`Shift+End` 扩展选区；第一次按下时锚点取终端
  光标。只认纯 Shift，带 Cmd/Super、Alt 或 Ctrl 的组合不进入选择。键盘选择
  不会自动滚动视口，选区超出可见范围时用滚动键查看。
- `Ctrl+Shift+方向键` 不进入选择：上下默认是 `scroll_up`/`scroll_down`，左右
  按终端编码发给 shell；`Ctrl+Shift+Home`/`Ctrl+Shift+End` 同样默认是滚动绑定。
- 开启 `[term] copy_on_select` 后，鼠标松开且选区非空时自动写普通剪贴板；
  Linux 同时写主选区，合成器不支持主选区协议时只写普通剪贴板。键盘复制不受影响。
- 网格里中键点击粘贴：Linux 先读主选区，主选区为空或平台没有主选区协议时再读
  普通剪贴板；macOS 读普通剪贴板。主选区协议依赖见下文 OSC 52。程序开启鼠标上报
  时中键交给程序，只有按住 Shift 才强制本地粘贴。
- `Shift+Insert` 在所有模式粘贴普通剪贴板。它排在所有 `[keys]` 绑定之后，
  搜索框打开时仍由搜索框消费。
- tab 条上中键点击标签主体关闭该 tab；关闭叉、加号、齿轮和空白处不响应中键。
- 按住 `Cmd`（macOS）或 `Ctrl`（Linux）拖动标签主体超过 4px 进入排序；普通
  拖动仍是移动窗口。拖到条外或原地松开不改变顺序，活动 tab 和焦点跟着原 tab。
- 右键打开九项菜单：复制、粘贴、新建标签页、向右分屏、向下分屏、关闭窗格、
  清屏、放大/恢复窗格、设置。没有选区时“复制”不可用，没有 tab 时关闭和分屏
  不可用，当前窗格分不下时对应分屏不可用；禁用项点击无动作，菜单保持打开。

## 搜索

`Cmd+F`（macOS）或 `Ctrl+Shift+F`（Linux）打开搜索框，查询从空开始，不恢复
上次的查询。输入后按 200ms 节流刷新匹配；回车下一个、Shift+回车上一个，Esc
或同一组合键关闭，点击搜索框外也会关闭。

匹配按逻辑行进行：下一行是软换行续行时，连续的行拼成一条逻辑行，硬换行断开；
回滚历史和实时画面使用同一规则。因此一条被折成多行的长命令可以整段搜到。
高亮按匹配跨过的每一行绘制，当前匹配颜色更重。上一条/下一条只在匹配起始行
不在视口内时滚动，已经在视口里就只换高亮。ASCII 字母忽略大小写，其他码点
精确比较；允许重叠；结果上限 10,000 条。查询里的空格只匹配实际空格，不会
凭空匹配软换行接缝。

## 剪贴板与链接

程序可以用 OSC 52 读写系统剪贴板。`[term] osc52` 有三档：

- `off`：拒绝写入，查询回空。
- `write`（默认）：接受写入，查询回空。
- `read-write`：接受写入，查询返回当前剪贴板文本。

目标 `c` 是普通剪贴板；`p`/`q` 使用主选区：X11/XWayland 总是可用，纯 Wayland
需要合成器宣告 `zwp_primary_selection_device_manager_v1`。这个协议缺失、主选区
为空或写入被 SDL 拒绝时都退化成普通剪贴板，不会把文本只存进 SDL 的进程内假主
选区；macOS 没有主选区，同样直接走普通剪贴板。多个目标同时出现时只写普通剪贴
板。单次传输上限 1 MiB，超出丢弃并记一条调试日志，内容不写日志。所有查询都会
回包，`off`/`write` 回空串，避免程序等到超时。

默认允许写入是远程复制的主要用途；读取默认关闭，因为 `read-write` 会让任何
输出这些序列的程序读走本机剪贴板。不受信任的会话建议设成 `off`。

OSC 8 超链接（`ESC ] 8 ; 参数 ; URI ST`）在悬停时显示手形光标和下划线，
`Cmd+click`（macOS）或 `Ctrl+click`（Linux）打开。空 URI 结束当前链接；参数
里的 `id` 不暴露，链接身份只看 URI。只有 http、https、ftp、file 和裸 `www.`
会交给系统打开，其他协议按普通文本处理。没有 OSC 8 时仍按可见文本识别 URL，
两者共用同一套打开逻辑。链接锚在绝对行上，滚到回滚历史里仍然可点；整屏擦除
和备用屏幕切换会清掉实时网格里的链接，历史里的链接保留到被淘汰，RIS 清空
全部链接。

## 窗格

一个 tab 默认只有一个 shell。聚焦某个窗格后按 `Alt+Shift+=` 向右分屏、按
`Alt+Shift+-` 向下分屏：原 shell 继续运行，新窗格起一个新 shell，焦点移到新
窗格。窗格可以继续嵌套，直到每个窗格至少 20 列 × 3 行；分不下时按键没有效果，
只写一条日志。

`Alt+Shift+Z` 或右键菜单的“放大窗格”让聚焦窗格占满整个内容区，隐藏其他窗格
和分隔线；再按一次恢复原布局。只有被放大的窗格会收到新的 PTY 尺寸，隐藏窗格
保持原尺寸和历史。放大状态下分屏会先退出放大再执行；切换 tab、关闭被放大的
窗格或把焦点移到别的窗格时也会退出。单窗格 tab 不放大，按键只写一条日志。
放大状态按 tab 记录，只在本次运行内有效；窗口布局本身也不跨重启保存，重启
回到单窗格。

焦点用 `Cmd+Option+方向键`（macOS）或 `Alt+方向键`（Linux），也可以点击窗格；
`Alt+Shift+方向键` 或拖动分隔线调整大小。
每个窗格右侧固定留 30px 给滚动条和标记条，分隔线两侧再各留一半 8px 间隙，
所以文字不会贴着 chrome 或分隔线。分屏本身不改窗口大小，每条车道和间隙会
让窗格少约 4–5 列文本；拖动窗口边缘松手后，窗口重新吸附到整格，各窗格按
新的行列数重排。
每个窗格有自己的 PTY 和滚动历史；命令标记条只属于聚焦窗格。滚动条、标记条和
搜索框只出现在聚焦窗格。切窗格会关闭搜索框并清空选择。tab 栏的 `×` 仍然关闭
整个 tab（含所有窗格）。布局只在本次运行内保留，重启回到单窗格。

分屏和调整大小的默认快捷键跟 Windows Terminal 一致；焦点默认分平台，macOS 用
`Cmd+Option+方向键`，Linux 用 `Alt+方向键`。这些都能在 `[keys]` 里改。已经显式
写了 `focus_pane_*` 的配置保持原值，不会自动迁移；想用平台默认值就删掉那几行。
SDL3 上报的是未按 Shift 的键码，所以 Windows Terminal 的 `Alt+Shift++` 在这里
写成 `alt+shift+equal`；`Alt+Shift+-` 写成 `alt+shift+minus`。平台限制和已知
缺口见 [limitations.md](limitations.md)。

## 工作目录

新 tab 和分屏从聚焦窗格的 shell 继承目录，顺序是：

1. shell 进程的工作目录（Linux 读 `/proc/<pid>/cwd`，macOS 用 `proc_pidinfo`），
   路径存在且是目录时使用；
2. 该 shell 最近一次 OSC 7 报告的目录（`file://主机/路径`，百分号解码后；只
   接受 `file` 协议，路径上限 4096 字节）；
3. 都没有时留空，由 PTY 回退到 `$HOME`。

进程目录通常已经反映 shell 的 `cd`，所以默认不依赖 shell 配置。要用 OSC 7
兜底（例如进程目录读不到），在 rc 里加钩子：

```zsh
# ~/.zshrc
popterm_report_cwd() {
    printf '\033]7;file://%s%s\a' "${HOST:-localhost}" "${PWD//\%/%25}"
}
autoload -Uz add-zsh-hook
add-zsh-hook precmd popterm_report_cwd
```

```bash
# ~/.bashrc
popterm_report_cwd() {
    printf '\033]7;file://%s%s\a' "${HOSTNAME:-localhost}" "${PWD//%/%25}"
}
PROMPT_COMMAND="popterm_report_cwd${PROMPT_COMMAND:+;$PROMPT_COMMAND}"
```

bash 5.1 起 `PROMPT_COMMAND` 也可以是数组；用数组时把 `popterm_report_cwd`
加进数组，而不是拼字符串。

第一个 shell（预热启动的那个）没有可继承的窗格，仍然从 `$HOME` 开始。主机名
部分只用于兼容 `file://` 形式，popterm 只用路径；远端 shell 报告的路径在本机
不存在时会被跳过。

## 桌面通知

程序可以用 OSC 9（`ESC ] 9 ; 消息 ST`）或 OSC 777
（`ESC ] 777 ; notify ; 标题 ; 正文 ST`）请求桌面通知。popterm 始终解析这些
序列，但只在整个应用未聚焦（终端和设置窗口都没有焦点）、
`[term] notifications = true` 且平台有通知能力时发送；应用聚焦时不发，避免重复
打扰。

发送失败不会静默丢失提醒：平台没有通知能力、macOS 尚未授权或拒绝授权、Linux
找不到会话总线或通知守护进程、D-Bus 发送失败时，popterm 会在弹窗四边显示一条
约 1.8 秒的应用内提醒边框（主题光标色，不依赖任务栏或标题栏闪烁），同时调用
`SDL_FlashWindow` 作为补充；纯 Wayland 不保证后者可见。macOS 走
`UNUserNotificationCenter`，需要 bundle 标识和用户授权：授权结果未知时第一条
通知只显示提醒边框，并触发授权查询或请求；授权通过前不会显示系统通知；开发构建
的签名不被 macOS 接受时不会出现授权提示，直接退回提醒边框，见
[limitations.md](limitations.md)。拒绝后本次运行不再弹系统通知。Linux 走 D-Bus
的 `org.freedesktop.Notifications`，只在编译了 dbus 后端时可用；Linux 的 Notify
会带应用名 `popterm`、应用图标 `popterm` 和 `desktop-entry=popterm` 提示，桌面
按已安装的桌面条目和图标解析。通知是发送后不等回复的：macOS 把请求交给系统后
就算已提交，之后投递失败只能记警告日志，不能再显示回退；Linux 只能发现到连接
或发送失败，守护进程之后的处理结果不在可检测范围。

通知有全局限流：500ms 内最多一条，多余的在应用层丢弃并记调试日志。每个窗格的
待发队列最多 16 条，满了丢最旧；标题和正文各截断到 4096 字节。通知内容不写
日志。有些程序用 OSC 9 的 `9;4;...` 报告进度（ConEmu 约定），popterm 会把它
当成一条普通通知，见 [limitations.md](limitations.md)。

终端响铃（`[term] bell`）同样使用这条应用内提醒边框：`visual` 在应用未聚焦时
显示；`audible` 在 macOS 用 `NSBeep`，Linux 需要能打开 X11 display 才能
`XBell`，没有可用声音路径时会记一次带处理方法的警告并退回提醒边框。详见
[limitations.md](limitations.md)。

## 设置面板

用 `Cmd/Ctrl+,`、上下文菜单的「设置」、tab 栏右侧的齿轮、托盘菜单的 Settings，
或 `popterm --settings` 打开。`[tabs] show = false` 会同时去掉应用内拖动手柄和
设置齿轮，上述其他入口仍然可用。它是一个独立的无边框设置窗口：拖顶部标题区移动，
拖边缘或角缩放，打开时居中在终端所在显示器的可用区域；终端窗口不会被它挤小，
面板也不会被终端窗口裁掉。左侧六页：外观、窗口、终端、行为、快捷键、更新。外观放
终端字体、界面字体、主题和内边距；窗口放弹出位置、尺寸、动画、圆角和标签栏；终端放
回滚、光标、响铃、OSC 52、选中即复制和通知；行为放语言和失焦隐藏；快捷键集中
所有可改的组合键；更新页的入口、状态和安装按钮见下文「更新」。
顶部的搜索框按中文标签、英文标签、配置键名和页面名跨页筛选，
清空后回到原来的页面。

面板没有「应用」这一步。每次改动都会先校验并原地写回配置文件；除
`[window] width`/`height` 只在下次启动创建窗口时生效外（面板标签写作「下次启动
生效」，当前尺寸可拖动窗口边缘调整），其余改动立即生效，所以「完成」、右上角的
× 或 Esc 只是关掉设置窗口，从不回滚任何改动。设置窗口打开时终端保持可见、也可以
继续操作，改字号或主题能直接在后面的终端里看到效果。

面板按平台和渲染器能力给控件禁用或标注原因：纯 Wayland 下 `always_on_top` 禁用，
`placement` 仍可改但提示只影响滑入动画方向；Linux 上 `shadow` 禁用；合成器没有
逐窗口 alpha 且当前 SDL 渲染器不支持自定义混合（例如软件渲染器）时，`opacity`
和 `corner_radius` 禁用；没有通知能力时 `notifications` 仍可开关，提示说明会退回
应用内提醒边框；没有声音路径时 `bell` 的提示说明 `audible` 会退回提醒边框。
受限的行保留原来的值和悬停说明，中英文界面一致。

关闭设置窗口只关设置本身，不会收起终端。终端和设置窗口都失去焦点时，才按
`hide_on_focus_loss` / `hide_delay_ms` 收起终端，设置窗口随之关闭；在设置窗口
里按全局热键也会收起整个弹窗。面板最大 900×620，打开时贴合终端窗口：宽度不
超过终端，高度最多取终端的 80%，并在终端窗口上居中（最小 660×400），让上下
留出终端可见区域；屏幕放不下时再按可用区域缩小。Wayland 不允许应用自己摆放
普通顶层窗口，所以设置窗口声明为弹窗的子窗口，由合成器决定位置（通常相对弹窗
居中），纯 Wayland 下创建时也不再尝试无效的 SDL 定位；标题区拖动在带
`wayland-client` 的构建里会在超过 4pt 后交给合成器移动窗口，缩放仍然有效；
没有 `wayland-client` 时标题区不拖动，也不会每帧尝试应用内定位。

终端字体和界面字体各有一行可筛选的下拉框，系统字体目录和用户字体目录里每个
字体家族一条。样式文件（`Regular`、`Bold`、`Italic` 等）和扩展名不会列出，
因为光栅化器自己会找这个家族的粗体和斜体。终端字体选空就是系统等宽字体，界面
字体选空就是系统界面字体；两者互不影响，装在别处的字体仍然可以分别用
`[font] path` 和 `[ui_font] path` 指定。界面字号控制设置面板的文字大小，改完
立即生效。

面板提供中文和英文。语言下拉框切换后立即生效，`[app] language = "auto"` 跟随
系统区域设置。设置面板的文案字形只覆盖当前中英文界面用到的字符；输入框、搜索框、
字体筛选和字体路径状态里的任意中文会从合并的 CJK 字体按需加载，不会显示成方块。

快捷键一行不再要求你手打组合：点这一行，按下组合键即可，Esc 取消捕获。
右侧的清除按钮（×）关闭该绑定。没有在捕获时，Esc 也会关闭面板；展开的下拉框会
先吃掉第一次 Esc。

在主题下拉框里选「自定义」会把当前颜色从预设或主题文件上摘下来，但不改变颜色
本身，重新加载后仍是这些颜色。主题下方的色板条显示四个基础色和 16 个 ANSI
颜色，悬停可以看到十六进制值。

面板用 [Dear ImGui](https://github.com/ocornut/imgui) 的 SDL3/SDLRenderer3 后端
实现。设置窗口、它的 renderer 和 ImGui 上下文都在打开时创建，关闭时销毁，
所以常驻终端和它的空闲内存占用里都不含 UI 图集。构建细节见
[building.md](building.md)。

## 更新

设置面板的「更新」页和托盘菜单的 `Check for Updates…`（已知更新时变成
`Update Available: <版本>…`）提供手动检查入口；托盘项打开「更新」页，不立即
下载。设置面板里显示当前版本、上次成功检查时间、检查状态、「立即检查」按钮、
新版本的更新说明和发布页入口，并放着 `[update] check` 和 `[update] url` 两行；
macOS 上只有「打开发布页」按钮，Linux 满足条件时还显示「下载并安装」、进度和
错误。

自动检查时间、状态文件位置、Linux 安装条件、下载校验和 `pkexec` 重启流程见
[packaging.md](packaging.md#自动更新)。

## 缩放、移动与层级

拖任意边或角都能缩放：macOS 抓外圈 8pt 的边带、14pt 的角，X11/Wayland 用 5px
边、12px 角。PTY 会实时跟着改尺寸，松手后网格吸附到整格，窗口最小不会小于
20 列 × 3 行。

你最后一次调整的尺寸和位置只在本次运行内有效。重启后回到 `[window]` 的
`width`/`height` 和 `placement`；设置面板里改 `width`/`height` 也只会在下次
启动时生效（面板标签已标明），改 `placement` 或 `margin` 在能自行摆放窗口的平台
会立刻重新落位，纯 Wayland 下窗口位置仍由合成器决定。
唤出时，如果窗口之前被拖到屏幕外，会被拉回它自己所在的那块显示器，而不是指针
所在的屏幕，所以留在副屏上的窗口不会跑到主屏来。这样 tab 栏上的按钮始终够得着。

整条 tab 条就是标题栏：左键拖动超过 4pt 就移动窗口，短按仍然是 tab、关闭、加号
或齿轮的点击。纯 Wayland 下超过阈值后把移动交给合成器的 `xdg_toplevel.move`，
点击和双击缩放同样不会被吞掉；这需要构建时找到 `wayland-client`（见
[dependencies.md](dependencies.md)），缺少它时只是禁用 Wayland 拖动。

双击 tab 栏（标签标题或空白处）把窗口铺满当前显示器的可用区域——菜单栏、
Dock/任务栏之外，类似 macOS 绿色按钮或标题栏双击缩放——再双击回到双击前的
位置和大小。这不是 macOS 全屏，窗口仍是普通窗口，可以继续拖动，失去焦点时的
隐藏规则也不变。标签上的关闭叉和右侧的加号/齿轮不参与双击缩放；Wayland 下
合成器可能忽略窗口位置，只保证尺寸铺满当前显示器。

键盘等价物：`toggle_zoom`（macOS 默认 `Cmd+Ctrl+M`，Linux `Ctrl+Alt+F10`）
与双击等价；`minimize_window`（`Cmd+M` / `Alt+F9`）和 `hide_window`（`Cmd+H`，
Linux 默认不绑定）都会收起弹窗，因为 popterm 没有 Dock 图标，再用全局热键
召出；`quit_app`（`Cmd+Q` / `Ctrl+Shift+Q`）退出常驻进程并关闭所有 shell。
这些绑定都能在设置面板的“窗口”分组里改或清空。

平台差异（Wayland 落点、隐藏 tab 条、macOS 缩放带）见
[limitations.md](limitations.md)。

## Wayland（Linux）

Wayland 没有核心的全局热键协议，普通 toplevel 也不能自己决定落点。在纯 Wayland
下，窗口位置由合成器决定；`placement` 仍决定 `slide` 动画的滑入方向（`auto` 的
窗口移动不会生效），`margin` 和 `always_on_top` 不生效，设置面板会禁用
`always_on_top` 并说明原因、保留 `placement` 并提示它只影响动画方向。popterm 在
启动时检测 SDL 视频驱动，并把当前能力打印出来。

降级顺序如下：

1. **wlr-layer-shell 落点**（计划中，未实现）。KDE Plasma、Sway、Hyprland 可以
   放置 overlay surface；GNOME Mutter 不支持。
2. **GlobalShortcuts portal**（已实现，需要构建时找到 libdbus-1）。启动时常驻
   进程通过 D-Bus 调用 `org.freedesktop.portal.GlobalShortcuts` 的
   `CreateSession` 和 `BindShortcuts`，把 `[keys] hotkey` 作为首选触发键提交；
   portal 在快捷键触发时发回 `Activated`，popterm 据此显隐窗口。`Activated` 若
   带有 `activation_token`，popterm 会在构建链接 `wayland-client`、合成器实际
   提供 `xdg_activation_v1` 时用它激活目标窗口；缺少协议或链接库时退回
   `SDL_RaiseWindow`（Wayland 下只是尽力而为）。GNOME 50 第一次绑定会弹出
   「Add Keyboard Shortcuts（添加键盘快捷键）」确认框，里面预填配置里的首选触发键（Linux 默认
   `Ctrl+Alt+grave`），点 Add 后才生效；之后绑定由桌面保存，也可在系统设置里
   修改。portal 返回错误、用户取消确认框或者会话总线断开时，popterm 不会把热键
   永久停在未注册状态：它会按有界退避自动重试，日志会写明重试次数和下次状态；
   重试用尽后 `popterm --reload` 可立即开始新一轮。重试规则见
   [limitations.md](limitations.md)；portal 不可用或构建没带 libdbus-1 时，日志
   会给出可操作的兜底提示。
3. **桌面快捷键加 IPC**（始终可用）。在桌面的自定义快捷键里绑定
   `popterm --toggle`；GNOME 的位置是「设置 → 键盘 → 自定义快捷键」。从这类
   快捷键启动的客户端会把环境里的非空 `XDG_ACTIVATION_TOKEN` 随 IPC 命令交给
   常驻实例，用于激活被唤出的窗口；变量缺失或为空时行为不变。
4. **XWayland 兜底**（需要手动开启）：

   ```bash
   POPTERM_XWAYLAND=1 popterm
   ```

   在启动前设置，它会把 `SDL_HINT_VIDEO_DRIVER` 设成 `x11,wayland`，让 SDL
   优先选 X11（XWayland）；XWayland 不可用时 SDL 会退回 Wayland 驱动并继续
   启动，启动日志里的实际驱动和提示会对应真实选中的驱动。走 x11 时恢复原生
   落点和 `XGrabKey` 热键，代价是输入法从 Wayland text-input-v3 退回 XIM。
   XWayland 下 `XGrabKey` 的焦点限制见 [limitations.md](limitations.md)，所以
   更推荐优先用 GlobalShortcuts portal 或桌面快捷键。这个变量在 Linux 以外会被
   忽略，且只影响新启动的常驻实例；要替换正在跑的实例，用
   `POPTERM_XWAYLAND=1 popterm --restart`。

纯 Wayland 下，启动日志会有一行可操作的提示，说明这些兜底路径；已经走 X11
兜底时，日志会改为打印选中的 X11 驱动并标明 XGrabKey 已启用。

### 激活与聚焦

窗口激活使用合成器提供的 `XDG_ACTIVATION_TOKEN`，通过 `xdg_activation_v1` 发回
给合成器；需要构建时找到 `wayland-client`，并且运行时的合成器提供该协议全局
对象。冷启动的 `--show`、`--toggle`、`--settings` 和 `--restart` 会从环境里读取
非空 token，并在 SDL 初始化前删掉这个环境变量：SDL 3.4 的 Wayland 后端会在
`SDL_ShowWindow` 里自己消费 `XDG_ACTIVATION_TOKEN`，如果不清掉，它会先把 token
用到第一个映射的窗口（例如 `--settings` 身后那个用来预览的弹窗）上。popterm
随后自己把 token 交给真正的目标窗口；`--restart --hide` 不显示窗口，token 只
读取并删除，不会使用。

`--settings` 的 token 只作用于设置窗口。设置窗口是作为弹窗的子窗口延迟映射的，
SDL 在父窗口显示前可能只创建了 `wl_surface`，真正的 `xdg_toplevel` 还没出现。
popterm 会检查窗口属性里的 `wl_surface`、`xdg_surface` 和 `xdg_toplevel`，在
toplevel 真正就绪之前把 token 留在待应用状态（弹窗和设置窗口的待用 token 分开
保存），在后续循环里重试，不会只凭 `SDL_EVENT_WINDOW_SHOWN` 或裸 surface 提前
把 token 用掉。已经有常驻实例时，`popterm --show/--toggle/--settings` 通过 IPC
转发非空 token；设置窗口在打开或重新打开时也按同样规则处理。

从设置窗口关闭回到弹窗、托盘菜单动作，以及没有携带 token 的 IPC 请求或热键，
都没有新的合成器 token 可用，只能尽力而为地请求焦点：popterm 会调用
`SDL_RaiseWindow`，但 Wayland 下它返回成功不代表合成器一定会授予焦点。第一次
遇到这种情况时会记一条日志说明焦点是尽力而为；需要稳定焦点时，优先用
GlobalShortcuts portal 热键，或从桌面快捷键启动并带上合成器注入的
`XDG_ACTIVATION_TOKEN`。启动日志与能力位里的 `xdgActivation` 只有在 Wayland
会话、构建带 `wayland-client` 且实际绑定到 `xdg_activation_v1` 时才为 `true`，
缺任意一项都是 `false`；Linux 的 `activateApp` 能力位始终为 `false`（macOS 为
`true`），没有额外的应用级激活调用。

纯 Wayland 下，输入法依赖合成器提供 `text-input-v3`（`zwp_text_input_v3`）。
合成器缺少这个协议时，popterm 只在首次启用文本输入失败时记一条可操作的警告，
提示换用支持协议的合成器，或设置 `POPTERM_XWAYLAND=1` 退回 X11/XIM 的输入法路径；
之后焦点或上下文变化不会重复刷这条日志。切换窗格、切换或关闭 tab、打开或关闭
搜索、打开设置、隐藏窗口和失焦时，都会取消当前的 IME 组合输入并重建文本输入
上下文；重置会丢弃此前排队的预编辑和提交事件，避免它们落进新的窗格、tab 或
搜索框。

纯 Wayland 下，弹窗的 tab 条和设置窗口的标题区都可以拖动窗口：按下事件先进入
应用，跨过 4pt 阈值后才移动。tab 条越过阈值后调用合成器的 `xdg_toplevel.move`，
所以 tab、关闭叉、加号、齿轮的单击和 tab 条双击缩放都不会被拖动吞掉。合成器
接手拖动后 popterm 立即丢掉旧的拖动占用状态，不用再点一下就能恢复 tab 悬停、
关闭叉和标记条提示；这次拖动对应的松开仍由 tab 条吞掉，不会落进终端。拖动能力
来自 `wayland-client` 开发包（Debian/Ubuntu 是 `libwayland-dev`）；没装它时构建
仍会成功，只是禁用 Wayland 拖动，也不会退回无效的 SDL 应用内定位。合成器 move
失败（例如 press serial 已失效）时同样直接取消，不来回尝试定位窗口。

切换显示器、拔掉当前输出或桌面可用区域变化时，即使显示缩放比例没变，popterm
也会刷新窗口的可用区域、尺寸夹取范围和双击缩放目标；缓存输出已经不存在的
时候改用主屏或仍存在的显示器，不再退回固定的 1920×1080 兜底尺寸。

原生 Wayland 下窗口的应用 ID 显式设为 `popterm`，与桌面条目
`popterm.desktop`、GlobalShortcuts portal 登记和通知提示用的是同一个身份；
启动时通过 SDL 应用元数据把应用名、版本和这个 ID 交给 SDL，不再依赖可执行文件
名推断。窗口图标使用仓库自带的 256×256 PNG（`packaging/linux/popterm.png`），
主窗口和设置窗口在平台支持时都会设置；合成器不支持窗口图标或找不到图标资产时
的降级见 [limitations.md](limitations.md)，不影响终端和设置面板。

## Shell 集成（OSC 133）

加载 shell 集成后，popterm 会在滚动条旁边的独立一列显示命令标记条：每条命令
一个标记，固定 10px 行距，整体垂直居中；所有标记默认等长，视口顶部那条命令
高亮为当前位置，失败的命令标红。命令数超过可见高度时，用滚轮在阶梯内滚动，当前
命令保持居中。鼠标悬停在某个标记上时，它会平滑地加长并提亮，同时在左侧弹出预览：
命令行以 `~ ` 开头，下面用更小、更暗的字号显示最多三行输出末尾，最后是退出
状态；点击跳到那条命令。

标记条只在检测到标记、至少有两条命令、且可滚动历史超过一屏时出现；在备用屏幕
（vim、htop 之类）下始终隐藏。`[rail] show = false` 可以永久关掉它。

### 在设置面板里安装

打开设置面板的「终端」页，在「Shell 集成」卡片里能看到当前检测到的 shell
（`[term] shell`，留空时取 `$SHELL`）和对应的启动文件，点「安装」即可。安装
后按钮变成「重新安装」，再点只会刷新集成脚本，不会向启动文件重复追加加载行。

- bash：popterm 以登录 shell（`-bash`）启动 bash，启动文件按 bash 的顺序取
  第一个存在的 `~/.bash_profile`、`~/.bash_login`、`~/.profile`；三个都不
  存在时创建 `~/.bash_profile`。
- zsh：`$ZDOTDIR/.zshrc`；没有设置 `ZDOTDIR` 时是 `~/.zshrc`。`ZDOTDIR`
  必须是绝对路径；相对路径取决于 shell 自己的当前目录，卡片会提示无法确定
  启动文件。
- fish：`$XDG_CONFIG_HOME/fish/config.fish`；没有设置 `XDG_CONFIG_HOME`
  时是 `~/.config/fish/config.fish`。

脚本写到 popterm 配置目录下的 `shell-integration/`：Linux 是
`$XDG_CONFIG_HOME/popterm`（未设置时为 `~/.config/popterm`），macOS 是
`~/Library/Application Support/popterm`；`--config` 和 `POPTERM_CONFIG`
只改变配置文件位置，不改变脚本目录。环境里连 `HOME`/`XDG_CONFIG_HOME`
都拿不到时，脚本退回配置文件所在目录（仍写绝对路径）。启动文件只追加一段
带注释的 `source` 行。新开的标签页或重新打开的 shell 会加载它，已经打开的
shell 需要重启。`sh`/`dash` 等没有可移植的命令钩子，暂不支持，卡片只显示
提示，不提供安装按钮。

### 手动加载片段

不想让 popterm 修改启动文件时，也可以直接粘贴这些片段。fish 要放在配置
文件末尾，这样它会包住已经定义的 `fish_prompt`：

```bash
# ~/.zshrc
source /path/to/popterm/examples/shell-integration/popterm-integration.zsh
```

```bash
# popterm 实际读取的 bash 登录启动文件（见上文）
source /path/to/popterm/examples/shell-integration/popterm-integration.bash
```

```fish
# ~/.config/fish/config.fish
source /path/to/popterm/examples/shell-integration/popterm-integration.fish
```

片段围绕每条交互命令发出四个 OSC 133 事件（提示符开始/结束、命令开始、命令
结束并带上退出码），用 `POPTERM_SHELL_INTEGRATED` 防止在嵌套 shell 里重复注册，
并在不覆盖原有内容的前提下扩展 `PROMPT_COMMAND`（bash）。序列细节见
[`examples/shell-integration/README.md`](../examples/shell-integration/README.md)。

验证方法：安装或加载片段后跑几条能让屏幕滚动的命令（一次构建、一个大目录
列表），再跑一条失败的，比如 `sh -c 'exit 3'`。标记条会显示成一条居中的紧凑
阶梯，每条命令一行，失败那条是红色。悬停能看到 `~` 开头的命令、缩小的输出末尾
和状态，点击会跳过去。

如果 shell 本身已经在发 OSC 133，比如 VS Code 的 shell integration 或 WezTerm、
iTerm2 的脚本，不需要任何片段就能用。
