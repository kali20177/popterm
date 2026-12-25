# 打包 popterm

两个脚本都在 `packaging/` 下，产物写进 `dist/`（已被 git 忽略），都支持用
`--no-build` 复用现有构建目录，都不保存任何凭据。`--help` 列出全部参数。

`.github/workflows/release.yml` 在 `v*` tag 上构建并发布可下载的 dmg/deb；在
main 上手动触发只构建和打包，不发 Release。安装说明模板是
`packaging/RELEASE_NOTES.md`，见本页最后的 GitHub Release 一节。

## macOS：`dist/popterm-<version>-macos-<arch>.dmg`

先装打包工具：

```bash
brew install dylibbundler
```

```bash
# 需要的话先在 ./build 里构建 Release，然后打库、ad-hoc 签名并生成 dmg。
packaging/macos/package.sh

# 复用 release preset 的构建，不重新编译。
packaging/macos/package.sh --no-build --build-dir build

# 只在本机测试：不打包动态库，产物仍然依赖构建机的 Homebrew 路径。
packaging/macos/package.sh --no-bundle

# Developer ID 签名加公证（钥匙串里的 profile 只需建一次）。
xcrun notarytool store-credentials popterm-notary   # 交互式
export POPTERM_CODESIGN_IDENTITY="Developer ID Application: Example (TEAMID1234)"
export POPTERM_NOTARY_PROFILE=popterm-notary
packaging/macos/package.sh
```

脚本做的事：

- 除非给了 `--no-build`，否则用 CMake 和 Ninja 构建 `popterm.app`；
- 把 bundle 复制到暂存目录，旁边放一个 `/Applications` 软链；
- 默认用 `dylibbundler -od -b` 把非系统动态库（SDL3、fmt、FreeType、HarfBuzz
  及其依赖）复制到 `Contents/Frameworks`，把可执行文件和库的安装名改成
  `@executable_path/../Frameworks/...`；`--no-bundle` 跳过这一步；
- 在暂存目录签名：有 Developer ID 时先逐个签 `Contents/Frameworks/*.dylib`，
  再签外层 bundle；`POPTERM_CODESIGN_IDENTITY` 未设置或为 `-` 时用 ad-hoc
  签名；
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

没有 Developer ID 和公证时，dmg 是 ad-hoc 签名。别的 Mac 从浏览器下载后
Gatekeeper 会拦截，需要右键「打开」或

```bash
xattr -dr com.apple.quarantine /Applications/popterm.app
```

不要把 ad-hoc 产物说成已经签名或公证。CI 的 macOS runner 是 Apple Silicon，
发布物是 arm64；Intel Mac 需要自己构建。

回滚：留着上一个 `popterm.app`（比如改名成 `popterm-previous.app`），需要时换
回去，再跑 `popterm --restart`。`--restart` 让正在运行的实例退出并启动当前
二进制，所以旧进程不会继续执行已经被替换的代码。

## Linux：`dist/popterm_<version>_<arch>.deb`

`build-deb.sh` 本地构建默认按动态 SDL3/fmt 打包。GitHub Release 里 Ubuntu
22.04/24.04 的 `.deb` 由 `.github/workflows/release.yml` 从源码构建静态
SDL3/fmt，不需要预装 SDL3；Ubuntu 26.04 的包则链接发行版自带的 SDL3 3.4 和
fmt，SDL3 带 Wayland 后端，原生 Wayland 会话直接走 Wayland，同时保留 X11。

```bash
sudo apt install dpkg-dev cmake ninja-build pkg-config libfreetype-dev \
    libfontconfig-dev libfmt-dev libx11-dev
packaging/linux/build-deb.sh

# 或复用已有构建
packaging/linux/build-deb.sh --no-build --build-dir build

sudo apt install ./dist/popterm_0.0.2_arm64.deb
```

脚本先搭一个包根，再调 `dpkg-deb --build --root-owner-group`（不用 fakeroot）。
它要求 Linux 和 `dpkg-deb`，缺工具会带着说明直接中止。

`build-deb.sh` 的默认 `Depends` 是给动态构建用的，包含
`libsdl3-0 (>= 3.4)` 和 `libfmt9 (>= 9.1)`。22.04/24.04 的静态发布构建用
`ldd` + `dpkg -S` 生成实际依赖，再通过 `POPTERM_DEB_DEPENDS` 覆盖，所以这两个
发布包不需要 libsdl3-0/libfmt9；26.04 的发布包同样从 `ldd` 生成依赖，会带上
发行版的 `libsdl3-0`、`libfmt10` 等运行库。发行版换了运行时库包名时也用这个
变量覆盖整条依赖。

| 路径 | 用途 |
|---|---|
| `/usr/bin/popterm` | 二进制 |
| `/usr/share/applications/popterm.desktop` | 桌面条目（`Exec=popterm --toggle`、`NoDisplay=true`），供桌面环境的快捷键绑定用 |
| `/usr/lib/systemd/user/popterm.service` | 图形登录时拉起常驻实例 |
| `/usr/share/doc/popterm/` | README、`examples/config.toml`，有许可证时也会带上 |
| `/usr/share/icons/hicolor/.../apps/popterm.png` | 默认的 256×256 窗口/应用图标；找不到图标资产时不安装 |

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

动态构建的 `Depends` 是尽力而为的：`libc6 (>= 2.34)`、`libstdc++6 (>= 12)`、
`libfmt9 (>= 9.1)`、`libfreetype6 (>= 2.11)`、`libfontconfig1`、`libsdl3-0 (>= 3.4)`、
`libcurl4`、`libx11-6`、`libwayland-client0`；`Recommends` 默认是
`fonts-dejavu-core, fonts-noto-color-emoji`。
Ubuntu 26.04 的 libcurl 运行库包名是 `libcurl4t64`，发布工作流从 `ldd` 生成依赖
会自动带上；本地动态构建时用 `POPTERM_DEB_DEPENDS` 覆盖。
Debian 12 和 Ubuntu 22.04 都没打包 SDL3，动态构建需要装 backport 或静态链接；
发布工作流对这两个系统走静态链接，Ubuntu 26.04 直接用发行版 SDL3。包名不一致
时用 `POPTERM_DEB_DEPENDS`、`POPTERM_DEB_RECOMMENDS`、`POPTERM_DEB_MAINTAINER`
覆盖。默认维护者是占位值，
分发前记得改。

图标：仓库自带 `packaging/linux/popterm.png`（256×256 PNG）。`build-deb.sh`
默认把它装到 `hicolor/256x256/apps/popterm.png`，并在桌面条目末尾写
`Icon=popterm`；也可以用 `POPTERM_ICON` 指定 PNG/SVG（`.svg` 装到
`hicolor/scalable/apps`）。`cmake --install` 使用相同的候选顺序（先是
`packaging/linux/popterm.{png,svg}`，再是 `assets/popterm.{png,svg}`），同样
写入 `Icon=popterm`。只有在所有候选位置都找不到资产时才跳过图标并不写 `Icon=`，
包照样能用。发布工作流会解包检查每个 Ubuntu `.deb` 都包含
`/usr/share/icons/hicolor/256x256/apps/popterm.png`，且桌面条目有
`Icon=popterm`。

如果构建机装了 `libdbus-1-dev`，动态构建的二进制会链接 `libdbus-1.so`，这时
应该往 `POPTERM_DEB_DEPENDS` 里补 `libdbus-1-3`；发布工作流从 `ldd` 生成依赖，
会自动包含。不补只是托盘在缺该库的系统上不可用，其他功能不受影响。构建机装了
`libwayland-dev` 时二进制会链接 `libwayland-client.so`，对应运行时包是
`libwayland-client0`，默认 `Depends` 已包含。见 [dependencies.md](dependencies.md)。

回滚：留着上一个 `.deb`（apt 也会在 `/var/cache/apt/archives` 里保留旧版本直到
清理），显式安装它：
`sudo apt install ./popterm_<old-version>_<arch>.deb`，然后跑
`popterm --restart`。配了 apt 仓库的话，`sudo apt install popterm=<version>`
就是同一件事。

## GitHub Release

`.github/workflows/release.yml`：

- `v*` tag：构建 macOS arm64 的 dmg 和 Ubuntu 22.04/24.04/26.04 的 deb；所有
  构建作业都成功后才用 `gh release create` 发布。
- `workflow_dispatch`：在选中的分支上跑同样的构建和打包，但不发 Release，用来
  在打 tag 前验证打包链路。

资产名是 `popterm-<version>-macos-arm64.dmg`、
`popterm_<version>_amd64_ubuntu22.04.deb`、
`popterm_<version>_amd64_ubuntu24.04.deb` 和
`popterm_<version>_amd64_ubuntu26.04.deb`。安装说明模板是
`packaging/RELEASE_NOTES.md`。发布物没有 Developer ID 签名和公证，macOS 首次
运行需要 Gatekeeper 放行；Ubuntu 22.04/24.04 包静态链接 SDL3/fmt，按 X11
构建，Wayland 会话走 XWayland；Ubuntu 26.04 包链接发行版 SDL3/fmt，启用
Wayland 后端并保留 X11。

## 更新清单 `update.json`

正式 Release 除 dmg/deb 外还上传 `update.json`，应用默认从
`https://github.com/kali20177/popterm/releases/latest/download/update.json`
读取。`packaging/release-manifest.py` 在发布作业里根据实际构建产物生成它，
`publish` 作业再把清单与安装包一起交给 `gh release create`；缺少任一预期产物
会失败，不会发出残缺清单。预发布 tag 不发布也不生成清单。

清单字段：

- `schema`：清单格式版本，当前为 `1`。
- `version`、`tag`：`0.0.3` 和 `v0.0.3`。
- `page`、`published_at`：发布页 URL 与生成时间（UTC ISO-8601）。
- `notes`：可选更新说明；仓库根有 `packaging/UPDATE_NOTES.md` 时写入其中内容，
  否则为空字符串。
- `assets`：每项含 `platform`、`arch`、`distro`、`release`、`name`、`url`、
  `sha256`、`size`。macOS 资产为 `macos` / `arm64`，`distro` 和 `release`
  为空；Linux 资产为 `linux` / `amd64` / `ubuntu` / `22.04`、`24.04` 或 `26.04`。

清单生成器只接受这四个预期资产，用 `sha256` 和字节大小描述每个文件；资产 URL
指向对应 tag 的 Release 下载地址。

## apt 仓库草图

这不是脚本，而是发布主机需要的样子；`reprepro` 和 `aptly` 都行。仓库签名密钥只
生成一次，然后用 HTTPS 提供 pool：

```bash
# 在发布主机上，一次性的：
reprepro -b /srv/apt/popterm init stable
gpg --full-generate-key       # 仓库签名密钥，然后导出

# 每次发布：
reprepro -b /srv/apt/popterm includedeb stable dist/popterm_0.0.2_arm64.deb
reprepro -b /srv/apt/popterm export stable
# 用 nginx/S3/rsync 把 /srv/apt/popterm 发布到 HTTPS。客户端再添加：
#   deb [signed-by=/usr/share/keyrings/popterm.gpg] https://apt.example.invalid/popterm stable main

# aptly 版本：
#   aptly repo create -distribution=stable -component=main popterm
#   aptly repo add popterm dist/popterm_0.0.2_arm64.deb
#   aptly publish repo -gpg-key=<key-id> popterm
```

签名的 `Release`/`InRelease` 元数据、托管的 keyring，以及用于签名的凭据，都属于
发布基础设施，不在本仓库里。

## 自动更新

应用默认从 `update.json` 检查更新：常驻实例启动并就绪后（首次呈现画面后，或
隐藏启动的首个空闲轮次后）至少等 30 秒才发起自动检查；状态文件里上次成功检查
不足 24 小时时等到满 24 小时再查，没有记录或已超过 24 小时时就绪 30 秒后检查。
成功检查后每 24 小时一次，失败只写日志并按约 30 分钟起步、上限 24 小时的退避
重试；`[update] check = false` 关闭自动检查，
手动检查、设置面板和 `popterm --check-update` 仍可用。检查在后台线程执行，不
阻塞终端输入或启动基准。`[update] url` 可指向 HTTPS 镜像或代理。设置面板的
「更新」页显示当前版本、上次检查时间、状态、更新说明和发布页入口。

- **macOS**：只检查、显示版本与说明，并通过「打开发布页」在浏览器打开 GitHub
  Release；不下载、不替换 `.app`，也不链接 [Sparkle](https://sparkle-project.org/)。
  发布物没有 Developer ID 签名和公证，清单也没有签名。
- **Linux**：只有当前可执行文件由 dpkg 包 `popterm` 拥有、`/etc/os-release` 精确
  匹配 Ubuntu 22.04/24.04/26.04、架构为 amd64 且清单里有对应 deb 时，才显示
  「下载并安装」。点击后下载到 `$XDG_CACHE_HOME/popterm/update/`（默认
  `~/.cache/popterm/update/`），按清单校验大小和 `sha256`，再执行
  `pkexec apt-get install -y <deb>`；`pkexec` 缺失、授权取消或安装失败时保留 deb
  并显示手动安装命令，不自动改用 `sudo`。成功后启动
  `/usr/bin/popterm --restart --hide`（原实例由 `POPTERM_CONFIG` 指定配置时一并传
  `--config`），旧实例退出，新常驻实例保持隐藏。
  其他发行版、架构和开发构建只显示原因与发布页入口。

首版信任边界只有 HTTPS 加清单 `sha256` 完整性校验，不是发布签名；清单和安装包
目前都没有密码学签名，不能据此声称发布物已签名或已公证。状态文件保存上次成功
检查时间、已知版本、发布页、说明和选中的 Linux 资产（Linux 在
`$XDG_STATE_HOME/popterm/`，macOS 在 `~/Library/Application Support/popterm/`）。
