# 升级与更新策略

这份文档回答“装好之后怎么升级”：应用本体、配置、IPC 协议和依赖各自怎么演进，以及失败时怎么回退。

## 现状

| 层 | 已经有的 | 缺口 |
|---|---|---|
| 版本号 | CMake `project(VERSION)` 注入 `POPTERM_VERSION`；Info.plist 使用 bundle 版本 | 没有 tag/changelog 流程 |
| 配置 | 未知键忽略；`Config::patchFile` 保留注释/未知键；`[app] config_version` + 迁移链（P1b） | 迁移链目前只有 v0 → v1 基线步骤 |
| 主题 | 预设 slug 不可变；别名表 + `[theme] name` 加载时归一/弃用警告；16 色 palette；外部主题导入后内联写回 | 生产表暂无真实旧拼写（机制已就绪） |
| IPC | 单行命令 + `hello` 握手（protocol 3，握手携带实际加载的配置路径；命令可用 tab 后附十六进制 Wayland activation token）；`--restart` 先退出旧进程再启动新二进制 | `hide/quit` 故意不握手（旧 daemon 仍可关闭/隐藏） |
| 依赖 | libvterm vendored；ImGui 固定到 commit；SDL3/FreeType/HarfBuzz 有配置期版本门槛，见 `dependencies.md` | CI 只覆盖 macOS 与 Ubuntu 22.04/24.04 的构建和 ctest |
| 分发 | macOS `.app` bundle；`packaging/macos/package.sh` 产出 `.dmg`（ad-hoc 或 Developer ID 签名，可选公证）；`packaging/linux/build-deb.sh` 产出 `.deb`（desktop 文件 + systemd user unit）；Release 附带 `update.json`，应用内可检查更新，Linux 可下载校验并安装 | 真实签名/公证与 apt 仓库需要发布凭据/基础设施；更新清单没有签名 |

## 四层升级

### 1. 应用分发

- **版本**：语义化版本，`project(VERSION x.y.z)` 是唯一来源；发布时打 tag 并写 changelog。
- **macOS**：签名 + 公证的 `.dmg`；应用内只检查 `update.json` 并打开 GitHub 发布页，不下载或替换 `.app`。Sparkle 或签名 appcast 仍未集成。`LSUIElement` 保持无 Dock 图标。
- **Linux**：`.deb` + apt 仓库；systemd user unit 或 XDG autostart 负责常驻与热键。应用内更新在 deb 安装的 Ubuntu 22.04/24.04/26.04 amd64 上下载清单里的 deb、校验 `sha256`，通过 `pkexec apt-get` 安装并自动重启。
- **回退**：保留上一版 `.app`/`.deb`；安装后 `popterm --restart` 让新二进制接管。
- **不要**在运行中的进程里“热替换”二进制：`--show/--toggle` 只会发给旧进程，这是 `--restart` 存在的原因。
- **打包**：`packaging/macos/package.sh` 生成
  `dist/popterm-<version>-macos-<arch>.dmg`（`.app` + `/Applications` 软链）。
  未设置 `POPTERM_CODESIGN_IDENTITY` 时 ad-hoc 签名；设置后才用 Developer ID
  签名。`POPTERM_NOTARY_PROFILE` 设置后才提交 `notarytool`、staple 并
  `spctl --assess`。`packaging/linux/build-deb.sh` 生成
  `dist/popterm_<version>_<arch>.deb`，包含 `/usr/bin/popterm`、desktop 文件、
  systemd user unit 和文档。完整命令、环境变量与 apt 仓库草图见
  `docs/packaging.md`。
- **应用内更新**：每个正式 Release 发布 `update.json`，应用默认每天检查一次，
  `popterm --check-update`、设置面板和托盘也可手动触发。首版信任边界只有 HTTPS
  加清单 `sha256` 完整性校验，不是发布签名；清单和安装包都没有密码学签名。细节见
  `docs/packaging.md`。

### 2. 配置与主题

- `[app] config_version` 是配置文件格式版本，当前 `kConfigVersion = 1`
  （`src/app/Config.h`）。没有这个键的旧文件按 **v0** 处理。
- 加载顺序（`Config::load`）：

  1. 逐行解析；`config_version` 与普通键一样读取。缺省时按 v0 处理；
     键存在但值无法解析（包括空值/缺 `=`）时保留解析 warning，并按**当前版本**
     处理：这是笔误而不是旧文件，因此不触发 `legacy` 备份/迁移。
  2. 文件版本 < 当前版本：先把**原始字节**（含 BOM、CRLF）写到 `<path>.bak`
     （覆盖旧备份，info 日志记录备份路径），再跑迁移链。迁移成功后用
     `Config::patchFile` 把 `app.config_version = <当前版本>` 写回原文件
     （保留注释/未知键），因此下一次加载不会再迁移或覆盖备份；写回失败只
     `logWarn`，不影响启动。
  3. 迁移链是 `Result<Config> migrateConfig(Config cfg, int from, int to)`
     （`src/app/Config.cpp`）：每个版本一个步骤，v0 → v1 是基线步骤，不改名、
     不删键。步骤必须幂等，只能重命名或标记弃用，**不能改变已有键的含义**。
     成功后 `configVersion` 置为当前版本；只有倒序迁移（钳制后 `from > to`）
     返回 Err，越界版本被钳到 `[0, kConfigVersion]`。
  4. 文件版本 > 当前版本：在 `ConfigLoadResult::warnings` 里记一条 warning
     （App 以 `logWarn` 输出），尽力加载有效键；不降级、不迁移、不备份。
  5. 备份、迁移或版本写回失败只 `logWarn`，终端照常启动。只有“文件存在但读不了”
     （目录、权限拒绝）让 `Config::load` 返回 Err，App 记录后仍用默认值启动。

- **弃用键**：schema 行上的 `deprecatedSince` / `deprecatedMessage` 让键继续可读；
  每次加载对每个键只警告一次（重复行不会刷屏）。`Config::load` 接收
  `ConfigDeprecation` 列表的重载可以不改共享表就给某个键加弃用标注，供测试和特殊
  调用方使用。
- **只增不改**：新键给默认值；旧键保留读取并警告，下个大版本再删。
- `Config::diff` 只按值比较：加载时已迁移到当前版本的文件，`configVersion`
  已经等于当前值，因此不会因为“缺版本号”被重复写回；显式版本不同的 `Config`
  （例如测试构造的 v0 对象）仍会输出 `app.config_version`。`patchFile` 继续
  保留注释/未知键。
- 主题预设 slug **不可重命名**；palette 永远是 16 项，`[theme] palette` 的
  解析/保存也只使用前 16 项：多余项忽略并 `logWarn`，不会写进 256 色槽位。
  重命名或删除预设前，先在 `src/core/Theme.cpp` 的 `kThemePresetAliases` 里加一条
  `{旧拼写, 现存 slug, deprecated}` 别名：

  1. `findThemePreset` 和 `canonicalThemePresetSlug` 都会把别名解析到目标预设，
     大小写/空格/下划线归一行为不变；目标必须是现有 slug（`tests/test_theme.cpp`
     校验目标存在且 slug 唯一）。
  2. `Config::load` 读取 `[theme] name` 时把 `cfg.themeName` 归一成规范 slug，
     因此下一次 `diff`/保存写回的是规范值而不是旧拼写。
  3. `deprecated=true` 的别名照常加载，但 loader 会往 `ConfigLoadResult::warnings` 追加一条
     `line N: theme.name '旧拼写' is a deprecated alias for '规范 slug'`
     的 warning（与弃用键同格式，每次加载最多一条）。
  4. 未知拼写保持原行为：只 `logWarn`，不改 `themeName`，下次保存仍写默认主题。

### 3. IPC 协议

- 增加只读命令 `hello`，返回
  `popterm <version> protocol <n>`，protocol 2 起可再跟 ` config <path>`。
  path 是这一行的剩余部分，可以含空格，**不按 token 解析**；没有这个后缀表示
  旧 daemon 或对方未上报配置路径。
- protocol 3 起，会显示窗口的命令可以在 tab 后附带十六进制编码的 Wayland
  activation token（`<command>\t<hex>`）；没有 token 时命令线保持原样，空 token
  不写进 socket。`--toggle/--show/--settings` 客户端读取非空的
  `XDG_ACTIVATION_TOKEN` 随命令发送，daemon 只把它交给激活路径，不写日志、
  不写配置、不持久化。
- daemon 在加载配置之后、socket 开始监听之前调用
  `SingleInstance::setConfigPath()`，`hello` 返回它实际加载的文件。
- 客户端在 `--show/--toggle/--settings/--reload` 前先 `hello`；版本不匹配时提示
  `run popterm --restart`，而不是把新命令发给旧 daemon。
- `--import-theme` 写回配置后先做只读预检
  （`SingleInstance::importReloadDecision`）：daemon 兼容且上报了不同的配置路径时
  不发送 `reload`，并打印两个路径，提示
  `popterm --restart --config <刚写入的路径>`（或让 daemon 改读这个文件）。
  路径一致、或对方没有上报路径时，才走
  `SingleInstance::sendCompatibleCommand` 发送 `reload`（`(reloaded)` 行为不变）。
  协议不匹配时主题已经导入，但只打印对方协议号并提示 `--restart`，不会发送
  `reload`；退出码仍为 0（只有写配置/解析主题失败才返回 1）。
- 配置路径比较用 `SingleInstance::configPathsMatch()`：`weakly_canonical` 归一
  `a`、`./a`、绝对路径以及（文件存在时的）符号链接；不同文件不相等。
- 命令只增不删；未知命令返回错误而不是静默忽略。
- 不把协议版本写进 socket 路径：那会让新旧实例同时存在，破坏单实例语义；握手更可控。
- protocol 1 的旧 daemon 无法上报配置路径，升级到 protocol 2 后需要
  `popterm --restart` 一次；protocol 2 的旧 daemon 或旧客户端在 protocol 3 的
  `hello` 检查处判为不兼容，同样提示 `--restart`。

### 4. 依赖

见 [`dependencies.md`](dependencies.md)。原则：版本固定、升级有检查清单、libvterm vendored、ImGui 固定到 commit；升级检查清单要求覆盖 macOS + 两个 Debian 系发行版。CI 矩阵（macOS、Ubuntu 22.04/24.04）会跑构建和 ctest，但实机启动、签名和打包仍要手动执行（见路线图 P2d）。

Linux 托盘是唯一新增的可选构建依赖：`dbus-1`（`libdbus-1-dev`）由 configure 可选探测，
缺失时 `LinuxTray.cpp` 编译为无操作后端，二进制照常启动。升级后是否出现托盘图标取决于
构建机是否装了开发包，不影响 `--restart`、配置或 IPC 协议；宿主重启后 SNI 会重新注册。

## 性能回归

`tools/bench-startup.sh` 是冷启动的回归检查。每次运行用独立 `TMPDIR` + 一份
`examples/config.toml` 临时拷贝启动 `--show`，解析 `POPTERM_BENCH=1` 的
`bench:` 行，在首帧/提示符出现后通过正常 IPC `--quit` 退出，并回收临时目录：

```bash
tools/bench-startup.sh --runs 5
tools/bench-startup.sh --warmup 1 --runs 10 --binary build/popterm.app
```

基线、阶段含义和本机实测值见 [`performance.md`](performance.md)。它不进入 ctest
（时序测试在 CI/共享机器上会抖动）；升级后对比 `first frame`、`sdl-init`、
`ipc+hotkey` 的中位数，任一阶段回退超过 10% 需要解释。重建后的首跑包含冷页缓存
和签名校验，用 `--warmup 1` 取稳定值；`--keep-logs <dir>` 保留每次运行的日志。

## 兼容性规则（写进 review checklist）

1. 配置键只增不删；删除前至少一个大版本保留 deprecated 读取。
2. 主题预设 slug、`[theme] name` 的取值不可复用。
3. IPC 命令只增不减；新增命令必须能被旧 daemon 以“未知命令”拒绝。
4. 二进制升级必须换进程（`--restart`）；不要假设 `--show` 会加载新代码。
5. 任何会改变磁盘格式的改动（config、theme 文件、未来的 session 恢复）都要带版本号 + 迁移函数。

## 路线图

| 优先级 | 事项 | 验收 |
|---|---|---|
| P0（已完成） | 版本号单一来源；依赖清单 | `--version`、Info.plist、CMake 一致；`docs/dependencies.md` 存在 |
| P1a（已完成） | IPC `hello` 握手（protocol 2，携带配置路径） | 旧 daemon 只回 `ok` 或 protocol 1 时 `--show/--toggle/--settings/--reload` 提示 `--restart`；`quit/hide` 不受影响；`--import-theme` 的 reload 走同一门控，且 daemon 配置路径不同时只报告两个路径、不发送 `reload` |
| P1b（已完成） | `[app] config_version` + 迁移链 | 无版本号/旧版本配置先备份 `config.toml.bak` 再迁移到 v1，并把 `config_version` 写回原文件（下一次不再备份）；新版本文件只警告并尽力加载；无法解析的版本值保留 warning、按当前版本处理且不备份；弃用键每次加载警告一次 |
| P2a（已完成） | 打包脚本：macOS `.dmg`（ad-hoc/Developer ID 签名，可选公证）；Linux `.deb` + desktop 文件 + systemd user unit | `packaging/macos/package.sh`、`packaging/linux/build-deb.sh` 存在且 `bash -n` 通过；本机可用 ad-hoc 签名产出 dmg 并通过 `hdiutil verify`；`docs/packaging.md` 有完整命令 |
| P2b（需要发布凭据/基础设施） | Developer ID 签名 + 公证；apt 仓库（reprepro/aptly） | 用真实 Developer ID 和 notarytool profile 产出通过 `spctl --assess` 的 dmg；apt 仓库可被 `apt install` |
| P2c（可选，暂缓） | Sparkle 自动更新与清单签名 | 有签名 appcast 与 `SUPublicEDKey`，更新包经 EdDSA 签名；未签名开发构建不自动更新 |
| P2e（已完成） | 应用内更新检查与 Linux deb 更新 | 正式 Release 发布 `update.json`；`popterm --check-update`、设置面板、托盘和自动调度共用同一检查核心；Linux 精确匹配的 Ubuntu deb 安装可下载、校验 `sha256`、`pkexec apt-get` 安装并自动重启；macOS 只打开出版页 |
| P2d（已配置） | CI 矩阵 | `.github/workflows/ci.yml` 在 macOS、Ubuntu 22.04、Ubuntu 24.04 上构建并跑 ctest；以首次远端运行通过为准 |
| P3（部分完成） | Wayland 降级链：能力位 + 启动提示 + DE 快捷键 + XWayland 开关 | Wayland 启动日志给出 layer-shell/portal/`popterm --toggle` 指引；`POPTERM_XWAYLAND=1` 在 `SDL_Init` 前强制 x11 并走现有 X11 路径；GlobalShortcuts portal 已实现，`wlr-layer-shell` 仍待实现 |
