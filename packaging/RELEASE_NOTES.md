## 安装

### macOS（Apple Silicon）

下载 `popterm-*-macos-arm64.dmg`，打开后把 `popterm.app` 拖进「应用程序」。

这个包是 ad-hoc 签名，没有 Apple 公证。从浏览器下载后 Gatekeeper 会拦截，
首次运行任选一种方式：

```bash
xattr -dr com.apple.quarantine /Applications/popterm.app
```

或右键点击 `popterm.app`，选择「打开」。需要 macOS 12 或更新版本。

### Ubuntu 22.04 / 24.04

下载与系统版本对应的 `.deb`，然后：

```bash
sudo apt install ./popterm_*_amd64_ubuntu22.04.deb
# 或 ./popterm_*_amd64_ubuntu24.04.deb
```

包内静态链接 SDL3 3.4 和 fmt 9.1，不需要另外安装；仍依赖系统的 FreeType、
X11、D-Bus、ALSA 等库。Linux 包按 X11 构建，Wayland 会话请通过 XWayland
运行（`POPTERM_XWAYLAND=1`）。

安装后可以把桌面快捷键绑到 `popterm --toggle`，或者启用常驻服务：

```bash
systemctl --user daemon-reload
systemctl --user enable --now popterm.service
```

## 说明

- macOS 产物只有 arm64，没有 Developer ID 签名和公证。
- 配置、快捷键、Wayland 行为和已知限制见仓库的 `docs/`。
