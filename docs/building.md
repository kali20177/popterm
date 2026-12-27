# 构建 popterm

版本下限、配置期检查和依赖升级流程都在 [dependencies.md](dependencies.md) 里。
这一页只讲命令、模块布局和 preset。

## 依赖

缺依赖或版本太旧时，`cmake` 会带上对应平台的安装提示直接失败，而不是拖到编译或
链接阶段才报错。

两个开关会改变构建内容。`-DPOPTERM_WITH_HARFBUZZ=OFF` 即使装了 HarfBuzz 也强制
走只靠 FreeType 的整形路径。离线构建设置面板时，
`-DFETCHCONTENT_SOURCE_DIR_IMGUI=/path/to/imgui` 让 CMake 用本地的 ImGui 检出，
而不是去拉固定版本的镜像。配置日志会写明最终走的是哪条路径。

## macOS

C++23 需要 Xcode 15 或更新的版本（AppleClang 15+）：

```bash
brew install sdl3 freetype fmt cmake ninja
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/popterm.app/Contents/MacOS/popterm --config examples/config.toml --show
```

## Linux

Debian 和 Ubuntu 需要 SDL3 3.4 以上、FreeType 2.5.0 以上、fmt 9.1 以上、
libcurl 7.68 以上、fontconfig、Xlib、CMake，以及支持 C++23 的编译器（GCC 12+ 或
Clang 16+）。Ubuntu 26.04 自带 SDL3 3.4 和 fmt 10，装 `libsdl3-dev libfmt-dev`
即可。Debian 12 和 Ubuntu 22.04 都没有打包 SDL3，需要自己构建或找个 backport；
Ubuntu 22.04 的 fmt 只有 8.1，也低于
9.1 的下限，同样需要从源码构建。CMake 先找 CMake 包，找不到再退回 pkg-config。
可选安装 `libdbus-1-dev` 以启用 Linux 托盘、桌面通知和 Wayland 的
GlobalShortcuts portal 热键；可选安装 `libwayland-dev` 以启用原生 Wayland
窗口拖动、激活令牌和主选区探测。缺少它们只关闭对应能力。
Ubuntu 22.04 自带的是 GCC 11，太旧，需要装 `g++-12` 并让 CMake 用它：

```bash
sudo apt install build-essential g++-12 cmake ninja-build pkg-config \
    libfreetype-dev libfontconfig-dev libfmt-dev libcurl4-openssl-dev \
    libx11-dev libdbus-1-dev libwayland-dev
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=g++-12
cmake --build build
./build/popterm --help
```

## preset

`CMakePresets.json` 里有开发期间用的五套配置：

```bash
cmake --preset debug            # build-debug/
cmake --build --preset debug
ctest --preset debug

cmake --preset release          # build/，打包默认目录
cmake --build --preset release
ctest --preset release

cmake --preset asan             # build-asan/，ASan + UBSan
cmake --preset ubsan            # build-ubsan/

cmake --preset tidy             # build-tidy/，clang-tidy 静态检查
cmake --build --preset tidy
```

`-DPOPTERM_SANITIZE=address,undefined` 可以在任意构建目录打开同样的插桩，vendored
的 C 代码也会一起插桩。`-DBUILD_TESTING=OFF` 跳过测试程序，但仍然构建 `popterm_bench_pty`、
`popterm_bench_wake` 和 `popterm_bench_scrollback`。

`tidy` preset 在编译时对第一方 C++ 目标运行 `clang-tidy`，规则在仓库根目录的
`.clang-tidy`；头文件过滤只覆盖 `src/` 和 `tests/`，`third_party/` 下的 ImGui
目标显式关闭。编译命令来自 CMake 生成的 `compile_commands.json`，所以检查按
`-std=c++23` 解析。需要 PATH 里有 `clang-tidy`（Debian/Ubuntu 装 `clang-tidy`；
macOS 可装 `llvm` 后把它加入 PATH，或用
`-DCMAKE_CXX_CLANG_TIDY=/path/to/clang-tidy` 指定）。诊断按编译警告输出，
不改变构建退出码；要重跑某个目标用 `cmake --build --preset tidy --target ...`。

## CI

`.github/workflows/ci.yml` 在 push 到 `main`、pull request 和手动触发时，用
release preset 构建并跑 `ctest --preset release`。矩阵有三个作业：

| 作业 | 依赖来源 |
|---|---|
| macOS（Apple Silicon） | Homebrew 的 `sdl3`、`freetype`、`fmt`、`harfbuzz` |
| Ubuntu 22.04 | `g++-12`；CMake 3.31.6、SDL3 3.4.22、fmt 9.1.0 从源码装，其余走 apt |
| Ubuntu 24.04 | 发行版 GCC 13 和 fmt 9.1；CMake 3.31.6、SDL3 3.4.22 从源码装 |

Linux 作业把 SDL3 和 fmt 装到 `/usr/local`，让 `cmake/Dependencies.cmake` 的
`find_package(... CONFIG)` 直接命中。Dear ImGui 不经过 Gitee 镜像：CI 从 GitHub
下载 v1.93.0 源码，用 `-DFETCHCONTENT_SOURCE_DIR_IMGUI=...` 指过去。上传的
artifact 只是构建产物，仍动态链接构建机的 Homebrew 或 `/usr/local` 库，不是签好
名的发布包。

## 模块布局

构建产物是若干模块库，而不是一个大可执行文件：`popterm_core`、`popterm_term`、
`popterm_render`、`popterm_platform`/`popterm_platform_os`、`popterm_config`、
`popterm_ui`、`popterm_app`。

依赖只能向下：`term` 用 `core`，`render` 用 `term`，`config` 用 `core`，`ui`
用 `config`，`app` 坐在最上面。测试链接同一批库，而不是重新编译生产源码，所以
每个文件只用应用的编译定义编一次。`third_party/` 下的目标不继承项目的警告策略和
C++ 标准。

## 源码布局

| 路径 | 目标 | 内容 |
|---|---|---|
| `src/core` | `popterm_core` | 类型、日志、主题、本地化、热键解析、几何、共享 TOML |
| `src/term` | `popterm_term` | libvterm 引擎、PTY、写队列、子进程回收、I/O 线程、图形解码 |
| `src/render` | `popterm_render` | FreeType 字体、字形图集、各层绘制、SDL 渲染器适配 |
| `src/app` | `popterm_config`、`popterm_app` | 配置 schema、主题选择与 shell 集成安装；App 外壳、输入路由、会话、窗口控制、IPC |
| `src/ui` | `popterm_ui` | Dear ImGui 设置面板 |
| `src/platform` | `popterm_platform`、`popterm_platform_os` | `IPlatform` 接口、显示器几何、Wayland 启动判断；macOS 与 Linux 后端 |
| `cmake/` | - | 编译器检查、依赖发现、公共编译选项、头文件版本解析 |
| `third_party/` | `popterm_vterm`、`popterm_imgui` | vendored libvterm 与拉取来的 ImGui 构建 |

目标依赖图就是分层契约；维护它的规则写在 [AGENTS.md](../AGENTS.md)。
