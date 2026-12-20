# AGENTS.md

## 项目

popterm 是 macOS 和 Debian 系 Linux 上的常驻热键终端。使用 C++23、SDL3、
FreeType、fmt 和 vendored libvterm，HarfBuzz 可选。常驻进程持有隐藏的 SDL 窗口、
每个 tab 一个 PTY 会话，以及 Unix socket IPC 端点。

## 构建与测试

- 依赖版本和配置期检查见 `docs/dependencies.md`。
- 构建配置统一走 preset，不要在命令行另加一套编译选项（例如手写
  `-DCMAKE_CXX_FLAGS=...`）。需要新配置时改 `CMakePresets.json`，不要只留一次性的
  `-D` 参数。

  ```bash
  cmake --preset debug     # build-debug/
  cmake --preset release   # build/，打包默认目录
  cmake --preset asan      # build-asan/，ASan + UBSan
  cmake --preset ubsan     # build-ubsan/

  cmake --build --preset release -j 8
  ctest --preset release
  ```

- 测试不需要显示器。SDL 相关测试使用 dummy video driver；整个测试无法运行时
  返回 77，CTest 记为 SKIPPED。
- `-DBUILD_TESTING=OFF` 跳过测试程序，但仍构建 `popterm_bench_pty`、`popterm_bench_wake` 和 `popterm_bench_scrollback`。
- 没有签名、公证和 apt 仓库凭据时，不要声称已经验证过 `.dmg` 签名、公证、
  `.deb` 安装或 apt 仓库。
- 性能数字以 `docs/performance.md` 为准。改数字前先在同一台机器上测，并保留
  测法。
- 提交前至少跑 `ctest --preset release`。改动 PTY、IPC、配置解析或渲染时，
  再跑 `ctest --preset asan`。
- CI（`.github/workflows/ci.yml`）在 macOS、Ubuntu 22.04、Ubuntu 24.04 上构建并
  跑 release 测试；提交前仍要自己跑 `ctest --preset release`，不要把 CI 当成唯一
  验证。

## 分层

```
popterm (exe) -> popterm_app
popterm_app   -> popterm_config, popterm_term, popterm_render,
                 popterm_platform_os, popterm_ui
popterm_ui    -> popterm_config, popterm_imgui, SDL3
popterm_render-> popterm_term, SDL3, FreeType, HarfBuzz
popterm_term  -> popterm_core, popterm_vterm, SDL3
popterm_platform_os -> popterm_platform, Cocoa/Carbon | X11, dbus
popterm_config-> popterm_core
popterm_core  -> fmt
```

- 依赖只能向下。`popterm_core` 不 include `app/`、`render/`、`ui/`、`platform/`
  的头；`popterm_config` 不依赖 SDL 或 ImGui；`popterm_ui` 只放设置面板；
  `popterm_app` 在最上层。
- `third_party/` 的目标不继承项目的警告策略和 C++ 标准。
- 新源文件加到所属模块的 `CMakeLists.txt`。测试链接模块库，不要在测试目标里
  重复列生产源文件。
- 头文件使用模块限定路径（`core/...`、`render/...`），统一从 `src/` 根包含。
  CMake 约束链接方向，include 方向靠这条约定。

## 不变式

- `Cell` 保持 16 字节（`src/core/Types.h` 的 `static_assert`）。
- IPC 协议版本是 `kProtocolVersion = 3`。`hello` 保持向后可读，未知命令必须
  拒绝，不能静默忽略。
- 配置键只增不删。新增键需要 `src/app/ConfigSchema.cpp` 的描述行、默认值，并
  更新 `std::size(kConfigKeys)` 与成员覆盖的 `static_assert`。磁盘格式变更要
  升 `kConfigVersion` 并写迁移步骤。
- 主题 preset slug 不可重命名或复用；用 `kThemePresetAliases` 加别名。
- 链接 `Pty` 的二进制必须在 `main` 顶部 dispatch
  `isPtyHelperInvocation()` / `runPtyHelper()`。递归保护只负责把漏掉的
  dispatch 变成一次 spawn 失败。
- PTY 写入保持顺序。队列满时允许丢弃最新字节，但必须由 `WriteQueue::append()`
  的返回值报告，不能静默丢。
- 终端核心的 `Graphics`、`ScreenView` 保持 SDL-free；`VTermEngine` 只使用 SDL
  的键码常量和 `SDL_StepUTF8`。

## 代码风格

- C++23，所有文件以 LF 结尾。匹配周围代码的命名、注释密度和错误处理方式。
- 可恢复失败用 `Result<T>`，fd 用 `UniqueFd`，不要回到 `bool + 出参` 和裸
  `close()`。
- 不新增依赖，除非同时更新 `cmake/Dependencies.cmake`、`docs/dependencies.md`
  和 `docs/building.md` 的安装说明。
- 不要直接改 `third_party/libvterm`：升级流程见 `docs/dependencies.md`。

## 文档

- 项目文档一律用中文写：根 `README.md`、`docs/` 下所有文件、示例旁的说明。代码
  标识、命令、配置键、文件路径保持原样，不翻译。
- 根 `README.md` 只做入口：一段说明、快速开始、能力清单、文档索引。参考内容不要
  往 README 里堆。
- `docs/README.md` 是文档索引，每份文档只写自己那一类：
  - `docs/usage.md`：命令、按键、设置面板、Wayland、shell 集成。
  - `docs/configuration.md`：配置键、动画风格、主题、字体。
  - `docs/building.md`：依赖、preset、模块与源码布局。
  - `docs/packaging.md`：dmg、deb、apt、自动更新。
- 性能数字只写在 `docs/performance.md`；版本下限和升级检查只写在
  `docs/dependencies.md`；已知缺口只写在 `docs/limitations.md`。同一个事实只
  在一处写全，其他地方链接过去。
- 架构重构记录和设计方案是历史文档，更新时不要改写成当前行为手册；当前行为以
  README、docs 和代码为准。
- 中文写人话：英文语序直译和没解释的英文术语（pin、clamp、seam 之类）都要换成
  中文说法，第一次出现时说明一次。读者看不懂的句子直接删，不要靠加注释补救。
- 改文档时顺手核对代码：文档说「有」就去看实现，说「默认」就去读 schema。

## 常用命令

```bash
tools/bench-startup.sh --warmup 1 --runs 5
./build/popterm.app/Contents/MacOS/popterm --config examples/config.toml --show
cmake --install build --prefix /tmp/popterm-install
```
