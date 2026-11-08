# Shell integration (OSC 133 command marks)

Ready-to-paste snippets that emit the four shell-integration sequences
popterm's marker rail consumes. Source one of them from your rc file:

```bash
# ~/.zshrc
source /path/to/popterm/examples/shell-integration/popterm-integration.zsh
```

```bash
# ~/.bashrc
source /path/to/popterm/examples/shell-integration/popterm-integration.bash
```

Both snippets guard themselves: they only register in interactive shells,
they skip `TERM=dumb`, and they set `POPTERM_SHELL_INTEGRATED` (exported) so
re-sourcing and nested shells never double-register -- the outermost
integrated shell owns the marks, a child shell (including over ssh or inside
tmux) stays silent. Source the snippet after other prompt integrations so
it can chain a DEBUG trap they may have installed (bash).

## What each sequence does

| sequence | emitted | meaning |
|---|---|---|
| `ESC ] 133 ; A BEL` | before the prompt is drawn | prompt start; anchors the command's rail row |
| `ESC ] 133 ; B BEL` | at the end of `PS1` (`%{%}` / `\[..\]`-wrapped, zero width) | prompt end; records the column where the typed input starts, so hover previews show the command text |
| `ESC ] 133 ; C BEL` | before the command runs (zsh `preexec` / bash DEBUG trap) | command start |
| `ESC ] 133 ; D ; <code> BEL` | with the exit code when the command finished | command done; non-zero codes paint the row red |

All four use the BEL terminator, the same spelling as the iTerm2 and WezTerm
integration scripts. The snippets only check `TERM != dumb` and are otherwise
unconditional: the sequences are passive and any terminal that does not know
them ignores them.

## Verifying

1. Source the snippet, start popterm (`popterm --show`) and run a handful of
   commands that produce enough output to scroll (e.g. `cargo build`, `ls -R`).
   The right-edge rail appears once there is scrollable history and at least
   two commands; its rows form a compact centred ladder.
2. Run a failing command (e.g. `sh -c 'exit 3'`). Its row turns red
   (the theme's ANSI red).
3. Hover a row: a tooltip shows the command text, the tail of its output and
   `✓` or `✗ exit N`. Click it to jump so the command's prompt line aligns
   with the viewport top.

## Third-party integrations

popterm's terminal side is a passive listener on OSC 133: if your shell
already emits the sequences -- VS Code's "Shell Integration", WezTerm's
`wezterm.sh`, or the iTerm2 shell integration scripts -- the marker rail
works with zero configuration and the snippets above are not needed. A shell
emitting only part of the protocol degrades gracefully: without `B` the
hover preview shows no command text, the rows still appear.
