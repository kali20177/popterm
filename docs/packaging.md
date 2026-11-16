# 打包 popterm

两个脚本都在 `packaging/` 下，产物写进 `dist/`（已被 git 忽略），都支持用
`--no-build` 复用现有构建目录，都不保存任何凭据。`--help` 列出全部参数。

## macOS：`dist/popterm-<version>-macos-<arch>.dmg`

```bash
# 需要的话先在 ./build 里构建 Release，然后 ad-hoc 签名并生成 dmg。
packaging/macos/package.sh

# 复用 release preset 的构建，不重新编译。
packaging/macos/package.sh --no-build --build-dir build

# Developer ID 签名加公证（钥匙串里的 profile 只需建一次）。
xcrun notarytool store-credentials popterm-notary   # 交互式
export POPTERM_CODESIGN_IDENTITY="Developer ID Application: Example (TEAMID1234)"
export POPTERM_NOTARY_PROFILE=popterm-notary
packaging/macos/package.sh
```

脚本做的事：

- 除非给了 `--no-build`，否则用 CMake 和 Ninja 构建 `popterm.app`；
- 把 bundle 复制到暂存目录，旁边放一个 `/Applications` 软链，在那里签名：有
  Developer ID 时用 `codesign --force --options runtime --timestamp`，
  `POPTERM_CODESIGN_IDENTITY` 未设置或为 `-` 时用
  `codesign --force --deep --sign -`；
- 用 `codesign --verify --deep --strict` 校验 bundle；
- 用 `hdiutil create` / `hdiutil verify` 生成并校验压缩 dmg；
- 只有设置了 `POPTERM_NOTARY_PROFILE` 才用
  `xcrun notarytool submit --wait` 提交，stapling 并跑 `spctl --assess`；
  否则会明说产物未经公证；
- 打印最终路径并删掉临时目录。

dmg 里是 `popterm.app` 和一个 `/Applications` 软链。拖进去（或 `cp -R`）即可
安装。bundle 是 `LSUIElement`（菜单栏代理，没有 Dock 图标），目标是 macOS 12+。
`cmake --install build --prefix /Applications` 也能把 `popterm.app` 装到前缀根
目录。

回滚：留着上一个 `popterm.app`（比如改名成 `popterm-previous.app`），需要时换
回去，再跑 `popterm --restart`。`--restart` 让正在运行的实例退出并启动当前
二进制，所以旧进程不会继续执行已经被替换的代码。

## Linux：`dist/popterm_<version>_<arch>.deb`

```bash
sudo apt install dpkg-dev cmake ninja-build pkg-config libfreetype-dev \
    libfmt-dev libx11-dev
packaging/linux/build-deb.sh

# 或复用已有构建
packaging/linux/build-deb.sh --no-build --build-dir build

sudo apt install ./dist/popterm_0.1.0_arm64.deb
```

脚本先搭一个包根，再调 `dpkg-deb --build --root-owner-group`（不用 fakeroot）。
它要求 Linux 和 `dpkg-deb`，缺工具会带着说明直接中止。

默认 `Depends` 按 Debian 12 / Ubuntu 24.04 写，包含 `libfmt9 (>= 9.1)`。更新的
发行版可能把 fmt 的运行时库换成别的包名（例如 `libfmt11`），这时用
`POPTERM_DEB_DEPENDS` 覆盖整条依赖。

| 路径 | 用途 |
|---|---|
| `/usr/bin/popterm` | 二进制 |
| `/usr/share/applications/popterm.desktop` | 桌面条目（`Exec=popterm --toggle`、`NoDisplay=true`），供桌面环境的快捷键绑定用 |
| `/usr/lib/systemd/user/popterm.service` | 图形登录时拉起常驻实例 |
| `/usr/share/doc/popterm/` | README、`examples/config.toml`，有许可证时也会带上 |
| `/usr/share/icons/hicolor/.../apps/popterm.png` | 只在找到图标时安装 |

包不会替你启用 user unit：

```bash
systemctl --user daemon-reload
systemctl --user enable --now popterm.service

# 不用 systemd 时的 XDG autostart 方案：
mkdir -p ~/.config/autostart
cp /usr/share/applications/popterm.desktop ~/.config/autostart/
```

桌面条目执行的是 `popterm --toggle`，所以用它做自启动会在登录时把窗口弹出来。
systemd unit 启动的是静默常驻的实例，希望登录后先安静待命就用它。

然后给 `/usr/bin/popterm --toggle` 绑一个桌面快捷键（GNOME 在「设置 → 键盘 →
自定义快捷键」）。装了桌面条目之后，桌面能读到应用列表的地方也会出现 popterm。

`Depends` 是尽力而为的：`libc6 (>= 2.34)`、`libstdc++6 (>= 12)`、
`libfreetype6 (>= 2.11)`、`libsdl3-0 (>= 3.4)`、`libx11-6`；`Recommends` 默认是
`fonts-dejavu-core, fonts-noto-color-emoji`。Debian 12 和 Ubuntu 22.04 都没打包
SDL3，需要装 backport 或静态链接 SDL3。包名不一致时用
`POPTERM_DEB_DEPENDS`、`POPTERM_DEB_RECOMMENDS`、`POPTERM_DEB_MAINTAINER`
覆盖。默认维护者是占位值，分发前记得改。

图标：脚本会安装 `packaging/linux/popterm.png` / `.svg` 或 `$POPTERM_ICON`
指向的文件（存在时），并在桌面条目里加 `Icon=popterm`。没有图标就不写这个键，
包照样能用。如果构建机装了 `libdbus-1-dev`，二进制会链接 `libdbus-1.so`，这时
应该往 `POPTERM_DEB_DEPENDS` 里补 `libdbus-1-3`；不补只是托盘在缺该库的系统上
不可用，其他功能不受影响。见 [dependencies.md](dependencies.md)。

回滚：留着上一个 `.deb`（apt 也会在 `/var/cache/apt/archives` 里保留旧版本直到
清理），显式安装它：
`sudo apt install ./popterm_<old-version>_<arch>.deb`，然后跑
`popterm --restart`。配了 apt 仓库的话，`sudo apt install popterm=<version>`
就是同一件事。

## apt 仓库草图

这不是脚本，而是发布主机需要的样子；`reprepro` 和 `aptly` 都行。仓库签名密钥只
生成一次，然后用 HTTPS 提供 pool：

```bash
# 在发布主机上，一次性的：
reprepro -b /srv/apt/popterm init stable
gpg --full-generate-key       # 仓库签名密钥，然后导出

# 每次发布：
reprepro -b /srv/apt/popterm includedeb stable dist/popterm_0.1.0_arm64.deb
reprepro -b /srv/apt/popterm export stable
# 用 nginx/S3/rsync 把 /srv/apt/popterm 发布到 HTTPS。客户端再添加：
#   deb [signed-by=/usr/share/keyrings/popterm.gpg] https://apt.example.invalid/popterm stable main

# aptly 版本：
#   aptly repo create -distribution=stable -component=main popterm
#   aptly repo add popterm dist/popterm_0.1.0_arm64.deb
#   aptly publish repo -gpg-key=<key-id> popterm
```

签名的 `Release`/`InRelease` 元数据、托管的 keyring，以及用于签名的凭据，都属于
发布基础设施，不在本仓库里。

## 自动更新（Sparkle，可选，未集成）

popterm 不链接 [Sparkle](https://sparkle-project.org/)，也不提供 appcast。以后要
接的话需要：

- 一个 HTTPS appcast 源，以及 `packaging/macos/Info.plist.in` 里的 `SUFeedURL`
  和 `SUPublicEDKey`（仅 release 构建）；
- Developer ID 签名并公证的发布包，每个更新包再用 Sparkle 的 EdDSA 密钥签名
  （`generate_appcast`）；
- `Sparkle.framework` 嵌进包里，和应用一起签名、一起公证；
- 绝不能让未签名或 ad-hoc 的开发构建指向这个源，也不能在它们里面打开自动更新。

Linux 侧的更新预期走 apt 仓库或用户自己的包管理器，不打算做自更新程序。
