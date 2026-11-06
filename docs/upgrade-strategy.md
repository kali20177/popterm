# 升级与更新策略

这份文档回答“装好之后怎么升级”：应用本体、配置、IPC 协议和依赖各自怎么演进，以及失败时怎么回退。

## 现状

| 层 | 已经有的 | 缺口 |
|---|---|---|
| 版本号 | CMake `project(VERSION)` 注入 `POPTERM_VERSION`；Info.plist 使用 bundle 版本（2026-11-06 统一） | 没有 tag/changelog 流程 |
| 配置 | 未知键忽略；`Config::patchFile` 保留注释/未知键 | 没有 schema 版本与迁移链 |
| 主题 | 预设 slug 稳定；16 色 palette；外部主题导入后内联写回 | 删除/重命名预设会破坏旧配置 |
| IPC | 单行命令；`--restart` 先退出旧进程再启动新二进制 | 没有协议版本握手；旧 daemon 会接收新客户端的命令 |
| 依赖 | libvterm vendored；ImGui 固定 tag；见 `dependencies.md` | 没有 CI 矩阵；没有最低版本约束 |
| 分发 | macOS `.app` bundle | 没有签名/公证、`.dmg`、`.deb`、自动更新 |

## 四层升级

### 1. 应用分发

- **版本**：语义化版本，`project(VERSION x.y.z)` 是唯一来源；发布时打 tag 并写 changelog。
- **macOS**：签名 + 公证的 `.dmg`；可选 Sparkle appcast（增量更新）。`LSUIElement` 保持无 Dock 图标。
- **Linux**：`.deb` + apt 仓库；systemd user unit 或 XDG autostart 负责常驻与热键。
- **回退**：保留上一版 `.app`/`.deb`；安装后 `popterm --restart` 让新二进制接管。
- **不要**在运行中的进程里“热替换”二进制：`--show/--toggle` 只会发给旧进程，这是 `--restart` 存在的原因。

### 2. 配置与主题

- 增加 `[app] config_version = 1`（首次写入）。加载时按版本跑迁移链：

  ```cpp
  Config migrate(Config cfg, int from, int to);
  // v1 -> v2: rename/deprecate keys, never repurpose an existing key
  ```

- **只增不改**：新键给默认值；旧键保留读取并 `logWarn("deprecated")`，下个大版本再删。
- 迁移前把原文件备份为 `config.toml.bak`；`patchFile` 继续保留注释/未知键。
- 主题预设 slug **不可重命名**；palette 永远是 16 项；删除预设前先提供别名。

### 3. IPC 协议

- 增加只读命令 `hello`，返回 `popterm <version> protocol <n>`。
- 客户端在 `--show/--toggle/--settings/--reload` 前先 `hello`；版本不匹配时提示
  `run popterm --restart`，而不是把新命令发给旧 daemon。
- 命令只增不删；未知命令返回错误而不是静默忽略。
- 不把协议版本写进 socket 路径：那会让新旧实例同时存在，破坏单实例语义；握手更可控。

### 4. 依赖

见 [`dependencies.md`](dependencies.md)。原则：版本固定、升级有检查清单、libvterm vendored、ImGui 固定 tag、CI 覆盖 macOS + 两个 Debian 系发行版。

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
| P1a（已完成） | IPC `hello` 握手（protocol 1） | 旧 daemon 只回 `ok` 时 `--show/--toggle/--settings/--reload` 提示 `--restart`；`quit/hide` 不受影响 |
| P1b | `[app] config_version` + 迁移骨架 | 旧配置可加载并迁移；迁移前备份 `config.toml.bak` |
| P2 | CI 矩阵；签名/公证 + `.dmg`/`.deb`；可选 Sparkle | 三平台构建通过；安装包可回退 |
