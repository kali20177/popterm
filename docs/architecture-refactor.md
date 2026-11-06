# 架构重构：所有权、错误与线程生命周期

这份文档记录 popterm 的结构性重构方向。目标不是“多用几个 C++23 语法”，而是把三类反复出问题的地方
变成**由类型和所有权保证**的规则：

1. **资源生命周期**：fd / 子进程 / 线程必须有唯一 owner，错误路径也不能泄漏。
2. **失败传播**：失败是返回值的一部分，而不是一个容易被忽略的 `bool` + 出参。
3. **线程退出**：线程用协作式取消，析构即 join，不再靠手写 `running` 原子变量和散落的 `close()`。

C++23 只是实现这些规则的工具；选型以当前工具链（AppleClang 21 / libc++、GCC 12+）实测可用为准。

## C++23 能力盘点

| 特性 | 本机 libc++ | 用途 | 结论 |
|---|---|---|---|
| `std::expected` | 可用 | `Result<T>` 错误层 | **已采用** |
| `std::jthread` / `stop_token` / `stop_callback` | 可用 | 线程生命周期与唤醒 | **已采用** |
| `std::mdspan` / `std::span` | 可用 | 网格/行视图（Phase 2） | 计划 |
| `std::to_underlying` / `std::unreachable` | 可用 | 枚举与穷尽 switch（Phase 2） | 计划 |
| `std::move_only_function` | **不可用** | 原本适合 session 回调 | 放弃；回调继续用 `std::function`，生命周期用 session 句柄解决 |
| `std::flat_map` | 可用 | 小配置表 | 不需要，`std::map` 足够 |

`std::move_only_function` 缺失是实测结论（Apple libc++ 未实现），因此不能把“回调改成 move-only”作为重构前提。

## 三条不变量

### 1. 一个 fd 只有一个 owner

新增 `src/core/UniqueFd.h`：move-only、析构关闭、`release()` 仅用于移交所有权。已用于：

- `Pty::master_`（`Pty` 现在可 move，move 后源对象不再持有 pid）
- `IoThread` 的 wake pipe 与每个 session 的 dup fd
- `ChildReaper` 的 wake pipe
- `spawnViaHelper()` 的 readiness pipe 两端

效果：错误路径从“每条 `return` 前记得 `close`”变成“直接 return，析构关闭”。之前 readiness pipe
在 5 条失败路径上各写一遍 `close`，现在只有一处。

### 2. 失败是类型

新增 `src/core/Result.h`：

```cpp
struct Error { std::string message; int code = 0; };
template <class T> using Result = std::expected<T, Error>;
```

已迁移：

```cpp
// before
bool spawn(const PtyOptions&, std::string* err);
if (!pty.spawn(options, &err)) logError("%s", err.c_str());

// after
Result<void> spawn(const PtyOptions&);
auto spawned = pty.spawn(options);
if (!spawned) logError("%s", spawned.error().message.c_str());
```

同样迁移了 `IoThread::start()` 与 `IoThread::addSession()`。`addSession` 以前失败只打一条 warn
并返回 `void`，调用方无法知道会话没挂上；现在返回 `Result<void>`，App 会在调用点记录。

### 3. 线程是 jthread，退出是协作式的

`IoThread` 与 `ChildReaper` 从 `std::thread + atomic<bool> running + join()` 改为：

```cpp
std::jthread thread;
thread = std::jthread([this](std::stop_token token) {
    std::stop_callback wakeOnStop(token, [this] { wake(); });
    while (!token.stop_requested()) { ... }
});
// stop():
thread.request_stop();  // callback 写 wake 字节，poll 立即返回
thread.join();
```

`stop_callback` 解决了“停止时要叫醒 poll，否则最多等 100 ms”的问题，同时删除了 `running` 原子变量。
析构函数仍然显式 `stop()`，保证 fd 在线程退出后才关闭。

## 设计模式对照

| 问题 | 模式 | 落点 | 状态 |
|---|---|---|---|
| fd 手动 close、错误路径泄漏 | RAII / 单一所有权 | `core/UniqueFd.h` + `Pty`/`IoThread`/`ChildReaper` | 已完成 |
| `bool + std::string*` 易忽略 | Result / 显式失败 | `core/Result.h` + `Pty`/`IoThread` | 已完成 |
| 线程退出靠原子变量与手工 join | 协作式取消（stop_token） | `IoThread`、`ChildReaper` | 已完成 |
| `Tab` 是字段袋、int id 路由 | 聚合根 / 会话所有权 | `TerminalSession` | 已完成（Wave 2；IoThread 仍按 int id 派发） |
| 尺寸/网格四处推导 | 值对象 | `GridGeometry` + `std::mdspan`/`span` | 已完成（Wave 1） |
| App 事件循环里的鼠标状态机 | 状态机 | `InputRouter` | Phase 3 |
| 可见性策略分散、时间直接读 SDL | 状态机 + 适配器 | `PresentationController` + `WindowController` 适配器 | Phase 3 |
| Renderer 全包、10 参数 draw | 组合 | `TextPainter` / `GridPainter` / `TabBarPainter` / `MenuPainter` | Phase 3 |
| 颜色解析 5 份、Config 反向依赖、两套 TOML | 单一事实源 + 描述表 | `Theme::resolve` + `core/Toml` + schema | 部分完成（Wave 1：`Theme::resolve`）；Toml/schema 仍 Phase 3 |
| 平台能力是可选函数袋 | 接口 + 适配器 | `IPlatform` 无空实现接口 | Phase 3 |

## 8 个候选的归属

| # | 候选 | 阶段 | 说明 |
|---|---|---|---|
| 1 | GridGeometry（布局值对象） | **已完成（Wave 1）** | 纯算术、可单测，已删掉三处重算和两个死函数 |
| 2 | TerminalSession | **已完成（Wave 2）** | 已替换 Tab 字段袋；IoThread 仍按 int id 派发，channel 化留作后续 |
| 3 | InputRouter | Phase 3 | 鼠标状态机与 swallow 规则收拢 |
| 4 | PresentationController | Phase 3 | 可见性状态机 + SDL 适配器 |
| 5 | TextPainter / overlay painters | Phase 3 | Renderer 拆成组合式 painter |
| 6 | Theme::resolve + Config schema/Toml | 部分完成（Wave 1：`Theme::resolve`）；Toml/schema 仍 Phase 3 | 五份颜色解析已收拢；描述表与迁移链未做 |
| 7 | Platform interface | Phase 3 | 能力袋改无空实现接口 + capability 查询 |
| 8 | helper 独立可执行文件 | **暂缓** | 见下 |

**为什么 #8 暂缓**：单二进制是当前产品的明确属性（`--pty-helper` 是同一可执行文件的隐藏模式），
而且 `POPTERM_PTY_HELPER_DEPTH` 已经把“宿主忘记分发”从进程表事故降级为一次明确失败。拆成独立
helper 会引入第二个打包产物和版本匹配问题，收益主要是接口深度，不是当前痛点。等出现第三个宿主
二进制、或打包流程允许附带 helper 时再重新评估。


## 已落地：TerminalSession（Wave 2）

```cpp
struct TerminalSessionOptions {
    PtyOptions pty;
    int cols, rows, scrollbackBytes, cursorShape;
    bool cursorBlink;
};

class TerminalSession {
public:
    static Result<std::unique_ptr<TerminalSession>> create(
        int id, int number, const TerminalSessionOptions&, IoThread&);
    void close();                 // 有序 teardown：engine → io → pty
    bool resize(int cols, int rows);
    int id() const;
    int number() const;
    Pty& pty();
    VTermEngine& engine();
    void feed(std::string_view);
    // title/gotOutput accessors
};
```

App 不再直接拼 Pty + engine + io 注册；`Tab` 只是 `TerminalSession` 的别名。`IoThread` 目前仍按
int id 派发，并用全局 `removed` set 抑制 stale 投递；下一步可以把它换成 session channel/handle，
把 id 彻底收进 session。回调仍用 `std::function`（`std::move_only_function` 在 Apple libc++ 缺失），
生命周期由 session 拥有 engine 保证。

## 已落地：GridGeometry（Wave 1）

```cpp
struct GridGeometry {
    int cellW, cellH, padding, tabBarHeight, cols, rows;
    static GridGeometry compute(int windowW, int windowH, int cellW,
                                int cellH, int padding, int tabBarHeight);
    int contentWidth() const;
    int contentHeight() const;
    int gridTop() const;
    int cellX(float windowX) const;
    int cellY(float windowY) const;
    Rect cellRect(int col, int row) const;
};
```

App 在 resize 时算一次，`WindowController` 和 `Renderer` 只消费 `gridTop()`/`contentSize()`。
`Renderer::colsForWidth/rowsForHeight` 与 `widthForCols/heightForRows` 已删除。
`ScreenView` 的行可以用 `std::span<const Cell>` 暴露，2D 访问可以用 `std::mdspan`，但只在确实
减少边界检查时才引入（尚未使用）。

## 验证

- `build`：15/15 通过（新增 `popterm_grid_tests`、`popterm_session_tests`、`popterm_ipc_tests`）
- `build-asan`（ASan + UBSan，`UBSAN_OPTIONS=halt_on_error=1`）：15/15
- `build-ubsan`（`-fsanitize=undefined -fno-sanitize-recover=all`）：15/15
- `popterm_bench_pty`：spawn ~4 ms；关 tab UI 调用 ~0.04 ms，SIGKILL 回收在 reaper 线程（~172 ms）
- 实机 `--restart --show` → `--show`（协议握手通过）→ `--quit`：全部退出 0，无残留
- `Pty` move 后源对象不再误杀子进程；`UniqueFd` 覆盖 readiness/wake/session/master 四类 fd
