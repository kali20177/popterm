# Shell 集成（OSC 133 命令标记）

这些片段发出 popterm 标记条所消费的四个 shell 集成序列。最省事的方式是在
popterm 设置面板的「终端」页找到「Shell 集成」卡片，确认检测到的 shell 和启动
文件后点「安装」：它会自动选择下列对应片段，写入 popterm 配置目录的
`shell-integration/`，并往启动文件追加一行 `source`。也可以在配置里手动加载
其中一个。

## 设置面板安装的落点

- bash：按 bash 登录 shell 的顺序取第一个存在的 `~/.bash_profile`、
  `~/.bash_login`、`~/.profile`，都不存在时创建 `~/.bash_profile`。popterm
  以 `-bash` 登录 shell 启动，所以不会去读除非被启动文件 source 的
  `~/.bashrc`。
- zsh：`$ZDOTDIR/.zshrc`，没有设置 `ZDOTDIR` 时是 `~/.zshrc`；`ZDOTDIR`
  必须是绝对路径，相对路径无法确定启动文件。
- fish：`$XDG_CONFIG_HOME/fish/config.fish`，没有设置 `XDG_CONFIG_HOME`
  时是 `~/.config/fish/config.fish`。

脚本写到 popterm 配置目录下的 `shell-integration/`（Linux 默认
`~/.config/popterm`，macOS 是 `~/Library/Application Support/popterm`；
`--config`/`POPTERM_CONFIG` 不改变脚本目录）。重复安装只刷新脚本文件，不会
重复追加加载行；新标签页生效，已经打开的 shell 需要重启。`sh`/`dash` 等其他
shell 暂不支持一键安装，面板不显示安装按钮。

## 手动加载

```bash
# ~/.zshrc
source /path/to/popterm/examples/shell-integration/popterm-integration.zsh
```

```bash
# bash 实际读取的登录启动文件
source /path/to/popterm/examples/shell-integration/popterm-integration.bash
```

```fish
# ~/.config/fish/config.fish（放在文件末尾）
source /path/to/popterm/examples/shell-integration/popterm-integration.fish
```

三个片段都会自我约束：只在交互式 shell 里注册，跳过 `TERM=dumb`，并导出
`POPTERM_SHELL_INTEGRATED`，所以重复 source 和嵌套 shell 都不会重复注册。最外层
已集成的 shell 拥有这些标记，子 shell（包括 ssh 或 tmux 里的）保持静默。在其他
提示符集成之后加载片段，这样它能接着它们可能装好的钩子往下串（bash 的 DEBUG
trap），fish 的片段也会包住之前的 `fish_prompt`。

## 四个序列各自做什么

| 序列 | 发出时机 | 含义 |
|---|---|---|
| `ESC ] 133 ; A BEL` | 提示符绘制之前 | 提示符开始；锚定这条命令在标记条上的行 |
| `ESC ] 133 ; B BEL` | 提示符末尾（zsh 用 `%{%}` / bash 用 `\[..\]` 包起来，零宽；fish 在 `fish_prompt` 之后） | 提示符结束；记下输入开始的列，悬停预览才能显示命令文本 |
| `ESC ] 133 ; C BEL` | 命令执行之前（zsh 的 `preexec` / bash 的 DEBUG trap / fish 的 `fish_preexec`） | 命令开始 |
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
