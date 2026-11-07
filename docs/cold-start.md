# Cold start

`tools/bench-startup.sh` is the repeatable cold-start check. It launches the
app with `POPTERM_BENCH=1`, waits for the first frame and the shell prompt,
quits through the normal `--quit` IPC command, and prints min / median / max
per `bench:` stage. Each run uses its own `TMPDIR` (and `XDG_RUNTIME_DIR` on
Linux) and a copied config, so it never talks to a real popterm instance and
leaves no process or temporary directory behind.

```bash
# Default: 5 measured runs, build/popterm.app on macOS, examples/config.toml
tools/bench-startup.sh

# CI / regression style: discard the cold first run, then measure
tools/bench-startup.sh --warmup 1 --runs 10

# Fail the run when the median process-to-first-frame exceeds 200 ms
tools/bench-startup.sh --warmup 1 --runs 5 --budget-ms 200

# App-init-bound floor: same config, but shell = "/bin/sh" (no user rc)
tools/bench-startup.sh --fast-prompt --warmup 1 --runs 5

# A specific build and config
tools/bench-startup.sh --binary build-asan/popterm.app --runs 5 \
    --config /tmp/fixed-config.toml

# Keep the per-run stderr logs for inspection
tools/bench-startup.sh --keep-logs /tmp/popterm-bench-logs
```

`--runs`, `--binary` and `--budget-ms` are the main options; `--help` lists
the rest. Without `--budget-ms` there is no pass/fail threshold: the script
exits non-zero only if a measured run never logs a first frame. With
`--budget-ms <n>` it compares the median `process -> first frame` (falling
back to `first frame` on binaries that do not log the process-entry value)
and exits 1 with a `bench-startup: budget exceeded` line when it is over.
It is not a ctest target: timing on shared/CI machines is too noisy and would
be flaky.

## Stage meanings

| stage | what it covers |
|---|---|
| `process -> run` | top of `main()` to the entry of `App::run()`: argument parsing and child-reaper startup. Logged together with the first frame |
| `config.load` | locate and parse `config.toml` (defaults on error) |
| `config.paths` | canonicalise and advertise the loaded config path for the IPC hello. Runs **after** the prewarm spawn and before `listen()` |
| `config.lang` | resolve the UI language (macOS `CFLocale`/`CFPreferences`). Runs **after** the prewarm spawn and before any rendering |
| `config.keys` | parse the `[keys]` bindings. Runs **after** the prewarm spawn and before the event loop |
| `pty` | single-instance probe plus spawning the shell on its PTY. The probe deliberately stays before the spawn |
| `spawn at` | absolute time from `App::run()` to the shell-spawn call |
| `sdl-init` | `SDL_Init(SDL_INIT_VIDEO \| SDL_INIT_EVENTS)`; on macOS this creates `NSApplication` and the Cocoa video driver |
| `window+gfx` | hidden borderless window, always-on-top, text input, `SDL_CreateRenderer`, vsync, pixel density |
| `font+atlas` | font discovery, FreeType face, glyph atlas, renderer init |
| `engine` | grid geometry, logical presentation size, resize the prewarmed tab to the real grid |
| `ipc+hotkey` | platform layer, window controller/chrome, global hotkey, single-instance socket. The tray is **not** in this stage |
| `tray setup` | `NSStatusItem` + menu construction; now after the first presented frame (or the first idle turn on a hidden start) |
| `shell prompt` | first byte from the prewarmed shell, timestamped when the loop's I/O pump sees it |
| `process -> first frame` | top of `main()` to a completed `SDL_RenderPresent` |
| `first frame` | `App::run()` start to a completed `SDL_RenderPresent`, including any wait for the shell prompt |
| `show -> first frame` | from the initial show request. At startup this includes the prompt wait; for a wake-up with a warm prompt it is the real show latency |
| `show -> fully visible` | from the show request until the show animation settles (default 220 ms animation) |

The stage timestamps start at `App::run()`. `process -> run` and
`process -> first frame` start at the top of `main()` instead, so they also
include argument parsing and the child-reaper startup; the difference between
the two first-frame values is typically 0.1–0.2 ms. The dynamic loader and
code-signature validation before `main()` are outside both measurements, so
wall-clock launch time is still a few milliseconds more than
`process -> first frame` on a cold launch.

`config.paths`, `config.lang` and `config.keys` are not needed to start the
shell, so they execute after the prewarm `newSession()` call. Their values are
still measured individually; only their position in the sequence changed.
`pty` therefore covers the single-instance probe plus the spawn itself.

## Baseline

Measured on Darwin 27.2.0 arm64 (Apple Silicon), AppleClang C++23, CMake
Release (`-O3`), SDL3/FreeType from Homebrew, ad-hoc signed `.app`. 6 runs
(1 warmup discarded, 5 measured), warm page cache, default
`examples/config.toml` (`zsh`, `prewarm = true`). This host is a development
machine, not a benchmark rig: treat the numbers as a regression baseline for
this machine and expect different absolute values on other hardware/OS builds.
Run-to-run spread is roughly ±2–4 ms. Font discovery depends on the installed
fonts; for cross-machine comparisons pin `[font] path` in the benchmark config.

| stage | min (ms) | median (ms) | max (ms) |
|---|---:|---:|---:|
| process -> run | 0.1 | 0.1 | 0.2 |
| config.load | 0.8 | 0.8 | 0.9 |
| config.paths | 0.0 | 0.0 | 0.0 |
| config.lang | 2.8 | 2.9 | 3.0 |
| config.keys | 0.0 | 0.0 | 0.0 |
| pty | 9.6 | 9.6 | 9.7 |
| spawn at (absolute) | 0.8 | 0.8 | 0.9 |
| sdl-init | 55.9 | 56.7 | 58.5 |
| window+gfx | 19.4 | 19.8 | 20.9 |
| font+atlas | 2.1 | 2.1 | 2.3 |
| engine | 0.1 | 0.1 | 0.1 |
| ipc+hotkey | 0.8 | 0.8 | 0.8 |
| tray setup (after first frame) | 8.0 | 8.2 | 8.3 |
| shell prompt | 160.2 | 160.9 | 163.3 |
| **process -> first frame** | **164.2** | **165.1** | **167.5** |
| first frame (App::run) | 164.1 | 165.0 | 167.3 |
| show -> first frame | 71.3 | 72.4 | 72.6 |
| show -> fully visible | 291.0 | 296.2 | 305.0 |

Run 1 of a fresh process is usually the same as later runs once the binary's
pages are cached. **A rebuild changes that**: the first launch after linking
pays code-signature/page-cache costs (`SDL_Init` alone was ~446 ms in an
earlier run), so benchmark with `--warmup 1` after a rebuild.

The app's own init path is ~94 ms: `SDL_Init` ~57 ms, window/renderer
~20 ms, PTY spawn ~10 ms, config ~4 ms, font atlas ~2 ms, engine and IPC
~1 ms. The first frame then waits for the prewarmed shell to emit its prompt:
on this host zsh takes ~161 ms. Different prompt frameworks move the first
frame, not popterm.

### Profiles: default is shell-rc-bound, fast prompt is init-bound

The default profile uses `examples/config.toml` (`shell = "/bin/zsh"`), so
~161 ms of the ~165 ms first frame is the user's zsh + `.zshrc` + prompt
setup. That number is **shell-rc-bound**; it says little about popterm.

`--fast-prompt` copies the config and replaces its `[term] shell` with
`/bin/sh`, which starts without user rc files:

```bash
tools/bench-startup.sh --fast-prompt --warmup 1 --runs 5
```

That is the **app-init-bound floor** for the same binary: ~107.3 ms median
first frame (`process -> first frame` ~107.4 ms), with the shell prompt at
~102.8 ms. The ~58 ms difference from the default profile is shell
configuration, not popterm. A fake shell that prints immediately and sleeps
gives the hard floor without any shell startup at all:

```bash
printf '#!/bin/sh\nprintf "ready\\n"\nsleep 30\n' > /tmp/fastshell.sh
chmod +x /tmp/fastshell.sh
sed 's|shell = "/bin/zsh"|shell = "/tmp/fastshell.sh"|' \
    examples/config.toml > /tmp/instant-prompt.toml
tools/bench-startup.sh --config /tmp/instant-prompt.toml --warmup 1 --runs 5
```

With an immediate prompt the floor is **~106.8 ms median (104.6–108.5 ms)**:
~94 ms of init plus ~13 ms from the show request to the first present. The
remaining init is almost entirely SDL3/Cocoa (`SDL_Init` ~57 ms,
window+renderer ~20 ms); terminal-specific work (PTY ~10 ms, font atlas
~2 ms, engine 0.1 ms) is ~12 ms.

### Shell-spawn ordering (this pass)

`resolveUiLanguage` (~2.9 ms median on macOS: `CFLocaleCopyPreferredLanguages`
+ `CFLocaleCopyCurrent` + `CFPreferences`), the config-path canonicalisation
(<0.1 ms) and `loadBindings` (<0.1 ms) used to run before the prewarm
`newSession()`. They are needed for UI text, IPC hello and key events, not to
start the shell, so they now run immediately after the spawn and before SDL
init. The single-instance probe stays before the spawn, and `cfg_` is fully
loaded before it.

Before/after on the same host and session (5 measured + 1 warmup, default
config):

| | before | after | delta |
|---|---:|---:|---:|
| spawn at (App::run -> spawn) median | 3.7 ms | 0.8 ms | **-2.9 ms** |
| first frame (App::run) median | 165.9 ms | 165.0 ms | -0.9 ms |
| process -> first frame median | 166.0 ms | 165.1 ms | -0.9 ms |
| shell prompt median | 162.0 ms | 160.9 ms | -1.1 ms |
| pty stage median | 9.7 ms | 9.6 ms | ~0 |

The spawn gain is consistent (~2.9 ms in every A/B pair). The end-to-end
first-frame gain is ~1 ms and inside this host's ±2–3 ms run-to-run spread,
because shell startup itself varies by several ms; it never regressed in the
interleaved A/B runs. No user-visible behaviour changed: same shell, same
environment, same failure messages.

## Earlier startup changes (tray + prompt wait)

Two changes, both invisible except for the timing:

1. **Tray after the first frame.** `setupTray()` used to run before the loop.
   `NSStatusItem` + menu construction costs ~8 ms and is not needed to paint.
   It now runs at the end of the loop turn that presents the first frame, or
   on the first idle turn when the popup starts hidden (no frame pending, so
   the menu is never late). Hotkey and IPC registration stay eager.
   Isolated cost: `ipc+hotkey` drops from ~9.1 ms to ~0.8 ms; a new
   `tray setup` line (~8.1 ms) appears after the first frame.

2. **Prompt-wait tick.** The event loop used a 50 ms timeout while the window
   was hidden. A show queued behind the shell's first output is exactly that
   state, and the I/O pump runs after the event wait, so the first frame could
   lag the prompt by up to 50 ms. `wc_.isPendingShow()` now selects a 1 ms
   timeout; the wait is bounded by the existing 1.2 s prompt deadline and then
   returns to the normal 16/50 ms tick. This removed the quantization visible
   in the old numbers (first frame 168–223 ms, bimodal) and is the larger part
   of the improvement under a real prompt.

Measured before/after on the same host and session (5 runs each, default
config):

| | before | after | delta |
|---|---:|---:|---:|
| first frame median | 217.9 ms | 162.9 ms | **-55.0 ms** |
| first frame min–max | 168.5–222.6 ms | 161.8–168.7 ms | spread collapsed |
| ipc+hotkey median | 9.1 ms | 0.8 ms | -8.3 ms |
| tray setup | (inside ipc+hotkey) | 7.9 ms after first frame | moved |

With an immediate prompt the before/after is ~113.8 ms → ~103.7 ms median
(~10 ms), which is the tray move plus the removal of the 50 ms wait
quantization (the immediate prompt is already available when the loop starts).

### Candidates that were not moved

Temporary probes on the same build measured these before deciding (single-run
values, so treat the sub-millisecond entries as upper bounds):

| candidate | cost | decision |
|---|---:|---|
| `applyWindowChrome` (rounded corners/shadow) | 0.4 ms | keep eager: corners/shadows would be visibly wrong for the first frame |
| `SDL_StartTextInput` | 0.2 ms | keep eager: no IME in flight at startup, but below the 1–2 ms threshold |
| first `updateTextInputArea` | < 0.01 ms | keep: the call is a comparison plus at most one SDL call |
| `registerHotkey` | 0.1 ms | keep eager: required before the loop |
| `single_.listen` | 0.1 ms | keep eager: IPC must be live before the loop |
| window creation / renderer / font atlas | ~19 + ~2 ms | cannot defer: needed to paint |

The rule used: only move work that is invisible for a frame **and** costs at
least 1–2 ms. The tray was the only item that passed both tests.

## Remaining time and why a native backend is out of scope

The remaining cold-start time is not terminal emulation work:

- ~76 ms is SDL3/Cocoa initialization and window/renderer creation (`SDL_Init`
  ~57 ms, hidden window + renderer ~20 ms). The SDL video driver creates
  `NSApplication`, the hidden window and a Metal-backed renderer before
  anything can be painted. Config, PTY, font atlas and grid add ~16 ms.
- On the default config, the first frame then waits for the prewarmed shell
  prompt (~161 ms here). That is the user's zsh/prompt configuration, not
  popterm; `prewarm = true` already overlaps the spawn with SDL init, and the
  1.2 s `kPromptWaitMs` deadline prevents a silent shell from hiding the popup
  forever.
- Terminal-specific work after that is ~12 ms (PTY prewarm, font atlas, grid).

Ghostty-macOS numbers (~45–95 ms in community benchmarks) come from a native
AppKit + Metal shell, not from a cross-platform toolkit. To go meaningfully
below ~100 ms, popterm would need to replace SDL's window/event/renderer layer
with direct AppKit + Metal (and probably its own font atlas/GPU submission
path). That is a platform/render rewrite, not a startup refactor, and is out of
scope for v1. The item this baseline closes was exactly that conclusion:
further cold-start gains require the native macOS backend.
