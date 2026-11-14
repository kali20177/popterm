# Shell 集成（OSC 133 命令标记）

可直接粘贴的片段，用来发出 popterm 标记条所消费的四个 shell 集成序列。在 rc
文件里加载其中一个：

```bash
# ~/.zshrc
source /path/to/popterm/examples/shell-integration/popterm-integration.zsh
```

```bash
# ~/.bashrc
source /path/to/popterm/examples/shell-integration/popterm-integration.bash
```

两个片段都会自我约束：只在交互式 shell 里注册，跳过 `TERM=dumb`，并导出
`POPTERM_SHELL_INTEGRATED`，所以重复 source 和嵌套 shell 都不会重复注册。最外层
已集成的 shell 拥有这些标记，子 shell（包括 ssh 或 tmux 里的）保持静默。在其他
提示符集成之后加载片段，这样它能接着它们可能装好的 DEBUG trap 往下串（bash）。

## 四个序列各自做什么

| 序列 | 发出时机 | 含义 |
|---|---|---|
| `ESC ] 133 ; A BEL` | 提示符绘制之前 | 提示符开始；锚定这条命令在标记条上的行 |
| `ESC ] 133 ; B BEL` | `PS1` 末尾（用 `%{%}` / `\[..\]` 包起来，零宽） | 提示符结束；记下输入开始的列，悬停预览才能显示命令文本 |
| `ESC ] 133 ; C BEL` | 命令执行之前（zsh 的 `preexec` / bash 的 DEBUG trap） | 命令开始 |
| `ESC ] 133 ; D ; <code> BEL` | 命令结束时带上退出码 | 命令完成；非零退出码把这一行标红 |

四个序列都用 BEL 结尾，写法和 iTerm2、WezTerm 的集成脚本一致。片段只检查
`TERM != dumb`，其余情况无条件发出：这些序列是被动的，不认识它们的终端直接忽略。

## 验证

1. 加载片段，启动 popterm（`popterm --show`），跑几条能产生足够输出、需要滚动的
   命令（比如 `cargo build`、`ls -R`）。一旦有可滚动历史且至少有两条命令，右缘
   的标记条就会出现；各行构成一条居中的紧凑阶梯。
2. 跑一条失败的命令（比如 `sh -c 'exit 3'`）。它那一行会变成红色（主题里的 ANSI
   红）。
3. 悬停某一行：提示框显示命令文本、输出的末尾，以及 `✓` 或 `✗ exit N`。点击会
   跳过去，让那条命令的提示符行对齐视口顶部。

## 第三方集成

popterm 这一侧只是 OSC 133 的被动监听者：如果你的 shell 已经在发这些序列
（VS Code 的「Shell Integration」、WezTerm 的 `wezterm.sh`，或 iTerm2 的 shell
集成脚本），标记条零配置就能用，上面的片段也不需要。只发了协议一部分的 shell
会平稳降级：没有 `B` 时悬停预览里没有命令文本，但行照样出现。
