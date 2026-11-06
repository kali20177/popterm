# 依赖清单与升级流程

popterm 的目标是“单二进制 + 少量系统库”，所以依赖升级必须可重复、可回滚，不能靠“本机能编过”。

## 固定版本

| 依赖 | 版本 | 来源 | 说明 |
|---|---|---|---|
| SDL3 | ≥ 3.4 | 系统 / Homebrew / 发行版 | 窗口、渲染、IME、剪贴板 |
| FreeType | 系统版本 | 系统 / Homebrew | 字形光栅化、彩色 emoji |
| Xlib | 系统版本（仅 Linux） | 系统 | 全局热键 |
| libvterm | **0.3.3** | vendored `third_party/libvterm` | 解析器 + 参考 screen；`VTERM_VERSION_*` 在 `include/vterm.h` |
| Dear ImGui | **v1.93.0** | FetchContent，Gitee 镜像 `kali_mufasa/imgui` | 仅设置面板；离线用 `-DFETCHCONTENT_SOURCE_DIR_IMGUI=...` |
| CMake | ≥ 3.24 | 系统 | C++23 + FetchContent |
| 编译器 | GCC 12+ / Clang 16+ / AppleClang 15+ | 系统 | `std::expected`、`std::jthread`、`std::string::contains` |

## 升级规则

### libvterm（vendored）

1. 替换 `third_party/libvterm` 内容，确认 `include/vterm.h` 的 `VTERM_VERSION_*`。
2. 重新构建 `popterm_term_tests`，确认 wide cell、truecolor、scrollback、`sb_pushline4` 行为不变。
3. 在提交信息里写明旧/新版本；不要只改文件不记录版本。
4. 不要改成 submodule：离线构建和单仓库可复现优先。

### Dear ImGui（FetchContent）

1. 改 `CMakeLists.txt` 的 `GIT_TAG`，同时把镜像 tag 同步到 Gitee。
2. 重新构建设置面板相关目标；确认 `ImGui_ImplSDL3` / `ImGui_ImplSDLRenderer3` 后端 API 未破坏。
3. 离线/CI 用 `-DFETCHCONTENT_SOURCE_DIR_IMGUI=/path`，不要在 CI 里依赖 Gitee 可用性。

### SDL3 / FreeType / Xlib

1. 先改 README 的最低版本与构建说明，再改代码。
2. 在 macOS（Homebrew）和 Linux（发行版包）各跑一次完整 ctest + 实机启动。
3. 如果用到新的 SDL3 API，确认最低版本仍然满足；否则同步提高 README 和 CI 镜像版本。

## 升级检查清单

- [ ] `cmake --build build` 与 `cmake --build build-asan`
- [ ] `ctest --test-dir build` 与 `ctest --test-dir build-asan`（12/12）
- [ ] `./build/popterm_bench_pty` 无失败、无残留进程
- [ ] 实机 `--restart` 后能弹出并退出（`--quit`）
- [ ] 更新本文件的版本表
- [ ] 提交信息写明依赖名与旧/新版本

## 待补

- CI 矩阵（macOS + Debian 12 + Ubuntu 22.04 with g++-12），目前没有 `.github/` 或 CI 配置。
- `pkg_check_modules` 目前没有写最低版本约束（README 有，CMake 没有）；后续可以把 SDL3 ≥ 3.4 写进 `pkg_check_modules`。
