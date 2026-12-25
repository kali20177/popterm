# popterm

一个常驻后台的终端，用全局热键唤出，支持 macOS 与 Debian 系 Linux。一个进程
持有隐藏窗口、每个 tab 一个 PTY，以及一个 Unix socket IPC 端点。按热键唤出，
再按一次收起；配置了失焦隐藏时，切走也会收起。

## 快速开始（macOS）

```bash
brew install sdl3 freetype cmake ninja
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/popterm.app/Contents/MacOS/popterm --config examples/config.toml --show
```

Linux 需要 SDL3 3.4 以上和 C++23 编译器。要装的包和 preset 见
[docs/building.md](docs/building.md)。

## 能力

- 全局热键。macOS 用 Carbon `RegisterEventHotKey`，不需要辅助功能权限；X11 用
  `XGrabKey`；Wayland 用 `org.freedesktop.portal.GlobalShortcuts`（构建时找到
  libdbus-1 时启用该后端，绑定由桌面确认；桌面没有 portal 或用户拒绝时退回桌面
  快捷键）。
- 六种窗口落点和六种登场动画，可以自由组合。
- 基于 libvterm 的终端：256 色与真彩色、宽字符、按字节限制的滚动历史与粘性
  视口、跨软换行搜索、OSC 8 链接、URL 悬停、输入法预编辑、多 tab；一个 tab
  内可以向右/向下分屏，每个窗格有自己的 PTY，支持键盘焦点/调整大小、鼠标拖
  分隔线和放大单个窗格。
- OSC 52 剪贴板、kitty 键盘协议子集（flag 1）与 modifyOtherKeys 第 2 级，
  新 tab/分屏继承当前目录，OSC 9/777 桌面通知，以及九项右键菜单。
- Kitty 与 sixel 图片（有明确的协议子集），以及 OSC 133 命令标记条。
- 直接读取 Alacritty、Windows Terminal、iTerm2 的主题文件；设置面板里的改动
  即时生效。
- 文字按显示器像素密度渲染，带 CJK 和 emoji 回退链；终端字体与设置面板字体
  可以分别配置。
- 更新检查：读取 Release 附带的 `update.json`，默认每天自动检查（可关闭），设置
  面板、托盘和 `--check-update` 可手动触发；macOS 显示新版本并打开发布页，
  Linux 在 deb 安装的 Ubuntu 22.04/24.04/26.04 amd64 上下载、校验 `sha256`、
  通过 `pkexec apt-get` 安装并自动重启。

没做的部分也照实列出：bidi 与跨字素簇整形、完整的 kitty 图形协议、窗格
swap/跨 tab 移动/布局持久化、Wayland layer-shell、签名发布产物、更新清单签名、
macOS 自动安装、apt 仓库。详见
[docs/limitations.md](docs/limitations.md)。

## 文档

| 文档 | 内容 |
|---|---|
| [docs/usage.md](docs/usage.md) | 命令、按键、设置面板、Wayland、shell 集成 |
| [docs/configuration.md](docs/configuration.md) | 全部配置键、动画风格、主题、字体 |
| [docs/building.md](docs/building.md) | 依赖、preset、模块与源码布局 |
| [docs/packaging.md](docs/packaging.md) | dmg、deb、apt 草图、自动更新 |
| [docs/limitations.md](docs/limitations.md) | 已知缺口与平台限制 |
| [docs/performance.md](docs/performance.md) | 实测数字与复现方法 |
| [docs/dependencies.md](docs/dependencies.md) | 版本下限与升级检查 |
| [docs/upgrade-strategy.md](docs/upgrade-strategy.md) | 升级与兼容规则 |
| [docs/README.md](docs/README.md) | 完整索引，含规格与设计记录 |

## 开发

```bash
cmake --preset release
cmake --build --preset release -j 8
ctest --preset release
```

`asan` 和 `ubsan` preset 带 sanitizer，用法相同。提交前至少跑
`ctest --preset release`；改动涉及 PTY、IPC、配置解析或渲染时，再跑
`ctest --preset asan`。

模块分层、preset 和源码布局在 [docs/building.md](docs/building.md)。不能松动的
不变式，以及依赖只能向下的规则，在 [AGENTS.md](AGENTS.md)。
