# 依赖清单与升级流程

popterm 的目标是“单二进制 + 少量系统库”，所以依赖升级必须可重复、可回滚，不能靠“本机能编过”。

## 固定版本

| 依赖 | 版本 | 来源 | 说明 |
|---|---|---|---|
| SDL3 | ≥ 3.4 | 系统 / Homebrew / 发行版 | 窗口、渲染、IME、剪贴板、应用元数据与窗口图标（`SDL_SetAppMetadata` / `SDL_LoadPNG`） |
| FreeType | ≥ 2.5.0 | 系统 / Homebrew | 字形光栅化、彩色 emoji；`FT_LOAD_COLOR` / `FT_PIXEL_MODE_BGRA` 自 2.5 起 |
| fmt | ≥ 9.1 | 系统 / Homebrew / 发行版 | 日志格式化；`fmt::format_string` 提供编译期格式串检查 |
| HarfBuzz | ≥ 2.6（**可选**） | 系统 / Homebrew | 字素簇整形；缺失时退回 FreeType 分层，构建与测试照常 |
| Xlib | 系统版本（仅 Linux） | 系统 | 全局热键 |
| libvterm | **0.3.3** | vendored `third_party/libvterm` | 解析器 + 参考 screen；`VTERM_VERSION_*` 在 `include/vterm.h` |
| Dear ImGui | **v1.93.0**（`c1aaac65`） | FetchContent，Gitee 镜像 `kali_mufasa/imgui` | 仅设置面板；`GIT_TAG` 固定到 commit（tag 可移动），离线用 `-DFETCHCONTENT_SOURCE_DIR_IMGUI=...` |
| CMake | ≥ 3.24 | 系统 | 构建系统；FetchContent |
| 编译器 | GCC 12+ / Clang 16+ / AppleClang 15+ | 系统 | `std::expected`、`std::jthread`、`std::string::contains` |

## 配置期强制检查

版本下限不是只写在文档里：`cmake` 配置阶段会校验，缺失或过旧直接 `FATAL_ERROR`，并打印平台安装提示（macOS 用 brew，Debian/Ubuntu 用 apt 或源码构建）。修改版本时 `docs/building.md`、本文件、`cmake/Dependencies.cmake` 与 `third_party/CMakeLists.txt` 必须同步。

| 依赖 | 下限 | 检查位置 / 方式 |
|---|---|---|
| SDL3 | 3.4 | `cmake/Dependencies.cmake`：先 `find_package(SDL3 3.4 CONFIG QUIET)`（`SDL3::SDL3`），失败再 `pkg_check_modules(SDL3 ... "sdl3>=3.4")` |
| FreeType | 2.5.0 | `cmake/Dependencies.cmake`：先 `find_package(Freetype 2.5.0)`，失败再 `pkg_check_modules(FREETYPE ... "freetype2>=2.5.0")`；随后用 `cmake/HeaderVersion.cmake` 解析 `freetype/freetype.h` 的 `FREETYPE_MAJOR/MINOR/PATCH`。upstream/Homebrew 的 `freetype2.pc` 版本是 libtool 版本（2.15.0 报 26.7.20），单靠 pkg-config 无法拒绝 2.4，所以两者都查 |
| fmt | 9.1 | `cmake/Dependencies.cmake`：先 `find_package(fmt 9.1 CONFIG QUIET)`（`fmt::fmt`），失败再 `pkg_check_modules(FMT ... "fmt>=9.1")`。9.1 与 Debian 12 / Ubuntu 24.04 的发行版版本一致；更老的发行版需要从源码构建 |
| libvterm | 0.3.x | `third_party/CMakeLists.txt`：用 `cmake/HeaderVersion.cmake` 解析 vendored `third_party/libvterm/include/vterm.h` 的 `VTERM_VERSION_MAJOR/MINOR/PATCH` |
| Dear ImGui | 1.93.0 | `third_party/CMakeLists.txt`：FetchContent 后解析 `${imgui_SOURCE_DIR}/imgui.h` 的 `IMGUI_VERSION_NUM >= 19300`，离线 `-DFETCHCONTENT_SOURCE_DIR_IMGUI` 同样受检 |
| CMake | 3.24 | 根 `CMakeLists.txt`：`cmake_minimum_required(VERSION 3.24)` |
| 编译器 | GCC 12+ / Clang 16+ / AppleClang 15+ | `cmake/CompilerChecks.cmake`：比较 `CMAKE_CXX_COMPILER_ID` / `CMAKE_CXX_COMPILER_VERSION` |

可选探测不进入上表：Linux 上的 `dbus-1` 为托盘、桌面通知和 GlobalShortcuts portal
热键提供可选后端（`src/platform/CMakeLists.txt` 里的
`pkg_check_modules(DBUS QUIET IMPORTED_TARGET dbus-1)`），找到与否都继续 configure；
`tests/test_platform.cpp` 不依赖 D-Bus，平台测试在没有会话总线的环境里照常运行。X11 则是
硬依赖：`LinuxPlatform.cpp` 无条件包含 Xlib，`src/platform/CMakeLists.txt` 使用
`find_package(X11 REQUIRED)`，避免 configure 通过后编译才失败。

HarfBuzz 同样只是可选探测，不影响 configure 结果：`cmake/Dependencies.cmake` 先尝试
`find_package(harfbuzz 2.6 CONFIG QUIET)`（`harfbuzz::harfbuzz`），失败再
`pkg_check_modules(HARFBUZZ QUIET IMPORTED_TARGET "harfbuzz>=2.6")`。找到时链接对应
target 并定义
`POPTERM_HAVE_HARFBUZZ=1`，`FontProvider::shapeCluster()` 用
`hb_ft_font_create_referenced()` 复用 FreeType 的 face 对单个字素簇做整形；未找到时同一
段代码返回 false，渲染器退回 FreeType 分层（基字按自身 bearing 绘制，零宽组合符叠加在
同一格原点）。2.6.0 是 `hb_ft_font_create_referenced()` 首次出现的版本，因此是版本下限。
`-DPOPTERM_WITH_HARFBUZZ=OFF` 可以在装了 HarfBuzz 的机器上强制构建回退路径；配置日志会
打印当前走的是哪一条。`popterm_shaping_tests` 在两种构型下都运行，未编译整形路径时打印
skip 而不是失败。

Kitty/sixel 图形不新增任何依赖：`src/term/Graphics.cpp` 自带标准 base64 解码器和
sixel 解码器，只产出 RGBA8888；SDL 侧只使用现有的 `SDL_CreateTexture` /
`SDL_UpdateTexture`。依赖 libpng/libjpeg 才能解的数据因此被明确拒绝（kitty
`f=100` PNG、文件/共享内存传输、zlib 压缩各记录一次日志后忽略），链接库表保持不变。

## 升级规则

### libvterm（vendored）

1. 替换 `third_party/libvterm` 内容，确认 `include/vterm.h` 的 `VTERM_VERSION_*`。
2. 若源文件列表变化，同步 `third_party/CMakeLists.txt` 的 `POPTERM_VTERM_SOURCES`（显式列表，避免 GLOB 漏编）。
3. 重新构建 `popterm_term_tests`，确认 wide cell、truecolor、scrollback、`sb_pushline4` 行为不变。
4. 在提交信息里写明旧/新版本；不要只改文件不记录版本。
5. 不要改成 submodule：离线构建和单仓库可复现优先。

### Dear ImGui（FetchContent）

1. 改 `third_party/CMakeLists.txt` 的 `GIT_TAG`（固定到 commit hash，不要只写可移动的 tag），同时把镜像 tag 同步到 Gitee。
2. 重新构建 `popterm_ui` / 设置面板相关目标；确认 `ImGui_ImplSDL3` / `ImGui_ImplSDLRenderer3` 后端 API 未破坏。
3. 离线/CI 用 `-DFETCHCONTENT_SOURCE_DIR_IMGUI=/path`，不要在 CI 里依赖 Gitee 可用性。

### SDL3 / FreeType / fmt / Xlib

1. 先改本文件的版本下限和 `docs/building.md` 的安装说明，再改代码；同步更新 `cmake/Dependencies.cmake` 的 `find_package` / `pkg_check_modules` 版本约束（配置期实际执行的是它），X11 的硬依赖检查在 `src/platform/CMakeLists.txt`。
2. 在 macOS（Homebrew）和 Linux（发行版包）各跑一次完整 ctest + 实机启动。
3. 如果用到新的 SDL3 API，确认最低版本仍然满足；否则同步提高本文件、`docs/building.md` 和 CI 镜像版本。

## 可选平台依赖（Wayland 降级、Linux 托盘）

当前构建**不强制**链接以下库；实现对应能力时通过 pkg-config 可选检测，
缺失只会让对应的 `PlatformCapabilities` 位保持 false 或让后端退化为无操作，
不会让 configure 失败：

| 能力 | 需要的库 | 现状 |
|---|---|---|
| wlr-layer-shell 定位 | wayland-client + wlr-layer-shell 协议（`wayland-scanner` 生成头） | 未实现；`LinuxPlatform.cpp` 顶部保留 seam 注释 |
| GlobalShortcuts portal | libdbus-1（`dbus-1`），开发包 `libdbus-1-dev` | 已实现：复用 `src/platform/CMakeLists.txt` 的 `pkg_check_modules(DBUS QUIET IMPORTED_TARGET dbus-1)` 探测；`LinuxGlobalShortcuts.cpp` 始终编入 `popterm_platform_os`，找到时定义 `POPTERM_HAVE_DBUS=1` 启用实现，Wayland 下 `capabilities().hotkey/globalShortcutsPortal=true`，通过私有会话总线连接走 `CreateSession -> BindShortcuts -> Activated`（先向 `org.freedesktop.host.portal.Registry` 登记 `popterm`，失败时沿用调用进程的应用 ID）；异步失败、用户取消或会话总线断开后按 3/6/12/24/30 秒退避自动重试，一轮最多 6 次，状态经 `HotkeyState`/`PortalHotkeyStatus` 和日志可查，`popterm --reload` 可立即重置重试；未找到时同一文件编译为无操作，两个能力位为 false，退回桌面快捷键或 XWayland。**不是必需依赖** |
| Wayland 原生窗口拖动与 token 激活 | `wayland-client`（开发包 `libwayland-dev`）；运行时合成器需提供 `xdg_activation_v1` | 已实现：`src/platform/CMakeLists.txt` 用 `pkg_check_modules(WAYLAND_CLIENT QUIET IMPORTED_TARGET wayland-client)` 探测；找到时编译 `WaylandWindowMove.cpp` 和 `WaylandActivation.cpp`、链接 `PkgConfig::WAYLAND_CLIENT` 并定义 `POPTERM_HAVE_WAYLAND=1`。拖动监听 registry 和 seat capability，即使启动时还没有 seat 也保留监听；在 seat 和 pointer capability 出现时创建私有 `wl_pointer` 记录按下 serial，在拖动阈值后发 `xdg_toplevel.move`；拖动开始前实时读取当前 compositor move 能力，seat 移除后取消拖动，重新出现后恢复。激活部分从 SDL 的 Wayland display/registry 绑定 `xdg_activation_v1`（协议表内置，不依赖 `wayland-protocols` 头），只在目标窗口已有 `wl_surface`/`xdg_surface`/`xdg_toplevel` 后发送 token，延迟映射的子窗口会等待后续循环。未找到 `wayland-client` 时不编译这两个文件，`capabilities().compositorMove=false`、`capabilities().xdgActivation=false`，Wayland 下禁用拖动并退回尽力而为的 `SDL_RaiseWindow`；`xdgActivation` 在构建带该库但合成器缺少 `xdg_activation_v1` 全局对象时同样为 `false`。**不是必需依赖** |
| Linux 托盘（StatusNotifierItem + DBusMenu） | libdbus-1（`dbus-1`），开发包 `libdbus-1-dev` | 已实现：`src/platform/CMakeLists.txt` 用 `pkg_check_modules(DBUS QUIET IMPORTED_TARGET dbus-1)` 探测；找到时链接 `PkgConfig::DBUS` 并定义 `POPTERM_HAVE_DBUS=1`，`LinuxTray.cpp` 编译 SNI 后端；未找到时同一文件编译为无操作后端，日志提示一次，`capabilities().tray=false`。**不是必需依赖**，不安装 DBus 开发包也能正常构建和运行 |
| XWayland 兜底 | 无新增（SDL3 的 x11 后端 + 现有 Xlib） | 已实现：`POPTERM_XWAYLAND=1` 在 `SDL_Init` 前设置 `SDL_HINT_VIDEO_DRIVER="x11,wayland"`，优先选 X11（XWayland），XWayland 不可用时由 SDL 回退到 Wayland 驱动；实际驱动由启动日志和 `decideStartup()` 记录。XGrabKey 在 XWayland 下只在 X11 窗口有焦点时可靠，见 [limitations.md](limitations.md) |

Linux 托盘实现使用会话总线上的
`org.kde.StatusNotifierItem`（对象路径 `/StatusNotifierItem`）、
`com.canonical.dbusmenu`（`/MenuBar`）和
`org.kde.StatusNotifierWatcher`（`RegisterStatusNotifierItem`）。没有 SNI 宿主
（例如未安装 AppIndicator 扩展的 GNOME）时注册失败只记一条 warning，托盘图标不显示，
热键与 `popterm --toggle` 不受影响。当前未实现的部分见 `LinuxTray.cpp` 的
`TODO(linux-tray)`（Attention/Overlay 图标 pixmap、`LayoutUpdated` 等
DBusMenu 信号、watcher 重启后的重新注册）。

打包提示：`packaging/linux/build-deb.sh` 的默认 `Depends` 不包含 dbus
（未启用托盘、通知和 portal 热键的构建不需要它）。若构建机装了
`libdbus-1-dev`、二进制因此链接了 `libdbus-1.so`，Debian 系发行版上应在
`POPTERM_DEB_DEPENDS` 里补上 `libdbus-1-3`（或确认目标系统已安装）；不补会让
托盘、桌面通知和 Wayland portal 热键在缺少该库的系统上不可用，不影响其他功能。
Wayland 拖动同理：构建机找到 `wayland-client` 时二进制会链接
`libwayland-client.so`，本地动态 `.deb` 的默认 `Depends` 已包含
`libwayland-client0`；发布工作流用 `ldd` 加 `dpkg -S` 自动推导实际库包。macOS
构建不涉及这些依赖。

## 升级检查清单

- [ ] `cmake --build --preset release` 与 `cmake --build --preset asan`
- [ ] `ctest --preset release` 与 `ctest --preset asan` 全绿（含
      `popterm_shaping_tests`；有/无 HarfBuzz 两种构型都要跑）
- [ ] `./build/popterm_bench_pty` 无失败、无残留进程
- [ ] 实机 `--restart` 后能弹出并退出（`--quit`）
- [ ] 更新本文件的版本表
- [ ] 提交信息写明依赖名与旧/新版本

## CI

`.github/workflows/ci.yml` 覆盖 macOS、Ubuntu 22.04、Ubuntu 24.04 的 release
构建与 ctest。CI 额外安装的 CMake、SDL3、fmt 版本固定在 workflow 的 `env` 里：
升级本文件的版本表时，必须同步改那里。Ubuntu 的两个版本都没有 SDL3 3.4，
CI 从源码安装；22.04 还从源码补 CMake 和 fmt。Dear ImGui 在 CI 里用
`-DFETCHCONTENT_SOURCE_DIR_IMGUI` 绕开 Gitee。Debian 12、签名、公证和 `.deb`
安装不在 CI 范围内。具体步骤见 [building.md](building.md)。
