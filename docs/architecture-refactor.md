# 架构重构：所有权、错误与线程生命周期

> 本文记录 2026 年 11 月的重构过程和结论，不是当前构建或运行手册。构建命令见根
> `README.md`，性能数字见 `docs/performance.md`。

这份文档记录 popterm 的结构性重构方向。目标是把三类反复出问题的地方变成
**由类型和所有权保证**的规则，而不是多用几个 C++23 语法：

1. **资源生命周期**：fd / 子进程 / 线程必须有唯一 owner，错误路径也不能泄漏。
2. **失败传播**：失败是返回值的一部分，而不是一个容易被忽略的 `bool` + 出参。
3. **线程退出**：线程用协作式取消，析构即 join，不再靠手写 `running` 原子变量和散落的 `close()`。

C++23 只是实现这些规则的工具；选型以当前工具链（AppleClang 21 / libc++、GCC 12+）实测可用为准。

## C++23 能力盘点

| 特性 | 本机 libc++ | 用途 | 结论 |
|---|---|---|---|
| `std::expected` | 可用 | `Result<T>` 错误层 | **已采用** |
| `std::jthread` / `stop_token` / `stop_callback` | 可用 | 线程生命周期与唤醒 | **已采用** |
| `std::mdspan` / `std::span` | 可用 | 网格/行视图（Phase 2） | **部分采用**：`ScreenView::row()` 行 span 已落地；mdspan 暂缓（无连续 2D 存储） |
| `std::to_underlying` / `std::unreachable` | 可用 | 枚举与穷尽 switch（Phase 2） | **已采用** |
| `std::move_only_function` | **不可用** | 原本适合 session 回调 | 放弃；回调继续用 `std::function`，生命周期用 session 句柄解决 |
| `std::flat_map` | 可用 | 小配置表 | 不需要，`std::map` 足够 |

`std::to_underlying` 已用于枚举到整数的转换；覆盖全部枚举值且无 `default:` 的 switch 用
`std::unreachable()` 作为 switch 后的兜底，不再保留不可达的防御性返回值。

`std::move_only_function` 缺失是实测结论（Apple libc++ 未实现），因此不能把“回调改成 move-only”作为重构前提。

## 三条不变式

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
并返回 `void`，调用方无法知道会话没挂上；现在返回 `Result<ChannelPtr>`，成功值是这次注册自己的
channel 句柄，失败携带错误信息，`TerminalSession::create()` 在调用点处理。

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
| `bool + std::string*` 易忽略 | Result / 显式失败 | `core/Result.h` + `Pty`/`IoThread`/`Config`/`ThemeIO`/`FontProvider` | 已完成 |
| 线程退出靠原子变量与手工 join | 协作式取消（stop_token） | `IoThread`、`ChildReaper` | 已完成 |
| `Tab` 是字段袋、int id 路由 | 聚合根 / 会话所有权 | `TerminalSession` + `IoThread::Channel` | 已完成（Wave 2；I/O 按 channel 派发） |
| 尺寸/网格四处推导 | 值对象 | `GridGeometry` + `std::mdspan`/`span` | 已完成（Wave 1） |
| App 事件循环里的鼠标状态机 | 状态机 | `InputRouter` | 已完成（Wave 3） |
| IPC 命令投向协议/配置不匹配的 daemon | 能力协商 + 显式决策 | `SingleInstance::helloResponse` + `importReloadDecision` | 已完成（protocol 2） |
| 可见性策略分散、时间直接读 SDL | 状态机 + 适配器 | `PresentationController` + `WindowController` 适配器 | 已完成（Wave 4） |
| Renderer 全包、10 参数 draw | 组合 | `TextPainter` / `GridPainter` / `TabBarPainter` / `MenuPainter` | 已完成（Wave 5） |
| 颜色解析 5 份、Config 反向依赖、两套 TOML | 单一事实源 + 描述表 | `Theme::resolve` + `core/Toml` + `app/ConfigSchema` | 已完成（Wave 1 + Wave 6） |
| pty 写入遇 `EAGAIN` 静默丢尾部字节 | 有界队列 + 显式背压 | `term/WriteQueue` + `Pty::flushPending` + `TerminalSession::flushWrites` | 已完成 |
| 平台能力是可选函数袋 | 接口 + 默认空操作 | `IPlatform` + `PlatformCapabilities` + `ITray` 接缝 | 已完成（Wave 7） |

## 8 个候选的归属

| # | 候选 | 阶段 | 说明 |
|---|---|---|---|
| 1 | GridGeometry（布局值对象） | **已完成（Wave 1）** | 纯算术、可单测，已删掉三处重算和两个死函数 |
| 2 | TerminalSession | **已完成（Wave 2）** | 已替换 Tab 字段袋；I/O 注册改为 session 拥有的 `IoThread::Channel`，不再用 int id 派发 |
| 3 | InputRouter | **已完成（Wave 3）** | 鼠标/菜单/键盘 repeat 的 owner 规则收拢；App 只做 SDL 适配 |
| 4 | PresentationController | **已完成（Wave 4）** | 时钟注入的可见性状态机；WindowController 只剩 SDL 适配 |
| 5 | TextPainter / overlay painters | **已完成（Wave 5）** | Renderer 拆成组合式 painter；TabBar 布局迁到 core，删掉 render→ui 边 |
| 6 | Theme::resolve + Config schema/Toml | **已完成（Wave 1 + Wave 6）** | 五份颜色解析已收拢；共享扫描器与描述表落地，新增键只改一张表 |
| 7 | Platform interface | **已完成（Wave 7）** | 可选函数袋改为 `IPlatform` 接口 + no-op 默认方法 + capability 查询；新增 `ITray` 接缝 |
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
    const IoThread::ChannelPtr& channel() const;  // I/O 路由句柄
    Pty& pty();
    VTermEngine& engine();
    void feed(std::string_view);
    // title/gotOutput accessors
};
```

App 不再直接拼 Pty + engine + io 注册，也不再保留 `Tab` 别名。`IoThread::addSession()` 返回
`std::shared_ptr<Channel>`：channel 自带 `id()`（只用于日志/UI）和 `live()`，`removeSession(channel)`
把它标记为 dead 并关闭 dup。队列里的 `Chunk`/`Exit` 持有 channel，`pump()` 丢弃 dead channel 的
事件。即使数值 id 已被新会话复用，旧会话排队的字节也不会送给新 tab。原先 `Core` 里的全局
`removed` set 已删除；poll 快照保存 `{ChannelPtr, fd}`，`isLiveLocked` 按 channel 身份 + fd 校验。
回调仍用 `std::function`（`std::move_only_function` 在 Apple libc++ 缺失），生命周期由 session
拥有 engine 和 channel 句柄保证。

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
`ScreenView::row(y)` 现在返回 `std::span<const Cell>`：`VTermEngine` 把显示行一次物化到复用的
scratch buffer（历史行补空格到 `cols()`），`GridPainter` 每行取一次 span，背景 run 与字形两趟
都直接索引，不再逐格做边界检查；没有行存储的后端拿到空 span 时回退到 `cell(x, y)`。
`std::mdspan` 暂缓：libvterm 没有连续的 2D cell 存储，只能每次调用物化整屏缓冲，反而增加拷贝，
因此保留行级 span 接口，而不是 2D 视图。

## 已落地：InputRouter（Wave 3）

```cpp
struct PointerScene {
    const TabBarOverlay* tabBar;  // App 用现有 layoutTabBar 构建
    MenuMetrics menu;             // 标签宽度、字体度量、视口尺寸
    bool windowVisible;           // show/hide 动画期间为 false
    bool hasTabs;
    bool mouseReporting;
    bool alternateScreen;
};

class InputRouter {
public:
    InputActions pointerMove(const PointerMove&, const PointerScene&);
    InputActions pointerDown(const PointerButtonInput&, const PointerScene&);
    InputActions pointerUp(const PointerButtonInput&, const PointerScene&);
    InputActions wheel(const WheelInput&, const PointerScene&);
    InputActions keyDown(const KeyInput&, const InputBindings&, bool hasTabs);
    void layoutContextMenu(const MenuMetrics&);
    MenuGeometry menuGeometry() const;
    int menuHover() const;
};
```

App 只负责 SDL → 归一化输入的转换，以及执行返回的 `InputAction`（激活/关闭 tab、新建、
设置、菜单项、选区、转发鼠标/按键、MarkDirty 等）。router 用固定优先级决定唯一 owner：
**tab strip > context menu > selection drag > terminal**。原先散落在 App 的 hover/press id、
press-swallow、菜单 hover/click-swallow、双击计数和按键 repeat 状态全部收进这里。

规则逐条保持不变：菜单打开时点击归菜单（结束后的 mouse-up 也被吞掉）；选区拖拽拥有自己的
release，即使松手落在 tab strip；strip 上的按下拥有 release，指针移出条外也不交给 shell；
show/hide 动画期间的条内输入被吞掉且不留下 press 标志；没有 tab bar 时清掉陈旧的 swallow；
idle tab 的关闭叉只有实际 hover 可见时才关闭（`tabBarClickCloses`），否则点击只切换 tab。
按键仍在 `hotkeyMatches` 上匹配，App 持有解析后的 `HotkeySpec`；匹配的 chord 一律消费，
auto-repeat 只吞掉不再触发，未匹配按键继续进入终端。

`tests/test_input.cpp` 覆盖：`Cmd+T` 的首次触发/repeat 吞掉、菜单项 mouse-up 吞掉、
strip press/release 与动画期 swallow、拖拽 release 优先于 strip、active/idle 关闭叉规则、
hover 过渡和双击计数。

## 已落地：Tab strip 横向滚动

`layoutTabBar()` 不再把 tab 压到 `kTabBarTabMinWidth` 以下。它先按每个 tab 的
preferred width（文本宽度 + padding + close reserve，钳在 70..220）加 gap 求总宽：

- **放得下**：完全走原来的分支（先压 gap 再按 budget 分配），单 tab/少 tab 的像素结果
  不变，`scrollOffset` 恒为 0。
- **放不下**：tab 保持 preferred width，在 content 坐标系里排成一行；`TabBarOverlay`
  暴露 `viewLeft/viewRight`（标签可占用的 viewport，gear/plus 固定在其右侧）、
  `contentWidth` 和 `scrollOffset`。offset 钳在
  `[0, max(0, contentWidth - viewportWidth)]`；窗口比一个 tab 还窄时该 tab 才钳到
  viewport 宽度。
- **裁剪方式**：item 保存完整的窗口坐标 rect（可能为负或越过 `viewRight`），
  `TabBarPainter` 把背景/active 下划线钳到 viewport，标签的 `rightLimit` 钳到
  `viewRight` 并把 `clipLeft` 传给 `TextPainter::drawText`（完全落在左侧之外的 glyph
  不画）。`hitTestTabBar()` 先检查 `[viewLeft, viewRight)`，所以滚到 gear 下面的 tab
  和左侧只露一条边的 tab 都点不到；`closeRect` 只有完整落在 viewport 内时才保留并
  参与命中，避免点到一个看不见的叉。
- **输入与状态**：strip 上滚轮在 `contentWidth > viewportWidth` 时返回
  `ScrollTabs`（`delta` 为像素，每格 `max(48, 3 * cellWidth)`）；放得下时仍然是原来的
  纯 `Consume`。滚动量只存在 App 的 `tabBarScroll_`（另一个 `tabBarMaxScroll_` 只是
  最近一次布局的钳位上界，不是第二份 offset）。`buildTabBar()` 每次写回 layout 钳位后
  的值；resize、config apply、隐藏窗口和关闭最后一个 tab 时清零，activate/new/close
  之后用 `tabBarScrollToTab()` 只滚到刚好露出 active tab。
- **测试**：`tests/test_tabbar.cpp` 覆盖 20 tab 窄窗口的最小宽度、content > viewport、
  offset 位移与两端钳位、viewport 外命中返回 None、active tab reveal；
  `tests/test_input.cpp` 覆盖 strip 滚轮的 `ScrollTabs` delta、右端 no-op 和放得下时
  的旧行为。

## 已落地：终端内搜索

搜索 API 放在不依赖 SDL 的 `ScreenView`，App 只消费结果：

```cpp
struct SearchMatch { int row; int startCol; int endCol; };  // 绝对行，列闭区间
virtual std::vector<SearchMatch> search(std::string_view query) const;
virtual void revealRow(int absoluteRow);
```

- **坐标**：绝对行 0 = 最老的 scrollback 行，`historyLines()..historyLines()+rows()-1`
  是实时网格；显示行 = `match.row - (historyLines() - scrollOffset())`。
- `VTermEngine::search()` 逐行扫描 history 与 live grid，跳过宽字符右半和零宽单元；
  单行匹配（不跨硬换行或软换行），ASCII A-Z 折叠大小写，其它码点精确比较；结果按
  自上而下、从左到右返回，最多 `kMaxSearchMatches`（10000）条。
- `revealRow()` 以居中为目标计算 viewport top，钳在 `[0, historyLines()]`，再复用
  `scrollUp()/scrollDown()`，damage/generation 只有一份实现。
- **输入**：`keySearch`（macOS `super+f`，其它 `ctrl+shift+f`）→ `InputRouter` 的
  `OpenSearch`。打开时使用空查询并清掉选择；文本走 `SDL_EVENT_TEXT_INPUT`（不发给
  PTY），Backspace 删除一个 UTF-8 码点，Enter/Shift+Enter 循环匹配并 reveal，
  Escape 或同一 chord 关闭；点击面板外会关闭搜索并继续原来的点击。搜索打开时
  `TEXT_EDITING` 被吞掉，终端自己的 IME preedit 不受影响。
- **渲染**：`SearchOverlay`/`SearchHighlight` 放进 `FrameScene`；`GridPainter` 在背景
  与 glyph 之间画普通/当前匹配（当前匹配透明度更高）；`SearchPainter` 在网格右上角
  画面板、查询（超长省略）和 `n/m`，位于 context menu 之下；
  `GridGeometry::searchBarRect()` 是 App 命中测试和 painter 共用的几何。
- **测试**：`popterm_term_tests` 覆盖 ASCII 大小写、多匹配、宽字符、不跨行、
  history+live、reveal 钳位/居中和结果上限；`popterm_input_tests` 覆盖绑定与搜索态
  按键归属；`popterm_painter_tests` 覆盖搜索面板几何。URL 悬停/打开已实现
  （`core/UrlDetect` + `InputRouter::OpenUrl`，Cmd/Ctrl+单击）；滚动条已实现
  （`core/Scrollbar` + `GridGeometry::scrollbarRect` + `InputRouter::ScrollbarDrag`，
  拖拽/轨道点击/滚轮，备用屏隐藏）。

## 已落地：PresentationController（Wave 4）

可见性策略从 `WindowController` 与 App 的主循环里抽成无 SDL 依赖的状态机：

```cpp
enum class Visibility { Hidden, Showing, Visible, Hiding };

struct PresentationFrame {
    Rect rect;                 // 窗口几何
    float opacity;             // 窗口不透明度
    bool mapped;               // 窗口现在应否在屏幕上
    bool apply;                // rect/opacity 有变化，需要推给窗口
    bool becameVisible;        // show 结束 → onShown
    bool becameHidden;         // hide 结束 → 隐藏窗口 + onHidden
    bool hideDue;              // 失焦延迟到期（适配器先关设置再隐藏）
};

class PresentationController {
public:
    void reset(const WindowSpec&);
    PresentationFrame setSpec(const WindowSpec&, uint64_t nowMs);
    void setScreenBounds(const Rect&);
    PresentationFrame setContentSize(int w, int h, uint64_t nowMs);
    PresentationFrame show(uint64_t nowMs);
    PresentationFrame requestShow(uint64_t nowMs, bool contentReady);
    PresentationFrame toggle(uint64_t nowMs, bool contentReady);
    PresentationFrame hide(uint64_t nowMs);
    void cancelPendingShow();
    PresentationFrame tick(uint64_t nowMs, bool contentReady);
    void focusLost(uint64_t nowMs, int delayMs);
    void focusGained();
    // visibility/isVisible/isAnimating/rect/opacity 查询
};
```

**时钟注入**：所有与时间相关的入口都接收 `nowMs`，模块内部不读
`SDL_GetTicks()`、不 sleep。因此 toggle 中途反向、prompt 等待、失焦延迟都能用
mock clock 精确断言。`WindowController` 只在适配器边界取一次时钟，把 provider
解析成 `Rect`，再把 `PresentationFrame` 映射为
`SDL_ShowWindow` / `SDL_HideWindow` / `SDL_SetWindowSize` /
`SDL_SetWindowPosition` / `SDL_SetWindowOpacity`。

**策略归属**：

- prompt 等待：`requestShow(nowMs, contentReady)` 在内容未就绪时最多等
  `kPromptWaitMs`（1200 ms）或直到 `tick` 看到 `contentReady`；等待期间再次 toggle
  立即显示（`toggle` 内部取消等待）。
- 反向动画：`show`/`hide`/`toggle` 从当前插值帧重新开始，不跳变。
- 重排：`setSpec`/`setContentSize` 在 Showing/Hiding 期间从当前插值帧重定向，
  Visible 时直接吸附（resize 不应像滑动）。
- 失焦延迟：`focusLost(now, delay)` 只记录 deadline，`tick` 到期返回 `hideDue`；
  App 消费后先 `closeSettings()` 再 `hideWindow()`，设置窗口不会比弹窗活得更久。
  这样 controller 不依赖 SettingsWindow，适配器仍掌握关闭顺序。

App 删除了 `pendingShow_`、`pendingShowDeadlineMs_`、`hideDeadlineMs_` 和
`kPromptWaitMs`：主循环只调用 `wc_.tick(nowMs, tab->gotOutput())`，再消费
`wc_.takeHideDue()`。`WindowController::toggle` 返回是否真正开始隐藏，App 据此清理
hover/press 状态；没有 tab 时 App 仍先 `ensureTab()`，失败则保持隐藏。

`tests/test_presentation.cpp` 覆盖：show/hide 中途 toggle 的连续轨迹与最终目标、
prompt 等待（超时、首次输出提前、等待中再次 toggle）、失焦延迟（未到期/到期/只报一次/
focusGained 取消）、`setSpec`/`setContentSize` 在 Showing/Hiding 中重定向与 Visible
吸附、零时长/禁用动画立即落位、以及稳态 no-op。

`tests/test_window.cpp`（`popterm_window_tests`）补上纯状态机测不到的一层：在 SDL
dummy 视频驱动上创建离屏 `SDL_Window`，断言 `PresentationFrame` 到
`SDL_ShowWindow`/`SDL_HideWindow` 的映射、`onShown`/`onHidden` 边沿只触发一次、
`toggle` 返回值（Hidden→show 为 false，Visible→hide 为 true，Hiding 反向为 false）、
Visible 时 `setContentSize`/`setSpec` 的吸附与 SDL 窗口尺寸、`requestShow(false)`
的等待与等待中再次 toggle、`takeHideDue()` 只报一次且 `focusGained` 取消、以及
`shutdown()` 后回调清空且各入口安全。测试在 `main()` 开头
`SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy")`；没有 dummy 驱动或窗口创建失败时
打印 skip 行并返回 0（ctest 仍记为通过），所以不需要显示器。dummy 驱动没有合成器，
不透明度/置顶调用会失败（适配器已按实例 latch、只警告一次）；测试先探测驱动能力，
只对真正生效的 size/position 做 SDL 查询，其余用 `rect()`/`visibility()` 断言。

**App::Impl 不设完整 harness**：它仍是 SDL/PTY 外壳（视频、渲染器、真实 shell、
单实例 IPC），headless 测试要同时伪造这些依赖，维护成本高于收益。App 的逻辑边界由
Wave 3/4 状态机（`InputRouter`、`PresentationController` 等）覆盖，启动/退出路径由
`popterm_cli_tests` 的 CLI 冒烟测试覆盖；`App::Impl` 本身继续靠实机 smoke
（`--restart --show` → `--quit`）验证。

## 已落地：Painter 组合（Wave 5）

`Renderer` 从 808 行拆成“SDL 资源 owner + 编排者”，绘制逻辑按层交给四个 painter：

| 组件 | 职责 |
|---|---|
| `render/TextPainter` | `FontProvider` + `GlyphAtlas` + 字形缓存；`addGlyph` 与带省略号的 UTF-8 文本运行 |
| `render/GridPainter` | 底色填充、背景 run、选区、单元格字形/下划线/删除线、IME preedit、光标 |
| `render/TabBarPainter` | tab 背景、标签、关闭叉、“+” 与齿轮 |
| `render/MenuPainter` | 右键菜单阴影、面板、边框与固定行 |
| `render/ImagePainter` | kitty/sixel 的 `SDL_Texture` 缓存（id + image serial）、按 z 排序绘制、删除/替换时销毁纹理；终端核心保持 SDL-free |

```cpp
struct FrameScene {
    const ScreenView* screen;
    int windowW, windowH, padding;
    bool focused, cursorVisible;
    const SelRange* selection;
    const PreeditOverlay* preedit;
    const MenuOverlay* menu;
    const TabBarOverlay* tabBar;
};

class Renderer {
public:
    void draw(const FrameScene& scene);   // was draw(screen, w, h, padding, ...)
};
```

`Renderer` 仍然独占 `SDL_Renderer`、atlas 纹理、`Theme` 和 `QuadBatch`，按固定顺序调用
painter：base fill → grid（背景 run → selection → glyphs → preedit → cursor）→ images →
search → scrollbar → tab bar → menu。图像是独立的 `SDL_Texture` 绘制，所以有图像时先
flush 网格再画图像，最后 flush 覆盖层；没有图像时所有图层仍合成一次
`SDL_RenderGeometry`。`QuadBatch` 是唯一的顶点/索引汇聚点（含原有的
超限自动 flush），所有 painter 只描述几何，不再各自复制 `SDL_Vertex` 索引逻辑。
`draw()` 的 10 个位置参数收成一个 `FrameScene`，新增一层不会再悄悄错位另一层的实参。

**移除 render → ui 依赖**：`ui/TabBar.h/.cpp` 的纯布局（`TabInfo`、`TabBarItem`、
`TabBarOverlay`、`TabBarHit`、`tabTextWidth`、`tabTextFit`、`tabBarHeightFor`、
`layoutTabBar`、`hitTestTabBar`）整体搬到 `core/TabBarLayout.h/.cpp`，API 与行为不变。
`render/` 只 include `core/TabBarLayout.h`；`App`、`InputRouter` 和测试改为同一路径。
`ui/` 现在只剩 ImGui 设置面板。

纯算术部分抽到 `render/PaintMath.h`，由 painter 与无 SDL 的 `tests/test_painters.cpp`
共用：

- `fitLabel()`：标签截断与省略号规则。文本放不下时先预留一个 cell 再重排，宽字符按两格
  计；预算不足一个 cell 时返回 `draw = false`（不画只剩省略号的标签）。
- `visibleMenuRows()`：高度被裁剪的菜单面板只画完整的行，被底边切掉的行不画。

## 已落地：ConfigSchema + 共享 Toml（Wave 6）

配置键以前散在四处：`Config::load` 的巨型 `applyKey` switch、`Config::diff` 的逐键比较、
`SettingsWindow::Impl::seed/writeBack` 的 15 个字符缓冲，以及 `App::loadBindings` 的
`kDefault*` 常量。新增一个键要改四个地方，漏掉一个就会出现“能读不能存”或“面板改了不生效”。
Wave 6 把它们收拢成一张描述表：

```cpp
struct ConfigKey {
    const char* section;      // "window"
    const char* key;          // "width"
    ConfigValueKind kind;     // string/int/float/bool/enum/color/color-array
    ConfigSpecial special;    // theme name/file, language spellings
    // 访问器：普通成员用 member pointer，嵌套成员按容器分开
    int Config::*intField;  int WindowSpec::*windowIntField; ...
    int (*enumGet)(const Config&);  void (*enumSet)(Config&, int);
    const ConfigEnumValue* enumValues;  // 配置拼写 + 中英文显示名
    Color Theme::*colorField;  int paletteIndex;  // [theme] 与 [colors.*]
    double minValue, maxValue;  bool minInclusive;  bool colorSentinels;
    const char* valueError;   // 完整错误句，{name} 展开为 section.key
    // 面板元数据
    SettingsTab tab;  SettingsGroup group;  int panelOrder;
    SettingsWidget widget;    // slider/checkbox/combo/input/hotkey/font-path/scrollback
    const char* labelEn;  const char* labelZh;  double uiMin, uiMax, uiStep;
};
```

表按 `diff()` 输出顺序排列（保持写回文件的键顺序），面板顺序由 `panelOrder` 单独表达，
因为设置页把相关行分组到不同标签页。默认值不再逐键复制：`defaultConfig()` 返回一个默认
构造的 `Config`，`defaultValueText()` 用同一个渲染器把它转成 TOML。

驱动范围：

| 路径 | 用法 |
|---|---|
| `Config::load` | `findConfigKey(section, key)` 查表；`applyConfigValue()` 按 kind 解析、校验并写入；错误文本来自描述行，`line N:` 前缀保持不变 |
| `Config::diff` | 遍历 `configKeys()`；`configKeyDiffers()` 决定是否输出；`renderConfigValue()` 生成与旧实现逐字节相同的值 |
| `App::loadBindings` | 一张 `{设置成员, schema 键, bindings 成员}` 小表；回退值取 `defaultConfig()`，删除 `kDefault*` |
| `SettingsWindow` | `seed`/`writeBack` 按表循环；每标签页按 `panelOrder` 遍历，`group` 变化时插入 `SeparatorText`；滑块/勾选/下拉/输入/热键/字体路径/滚动 MB 都由 `widget` 分支绘制 |

`applyConfigValue` 的校验元数据直接复刻旧行为：`font.line_height` 的下界是开区间
（`minInclusive=false`），`window.opacity` 是 `[0,1]`，其余整数区间闭区间；
`[colors.*]` 接受 `CellForeground`/`CellBackground` 哨兵，而 `[theme]` 颜色不接受；
`theme.palette` 先全部解析再提交，坏条目不会留下半个调色板；调色板只取前 16 项
（ANSI 16 色），多余项忽略并 `logWarn`，不会写进 `Theme::palette[256]` 的扩展槽位。
`theme.name`/`theme.file`
仍是特例：文件名只做语法检查（加载由预扫描完成），未知主题名只警告、不报错。

共享扫描器 `core/Toml.h/.cpp` 取代了 `Config.cpp` 与 `ThemeIO.cpp` 各自的
`trim`/`stripComment`/`findEquals`/`parseQuoted`/`parseHexColor`/`appendUtf8`，以及
Config 私有的 `LogicalLine`/`bracketBalance`。API 是纯函数：

```cpp
namespace pt::toml {
std::string trim(std::string_view);
std::string stripComment(std::string_view);
std::size_t commentIndex(std::string_view);
std::size_t findEquals(std::string_view);
bool splitKeyValue(std::string_view, std::string*, std::string*);
bool parseQuotedAt(std::string_view, std::size_t&, std::string*);
bool parseQuoted(std::string_view, std::string*);
bool parseInt/parseFloat/parseBool(...);
bool parseStringArray(...);
bool parseHexColor(std::string_view, uint32_t*);
int bracketBalance(std::string_view);
std::vector<LogicalLine> logicalLines(std::string_view);
bool parseSectionHeader(std::string_view, std::string*, bool*);
}
```

行号语义保留：`logicalLines` 把多行数组折成一条逻辑行并记住起始物理行，`Config::load`
的错误仍是 `line N: ...`。`Config.h` 不再 include `app/WindowController.h`：`WindowSpec`
搬到 `core/WindowSpec.h`，`PresentationController`/`WindowController` 直接包含它；
配置层只依赖 `core/` 与 `render/FontSpec.h`，`render/Renderer.h` 不在配置层的包含链里。

新增键现在只需要：在 `Config` 加成员、在 `app/ConfigSchema.cpp` 加一行描述。
`static_assert` 检查每个可编辑成员都被某一行覆盖；`tests/test_schema.cpp` 再按表跑一遍
diff → patchFile → load 往返、每类非法值、默认值与扫描器用例。

## 已落地：IPlatform 接口（Wave 7）

平台层以前是一个 `struct Platform` 加五个 `std::function`：调用方必须逐个检查
`if (platform_ && platform_->beep)`，新增能力还要同时改结构体和两个平台的初始化列表。
Wave 7 把它换成接口 + 无空默认方法 + capability 查询：

```cpp
struct PlatformCapabilities {
    bool hotkey = false, screenBounds = false, activateApp = false,
         pollEvents = false, windowChrome = false, audibleBell = false,
         tray = false;
    bool nativePlacement = false, layerShell = false,
         globalShortcutsPortal = false, xdgActivation = false;
};

class IPlatform {
public:
    virtual ~IPlatform() = default;
    virtual PlatformCapabilities capabilities() const = 0;
    virtual IHotkey* hotkey() { return nullptr; }
    virtual Rect activeScreenUsableBounds() { return {}; }
    virtual void activateApp() {}
    virtual void pollEvents() {}
    virtual void applyWindowChrome(SDL_Window*, int, bool) {}
    virtual void beep() {}
    virtual ITray* tray() { return nullptr; }
};
```

调用方不再判断某个函数是否存在：未实现的方法就是安全空操作，`capabilities()` 只用于
日志和跳过工作。`IHotkey` 接口保持不变，`createPlatform()` 返回
`std::unique_ptr<IPlatform>`。App 启动时打印一行能力表；屏幕可用区以 lambda 绑定到
`WindowController`，平台在 teardown 时先 `wc_.shutdown()` 再释放，provider 不会悬空。

各后端实现（能力表）：

| 能力 | macOS | Linux（X11 / XWayland） | Linux（Wayland） |
|---|---|---|---|
| `hotkey` | 是 | 是（可能注册失败） | 否（无核心协议；DE 快捷键 `popterm --toggle` 或未实现的 portal） |
| `screenBounds` | 是 | 是 | 是 |
| `activateApp` | 是 | 是（SDL/WM 已完成聚焦，方法为空） | 是（同左，SDL 用 xdg-activation 执行 raise） |
| `pollEvents` | 是（Carbon 由主 run loop 派发，空实现） | 是（X11 专用连接泵） | 否 |
| `windowChrome` | 是（NSWindow 圆角/阴影） | 否（合成器负责） | 否 |
| `audibleBell` | 是（`NSBeep`） | 是（`XBell`，启动时探测能否打开 X display） | 取决于是否探测到 X display |
| `tray` | 是（`NSStatusItem` 菜单栏图标） | 是（configure 找到 `dbus-1` 时编译 StatusNotifierItem；否则否） | 同左（SNI 走会话 D-Bus，与显示协议无关） |
| `nativePlacement` | 是（AppKit 定位） | 是（`XMoveWindow`） | 否（toplevel 不能定位） |
| `layerShell` | 否 | 否 | 否（尚未实现；仅计划） |
| `globalShortcutsPortal` | 否 | 否 | 否（尚未实现；仅计划） |
| `xdgActivation` | 否 | 否 | 是（SDL Wayland 后端的 `SDL_RaiseWindow`） |

Tray 接缝 `ITray` 在 M3 扩展为标题、提示、可见性和一组应用动作；所有方法依旧是
默认空操作，后端只覆盖用得到的部分：

```cpp
struct TrayActions {
    std::function<void()> toggle;    // 显示/隐藏
    std::function<void()> settings;  // 显示窗口并打开设置
    std::function<void()> quit;      // 退出常驻进程
};

class ITray {
public:
    virtual ~ITray() = default;
    virtual void setActions(TrayActions) {}
    virtual void setTooltip(std::string_view) {}
    virtual void setTitle(std::string_view) {}
    virtual void setVisible(bool) {}
    virtual void pollEvents() {}
};
```

macOS 后端是 `platform/macos/MacTray.mm`（`NSStatusItem` + Show/Hide、Settings、
Quit 菜单，AppKit 调用全部在主线程，菜单回调由 SDL 已泵的主 run loop 投递，
`pollEvents()` 为空）。Linux 后端是 `platform/linux/LinuxTray.cpp`：configure 通过
`pkg_check_modules(DBUS QUIET IMPORTED_TARGET dbus-1)` 可选探测；找到时提供
`org.kde.StatusNotifierItem` + `com.canonical.dbusmenu` 并注册
`org.kde.StatusNotifierWatcher`，`pollEvents()` 用非阻塞 `dbus_connection_read_write`
+ `dbus_connection_dispatch` 排空；未找到时是无操作后端，`capabilities().tray=false`。
App 在窗口/渲染器/`WindowController` 就绪后调用 `setupTray()` 安装动作、标题和提示，
`cleanup()` 先 `setActions({})` 再释放平台对象，菜单回调不可能落进已拆解的 App。
`tests/test_platform.cpp` 验证默认方法安全、`TrayActions` 可设置/调用/清空、
假后端能收到调用、`hotkey()`/`tray()` 默认返回 `nullptr`、能力位默认全 false 且可
按位设置；同一测试还覆盖 `platform/PlatformStartup.h` 的纯决策逻辑（驱动分类、
`WAYLAND_DISPLAY` 兜底、`POPTERM_XWAYLAND` 解析与提示文案），因此不需要 Linux
显示服务器即可运行。

## 已落地：主题别名 + 面板选择/校验下沉

预设 slug 是不可变契约：重命名或删除预设必须先提供别名，再改表。
`core/Types.h` 定义 `ThemePresetAlias {alias, target, deprecated}`，
`themePresetAliases()` 暴露内置别名表；`canonicalThemePresetSlug(slug, table, wasAlias,
deprecated)` 是唯一解析入口，`findThemePreset` 也走它，因此原有的
大小写/空格/下划线归一行为完全保留。别名目标必须是一个现存 slug；目标不存在时解析器
返回空串，而不是给出一个没有预设认领的 slug。

`Config::load` 的预扫描和逐行扫描都会把别名解析到目标预设，`cfg.themeName` 只保存规范
slug（下一次 `diff`/保存自然写回规范值）。`deprecated=true` 的别名照常加载，loader 往
`err` 追加一条与弃用键同格式的 `line N: theme.name '...' is a deprecated alias for '...'`
warning，每次加载最多一条。未知拼写保持旧行为：只 `logWarn`、不改 `themeName`。
生产表当前没有真实旧拼写，所有内置别名 `deprecated=false`；`tests/test_theme.cpp` 用
显式别名表覆盖弃用标记与“目标必须存在”的分支。

`SettingsWindow` 不再自己实现主题规则。`app/ThemeSelection.h/.cpp`（无 ImGui/SDL 依赖）
提供：

```cpp
struct ThemeChoice { std::string label; int preset; };  // preset = -1: Custom
std::vector<ThemeChoice> themeChoices(const char* customLabel = "Custom");
int themeSelectedPreset(const Config&);  // 预设索引或 -1
int themeSelection(const Config&);       // themeChoices() 下标：0 = Custom
void selectThemeChoice(Config*, int preset);
bool canonicalizeThemeName(Config*);
std::string validateSettings(const Config&, bool chinese,
                             const std::string& configPath = {});
std::string validateSettings(Config*, bool chinese,
                             const std::string& configPath = {});
```

选择规则与旧 combo 逐条一致：`themeFile` 非空、`themeName` 为空、颜色不匹配任何预设、
或名字不是匹配预设的规范 slug 时都显示 Custom。选预设套用完整 16 色 palette 并清空
`themeFile`；选 Custom 保留当前颜色、清空 name/file，`diff` 随后把颜色写进配置。
`validateSettings` 的报告顺序固定为 字体 → 快捷键（面板顺序）→ 主题名 → 主题文件
（存在性 + `loadThemeFile`，相对路径按配置文件目录解析）；可变重载先
`canonicalizeThemeName` 再校验，所以 Apply 保存的是规范 slug。`SettingsWindow::themeCombo`
只负责把 `themeChoices()` 映射给 ImGui，Apply 分支直接调用 `validateSettings`。
`tests/test_theme_selection.cpp` 固化选择规则、Custom 保留颜色、校验顺序和主题文件错误。

## 已落地：Result 传播（Config / ThemeIO / FontProvider）

最后一组 `bool + std::string* err` 公共 API 已迁到 `Result<T>`。错误文本逐字保留，
调用方只改取值方式；测试同步改写，并补了每个新契约的失败分支。

```cpp
// ThemeIO：两种格式选择方式都返回完整 scheme，失败带用户可见的错误文本
- bool loadThemeFile(const std::string&, ThemeScheme*, std::string*);
- bool loadThemeFile(const std::string&, const std::string&, ThemeScheme*,
-                    std::string*);
+ Result<ThemeScheme> loadThemeFile(const std::string&);
+ Result<ThemeScheme> loadThemeFile(const std::string&, const std::string&);

// FontProvider：init/setSize 失败时保留原错误句
- bool init(const FontSpec&, std::string*);
- bool setSize(int, std::string*);
+ Result<void> init(const FontSpec&);
+ Result<void> setSize(int);
```

上游适配器只做转发，也一并改成 `Result<void>`：`TextPainter::init/setFont`、
`Renderer::init/setFont`、`SettingsWindow::init`。App 在调用点用
`logError("renderer init failed: %s", r.error().message.c_str())` /
`logWarn("font reload failed: %s", ...)` 记录，日志措辞不变；设置面板初始化失败仍是
“记录并留在当前状态”，不会退出。

Config 的加载结果多了一个值类型，把警告从出参变成数据：

```cpp
struct ConfigLoadResult {
    Config config;
    std::string warnings;  // 仍是 line-prefixed、"; " 连接；干净/缺文件时为空
};

- static Config load(const std::string&, std::string*);
- static Config load(const std::string&, std::string*,
-                    std::span<const ConfigDeprecation>);
- static bool patchFile(const std::string&, const updates&, std::string*);
- Config migrateConfig(Config, int from, int to);
+ static Result<ConfigLoadResult> load(const std::string&);
+ static Result<ConfigLoadResult> load(
+     const std::string&, std::span<const ConfigDeprecation>);
+ static Result<void> patchFile(const std::string&, const updates&);
+ Result<Config> migrateConfig(Config, int from, int to);
```

契约：`load` 只在“路径存在但完全读不了”（目录、权限拒绝）时失败；缺文件仍是
Ok + 默认值 + 空警告，坏条目仍是 Ok + 警告 + 其余键生效，因此启动行为不变。
App 的 `loadConfigOrDefaults()` 在 Err 时记录 `config: <message>` 并回退默认值。
`patchFile` 的失败句（`no config path`、`bad config key: ...`、`cannot write ...`、
`write failed: ...`、`rename failed: ...`）逐字保留。`migrateConfig` 把
`from`/`to` 钳到 `[0, kConfigVersion]`（超出上界的 target 不会盖上未知版本），
仅当钳制后 `from > to`（倒序迁移）返回 Err；迁移步骤本身仍不会失败。

调用方：`App::run`/`reloadConfig`（`result->config` / `result->warnings`）、
`App::applySettings`（`patched.error().message`）、`main.cpp --import-theme`、
`ThemeSelection::validateSettings`、`Config::load` 的 `[theme] file` 预扫描。
`tests/test_config.cpp` 新增缺文件 Ok、目录路径 Err、坏条目 Ok+警告、
`migrateConfig` 倒序 Err / 越界钳制用例；`tests/test_theme.cpp` 的失败用例改为检查
`error().message`（空文件、无颜色、多 scheme、缺文件）。

## 已落地：PTY 写入背压

`Pty` 的 master fd 是非阻塞的。以前 `Pty::write()` 在 `EAGAIN` 后直接返回 false，而
`TerminalSession` 的 engine 回调忽略返回值，粘贴/鼠标上报的尾部字节会被静默丢弃。

现在写入路径是：

- 队列为空且整次写入成功：仍走零拷贝快路径，不分配、不排队。
- 内核只接受了一部分（`EAGAIN`）：未写尾部按顺序进入 `WriteQueue`；后续写入追加到队尾。
- `WriteQueue` 上限 1 MiB（按待写字节计），内部用 `offset_` 跳过已消费前缀，并在前缀
  达到缓冲区一半且超过 4 KiB 时压缩，避免每次部分写都从头部搬运。
- 队列满时丢弃最新字节，累计到 `droppedWriteBytes()`，并每个溢出 episode 只打一条
  `pty: input queue full (...); dropped N newest byte(s)`。硬错误（EIO/EBADF 等）清空
  队列、标记 fd 不可用并只记录一次，后续写入不再做系统调用。
- `TerminalSession` 的回调改为 `writeInput()`：写入失败时按 5 秒限流记录一条会话级
  警告，不再忽略 bool。
- `App` 主循环每轮对每个 tab 调用 `TerminalSession::flushWrites()`；空队列只做一次
  比较。可见/动画/设置面板打开时循环 tick 为 16 ms，隐藏时 50 ms，这就是排队字节的
  延迟上界；`IoThread` 仍只 poll `POLLIN`，没有为 `POLLOUT` 改造它。

测试：`tests/test_pty.cpp` 用脚本化 writer 覆盖部分写、EAGAIN、EINTR、硬错误、零长度、
容量溢出与 offset 压缩；再用一个先 `sleep` 后读取的真实 pty 写入 768 KiB，确认队列非空、
无丢弃、flush 后文件内容与顺序完全一致，并检查溢出告警只出现一次。

## 已落地：PTY spawn 的有界预算

新 tab 的 `Pty::spawn()` 在 UI 线程同步执行（`App::addTab` / `ensureTab` →
`TerminalSession::create`），其中要等 helper 报告 readiness 字节，再等 exec 后的 EOF。
以前这两个等待各有 500 ms 独立超时，最坏情况会卡 UI 约 1 秒。

现在：

- 整个 helper 握手只有一个 `steady_clock` deadline，总预算
  `kSpawnBudgetMs = 300`（`src/term/Pty.h`）。readiness 和 exec 两个 wait 都只使用剩余
  预算（`remainingSpawnMs(deadline, now)`），第二个 wait 不可能再拿一整份超时。
- `pollByte()` 接收 deadline 而不是 timeout，并在每次 `poll()` 前重算剩余毫秒；`EINTR`
  重试不会重新计时，预算耗尽后只剩一次非阻塞检查，因此总等待严格不超过预算。
- 正常路径不变：helper 约 4 ms 报告 ready，spawn 延迟不受影响。失败路径仍走
  `killAndReapChild()`，错误文本（`pty helper did not become ready`、
  `timed out waiting for exec in the pty helper`、helper 自身的失败信息）逐字保留。
- 剩余局限：真正卡死的 helper 仍可能让调用线程阻塞最多 `kSpawnBudgetMs`，失败路径还要
  叠加 `killAndReapChild()` 的有界 SIGKILL 回收等待。彻底消除需要异步 spawn（后台线程 /
  future + 完成回调），属于下一阶段；当前只收紧上界，不改变同步调用模型。

测试：`tests/test_pty.cpp` 的 `testSpawnBudgetDeadlineMath` 覆盖 deadline 已过、亚毫秒
截断、以及“第二个 wait 只拿到剩余预算”的算术，并锁定预算在 100-400 ms 区间；
`testFailedExecLeavesNoChild` 额外断言一次 ready 之后 exec 失败的 spawn 在
`2 × kSpawnBudgetMs` 内返回、错误文本仍是 `exec failed` 且不留下子进程（宽松上界，
避免 ASan 下的调度抖动导致 flaky）。

## 验证

- `build`：27/27 通过（新增 `popterm_schema_tests`、`popterm_theme_selection_tests`、
  `popterm_window_tests`、`popterm_platform_tests`；`popterm_window_tests` 在无 dummy
  驱动时跳过并仍计为通过）
- `build-asan`（ASan + UBSan，`UBSAN_OPTIONS=halt_on_error=1`）：27/27
- `build-ubsan`（`-fsanitize=undefined -fno-sanitize-recover=all`）：27/27
- `popterm_bench_pty`：spawn ~4 ms；关 tab UI 调用 ~0.04 ms，SIGKILL 回收在 reaper 线程（~172 ms）
- 实机 `--restart --show` → 窗口渲染（tab strip + grid + cursor）→ `--quit`：退出 0，无残留
- `Pty` move 后源对象不再误杀子进程；`UniqueFd` 覆盖 readiness/wake/session/master 四类 fd
