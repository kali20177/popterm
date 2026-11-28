# popterm 文档

| 文档 | 类别 | 写什么 |
|---|---|---|
| [usage.md](usage.md) | 参考 | 命令、按键、设置面板、Wayland 降级、shell 集成 |
| [configuration.md](configuration.md) | 参考 | 全部配置键、动画风格、主题、字体 |
| [building.md](building.md) | 操作手册 | 依赖的实际用法、preset、模块与源码布局 |
| [packaging.md](packaging.md) | 操作手册 | dmg 与 deb 打包、apt 草图、自动更新 |
| [performance.md](performance.md) | 参考 | 冷启动、唤醒延迟、PTY 创建与回收、内存、与其他终端的对比 |
| [limitations.md](limitations.md) | 参考 | 未实现的行为、平台限制、没做端到端验证的路径 |
| [dependencies.md](dependencies.md) | 参考兼操作手册 | 版本下限、配置期检查、升级清单 |
| [upgrade-strategy.md](upgrade-strategy.md) | 规范性 | 应用、配置、主题、IPC 与依赖的升级规则 |
| [命令标记条-规格.md](命令标记条-规格.md) | 规格 | OSC 133 命令标记条的语义、几何、交互与三段式上线 |
| [窗口缩放与层级-规格.md](窗口缩放与层级-规格.md) | 规格 | 可缩放、可移动、非置顶窗口：层级、原生缩放、整格吸附、tab 栏拖动、平台限制 |
| [窗口动画-规格.md](窗口动画-规格.md) | 规格 | 登场与退场动画风格：auto、fade、scale、slide、wipe、crt；能力探测与平台降级 |
| [窗格分屏-规格.md](窗格分屏-规格.md) | 规格 | 一个 tab 内的递归二分窗格：拆分、焦点、关闭、分隔条、窗口尺寸与整格吸附 |
| [命令输入按键-规格.md](命令输入按键-规格.md) | 规格 | 命令输入按键：macOS Option 的合成字符与 Meta、按词移动归 shell、窗格焦点默认分平台 |
| [终端快捷键补全-规格.md](终端快捷键补全-规格.md) | 规格 | 传统控制字节兼容、macOS Cmd 编辑键、清屏快捷键与本批推迟项 |
| [终端日常使用补全-规格.md](终端日常使用补全-规格.md) | 规格 | OSC 52/8、键盘协议、跨行搜索、选择模型、缩放、tab/窗格操作、工作目录与通知的实现与验收记录 |
| [architecture-refactor.md](architecture-refactor.md) | 历史 | 2026 年那次重构的记录、不变式与验证 |
| [跨平台弹出式终端-设计方案.md](跨平台弹出式终端-设计方案.md) | 历史设计 | 架构基线、取舍与接口草图 |

给 agent 的说明在 [AGENTS.md](../AGENTS.md)。根 [README](../README.md) 只做入口，
其余内容都从这里进去。

实测数字只写在 `performance.md`；版本下限和升级检查只写在 `dependencies.md`；
已知缺口只写在 `limitations.md`。
