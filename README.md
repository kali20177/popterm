# popterm

A lightweight, hotkey-driven terminal for macOS and Debian-style Linux.

- Design: [`docs/跨平台弹出式终端-设计方案.md`](docs/跨平台弹出式终端-设计方案.md)
- Architecture refactor plan: [`docs/architecture-refactor.md`](docs/architecture-refactor.md)
- Upgrade strategy: [`docs/upgrade-strategy.md`](docs/upgrade-strategy.md)
- Dependency policy: [`docs/dependencies.md`](docs/dependencies.md)
- Reverse-engineering notes that informed it: [`../Nutty-逆向分析.md`](../Nutty-逆向分析.md)

## Status (M0–M2 complete; v1.2: tabs, i18n, themes)

Working:

- resident process, hidden `SDL_Window`, global hotkey, `--toggle/--show/--hide`
- single-instance Unix socket IPC (`popterm --toggle` from a desktop shortcut)
- placement modes with animated transitions: `center`, `cursor-screen`,
  `dropdown-top` (global drop-down), `bottom`, `left`, `right`
- PTY (`posix_openpt` + a `posix_spawn` re-exec helper that setsid/opens the
  slave; readiness/exec pipe) and a dedicated I/O thread
- libvterm parser + reference screen, 256-colour/truecolor, wide cells, cursor
- FreeType glyph rasterisation at the display's pixel density (glyphs stay
  native-resolution on HiDPI output), 1024²/2048² RGBA atlas, one batched
  `SDL_RenderGeometry` call per frame
- byte-limited scrollback with a sticky viewport, wheel/keyboard scrolling and
  alternate scroll (wheel → Up/Down) in full-screen applications
- selection: drag, double-click word, triple-click line, highlight overlay and
  copy/paste through the system clipboard
- font fallback chain: CJK/symbols from platform fonts, colour emoji (Apple
  Color Emoji / Noto Color Emoji) rasterised into the same RGBA atlas
- real bold/italic faces where the family provides them — collection faces
  (Menlo.ttc ships Regular/Bold/Italic/BoldItalic) *and* sibling files
  (`DejaVuSansMono-Bold.ttf`, `Arial Narrow Bold.ttf`). Synthetic embolden is
  only the last resort
- default primary face: macOS **Menlo-Regular** (what Terminal.app uses);
  Linux tries DejaVu Sans Mono → Liberation Mono → Noto Sans Mono by absolute
  path (Debian/Ubuntu layout), see the font section below
- IME: preedit text is drawn inline at the cursor (underlined, block cursor
  suppressed) and the native candidate window is positioned with
  `SDL_SetTextInputArea`; only committed text reaches the PTY
- right-click context menu with Copy/Paste/Settings (Copy greys out when
  nothing is selected); hover highlight, shadow/border, click-outside and
  Escape dismiss
- settings panel (Dear ImGui) for font/theme/window/terminal/behaviour/
  shortcuts, writing back only the keys you changed while preserving comments;
  opened with `Cmd/Ctrl+,`, the context menu, or `popterm --settings`
- ImGui is created lazily on the first open and destroyed when the panel
  closes, so neither cold start nor an idle resident pays for it
- configurable scrolling/copy/paste keybindings in `[keys]`, with the same
  syntax as the global hotkey and graceful fallback on typos
- rounded corners and a drop shadow (macOS), configurable default cursor
  style/blink and visual/audible/off bell
- window title from OSC 0/2; DECSCUSR still overrides the configured cursor
- thin tab strip with one shell per tab: `+` to open, `×` to close, click to
  switch, and a gear icon at the far right that opens the settings panel. A
  configured strip height is promoted to at least 20 px so the icons and close
  crosses stay inside and clickable; the `+` hides when the window is too
  narrow to hold it beside the gear, and labels elide without running into the
  close reserve
- settings UI in English or Chinese (`[app] language`, follows the OS by
  default) with a merged CJK font; whole-window opacity slider
- named themes with complete 16-colour ANSI palettes; Alacritty colour blocks
  paste directly into the config, and `--import-theme` converts Windows
  Terminal JSON / iTerm2 `.itermcolors`
- TOML config, reloaded with `--reload` or the IPC command (no file watcher yet)

Not yet implemented (next milestones): HarfBuzz shaping and grapheme clusters
(ZWJ emoji/combining marks render as separate cells), configurable fallback
fonts, kitty/sixel, Wayland `layer-shell` placement, tray icon, `.deb`/`.dmg`
packaging.

## Terminal controls

| input | action (default binding, all rebindable in `[keys]`) |
|---|---|
| wheel | scroll history; in the alternate screen without mouse reporting, sends Up/Down |
| `Ctrl+Shift+Up` / `Ctrl+Shift+Down` | scroll one line (`scroll_up` / `scroll_down`) |
| `Shift+PageUp` / `Shift+PageDown` | scroll one page (`page_up` / `page_down`) |
| `Ctrl+Shift+Home` / `Ctrl+Shift+End` | oldest history / live screen (`scroll_top` / `scroll_bottom`) |
| drag, double-click, triple-click | select range, word, line |
| `Cmd+C` / `Ctrl+Shift+C` | copy the selection (`copy`) |
| `Cmd+V` / `Ctrl+Shift+V` | paste (`paste`) |
| right-click | context menu (Copy / Paste / Settings); Shift+right-click when a full-screen app owns the mouse |
| `Cmd+,` / `Ctrl+,` | open the settings panel (`settings` binding) |
| click a tab / `×` / `+` | switch, close, or open a tab (strip above the grid) |
| `Cmd+T` / `Ctrl+Shift+T` | new tab (`new_tab`) |
| `Cmd+W` / `Ctrl+Shift+W` | close the active tab (`close_tab`) |
| `Ctrl+Tab` / `Ctrl+Shift+Tab` | next / previous tab (`next_tab` / `prev_tab`) |

The defaults are `super+c` / `super+v` on macOS and `ctrl+shift+c` /
`ctrl+shift+v` elsewhere. An empty binding string disables it. `settings`
opens the settings panel (`super+comma` on macOS, `ctrl+comma` elsewhere).

Any other keystroke returns the viewport to the live screen. `scrollback_bytes
= 0` in `[term]` disables history.

## Settings panel

`Cmd/Ctrl+,`, the context menu's **Settings** item, or `popterm --settings`
opens an in-window settings panel as an overlay. It edits the same options as
the file (font, theme, placement/size/animation, **opacity**, scrollback,
cursor, bell, focus behaviour, language, keybindings) and applies them when you
press **Apply & Save**. The panel is available in English and Chinese: the
Language dropdown switches immediately, and `[app] language = "auto"` follows
the OS locale. A CJK font is merged into the UI atlas so Chinese labels never
render as boxes.

Saving patches only the keys that changed, in place: comments, ordering and
keys the UI does not know about are preserved. **Cancel** closes without
writing or applying anything; **Esc** does the same and works even while a
text field is focused (an open dropdown consumes the first Esc itself).
`Cmd/Ctrl+S` applies even while editing a field. Choosing **Custom** in the
Theme dropdown detaches the current colours from a preset or theme file
without changing them; reload reproduces exactly those colours.

The panel is built with [Dear ImGui](https://github.com/ocornut/imgui) using its
SDL3/SDLRenderer3 backends and fetched at configure time from the Gitee mirror
[`kali_mufasa/imgui`](https://gitee.com/kali_mufasa/imgui) (a mirror of
upstream, pinned to `v1.93.0`). The ImGui context is created lazily when the
panel opens and destroyed when it closes, so neither the resident terminal nor
its idle memory footprint includes the UI atlas. For offline
builds, point CMake at a local checkout:
`-DFETCHCONTENT_SOURCE_DIR_IMGUI=/path/to/imgui`.

## Build

macOS (Homebrew; Xcode 15+ / AppleClang 15+ for C++23):

```bash
brew install sdl3 freetype cmake ninja
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/popterm.app/Contents/MacOS/popterm --config examples/config.toml --show
```

Linux (Debian/Ubuntu) needs SDL3 ≥ 3.4, FreeType, Xlib, CMake and a C++23
compiler (GCC 12+ or Clang 16+). SDL3 is not packaged in Debian 12 / Ubuntu
22.04, so vendor or build it (the project is set up to link `sdl3` through
pkg-config). Ubuntu 22.04's default GCC 11 is too old; install `g++-12` and
point CMake at it:

```bash
sudo apt install build-essential g++-12 cmake ninja-build pkg-config libfreetype-dev libx11-dev
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=g++-12
cmake --build build
./build/popterm --help
```

## Usage

```bash
popterm --show        # start (or reuse the resident instance) and show
popterm --toggle      # show/hide
popterm --hide
popterm --restart     # quit the running instance and start this binary
popterm --settings    # open the settings panel
popterm --reload      # reload the config of the running instance
popterm --quit
```

A running instance keeps the binary it was started from: `--show` and
`--toggle` talk to it, they do not load a rebuilt copy. Use `--restart` after
rebuilding (it asks the old process to exit and starts the current binary).
Only one resident process can run — a second plain launch logs
`another popterm instance is running` and exits instead of stealing the socket.

On Wayland there is no global-hotkey protocol. `popterm` logs a hint and you
bind `popterm --toggle` in the desktop's custom shortcut settings (GNOME:
Settings → Keyboard → Custom Shortcuts). On X11 the app grabs the hotkey
itself with `XGrabKey`; on macOS it uses Carbon `RegisterEventHotKey`
(no Accessibility permission required).

## Configuration

See [`examples/config.toml`](examples/config.toml). Resolution order:

1. `--config <path>`
2. `POPTERM_CONFIG`
3. macOS `~/Library/Application Support/popterm/config.toml`
4. Linux `$XDG_CONFIG_HOME/popterm/config.toml` or `~/.config/popterm/config.toml`

Animation knobs (`[window]`):

| key | values | meaning |
|---|---|---|
| `placement` | `center`, `cursor-screen`, `dropdown-top`, `bottom`, `left`, `right` | where the window rests |
| `animate` | `true`/`false` | enable the transition |
| `duration_ms` | int | 0 = instant |
| `ease` | `linear`, `outcubic`, `outquint`, `inoutcubic`, `outback` | easing curve |
| `margin` | int | distance from the screen edge (drop-down) |
| `opacity` | 0..1 | window opacity |

Adding a placement is a two-step change in `src/core/Transition.h`
(`PlacementMode` + the target/hidden-state switches); the state machine in
`src/app/WindowController.cpp` needs no changes.

Other keys:

| key | values | meaning |
|---|---|---|
| `[app] hide_on_focus_loss` | `true`/`false` | hide when another window takes focus |
| `[app] hide_delay_ms` | 0..10000 | grace period before hiding (0 = immediate) |
| `[app] language` | `auto`/`zh`/`en` | settings language; locale spellings (`zh-CN`, `zh_CN`, `Chinese`, `en-US`, …) are accepted and stored canonically; `auto` follows the OS |
| `[window] opacity` | 0.30..1.00 | whole-window transparency (text fades too) |
| `[window] corner_radius` | 0..64 | rounded corners (macOS; needs a transparent window) |
| `[window] shadow` | `true`/`false` | drop shadow (macOS) |
| `[term] scrollback_bytes` | int | history budget; 0 disables scrollback |
| `[term] cursor_style` | `block`/`underline`/`bar` | default cursor; DECSCUSR overrides |
| `[app] quit_on_shell_exit` | `true`/`false` | `true` quits popterm when the shell exits; `false` (default) hides the popup and keeps the hotkey/resident process |
| `[term] cursor_blink` | `true`/`false` | blink the cursor |
| `[term] bell` | `visual`/`audible`/`off` | BEL handling |
| `[keys] hotkey` | combo | global show/hide hotkey |
| `[keys] scroll_up`, `scroll_down`, `page_up`, `page_down`, `scroll_top`, `scroll_bottom`, `copy`, `paste`, `new_tab`, `close_tab`, `next_tab`, `prev_tab` | combo or `""` | terminal bindings (empty disables) |
| `[tabs] show` | `true`/`false` | show the tab strip (its right edge holds the settings gear) |
| `[tabs] height` | 0..200 | strip height in points; 0 fits the font's line height |
| `[font] path` | file path | explicit font file; required for Nerd Font icons |
| `[font] size`, `line_height` | int, float | glyph size and line spacing |
| `[theme] name` | preset slug | base theme with a full 16-colour palette |
| `[theme] file` | file path | load an external theme (Alacritty / WT JSON / iTerm2) |
| `[theme] background`, `foreground` | `#rrggbb`/`#rrggbbaa` | base colours (override the preset; alpha is ignored) |
| `[colors.*]` | Alacritty blocks | `[colors.primary]`, `[colors.normal]`, `[colors.bright]`, `[colors.cursor]`, `[colors.selection]` |

## Themes

`[theme] name` selects one of the built-in schemes and brings its complete
16-colour ANSI palette:

`catppuccin-mocha`, `catppuccin-latte`, `nord`, `solarized-dark`,
`gruvbox-dark`, `tokyo-night`.

Explicit `background`/`foreground`/`cursor`/`selection`/`palette` values and
Alacritty `[colors.*]` blocks override the preset, regardless of where they
appear in the file. This is intentional: a pasted colour block is a manual
override. While `theme.name` or `theme.file` is selected, the settings panel
also writes the first 16 palette colours, so a preset switch cannot be undone
by an older imported/overridden palette on the next reload. The same is true
for the four base colours when the base theme changes, so choosing **Custom**
keeps the colours currently on screen instead of snapping back to the default
preset. The settings panel's Theme dropdown applies a whole preset in one step;
selecting a preset also clears `theme.file`.

Resolution order is `theme.name` → `theme.file` → explicit `[theme]`/
`[colors.*]` values. A file that fails to load is never reported as active
(`theme.file` stays empty and the preset/default remains).

`theme.palette` may be written across several lines:

```toml
[theme]
palette = [
  "#45475a",
  "#f38ba8",  # comments are fine
  # ...
]
```

A malformed key is skipped and logged; the rest of the file still applies.
More than 256 palette entries is warned about and truncated to 256.

**Paste an Alacritty theme directly.** Blocks from the `alacritty-theme`
collection work unchanged:

```toml
[colors.primary]
background = "#1e1e2e"
foreground = "#cdd6f4"

[colors.normal]
black = "#45475a"
red = "#f38ba8"
# ... green/yellow/blue/magenta/cyan/white

[colors.bright]
black = "#585b70"
# ...

[colors.cursor]
cursor = "#f5e0dc"     # "text" is accepted and ignored

[colors.selection]
background = "#585b70"
```

**External files.** `[theme] file = "~/themes/nord.toml"` (relative paths are
resolved against the config file; `~` and `~user` are expanded) loads
Alacritty TOML, Windows Terminal colour scheme JSON, or iTerm2 `.itermcolors`.
The format is detected from the file's basename extension (a dot in a
directory does not count) and from the content, with a UTF-8 BOM ignored. A
Windows Terminal file must contain at least one scheme object; if it is a full
`settings.json` with several entries under `"schemes"`, pick one:

```sh
popterm --import-theme settings.json --scheme "One Half Dark"
```

A file with no recognised colours is rejected rather than silently replacing
the current theme.

**Import into the config.** Convert a scheme once and store it inline:

```sh
popterm --import-theme ~/Downloads/Nord.itermcolors
popterm --import-theme ~/Downloads/tokyo-night.json
popterm --import-theme ~/Downloads/settings.json --scheme "One Half Dark"
```

This patches `[theme]` in place (comments, inline comments, CRLF line endings
and unknown keys preserved) and sends `reload` to a running instance. The
message names the patched config file; a resident only reloads it when it was
started with the same `--config` (or `POPTERM_CONFIG`). `--import-theme`
without a non-empty path is a usage error (exit 2).

### Default font

Without `[font] path` the provider opens probe paths in order and uses the
first that exists:

| platform | primary candidates | fallbacks (glyph lookup) |
|---|---|---|
| macOS | `/System/Library/Fonts/Menlo.ttc`, `SFNSMono.ttf`, `Supplemental/Andale Mono.ttf` | Hiragino Sans GB, Arial Unicode, Apple Symbols, Apple Color Emoji |
| Linux | `/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf`, `.../liberation/LiberationMono-Regular.ttf`, `.../noto/NotoSansMono-Regular.ttf` | Noto Sans CJK (three layouts), DejaVu Sans, Noto Color Emoji, Symbola |

The list is path-based (no fontconfig): a distribution that installs fonts
elsewhere (Fedora's `dejavu-sans-mono-fonts`, Arch, NixOS) needs
`[font] path` pointing at the file. Startup logs the resolved face, e.g.
`font: Menlo-Regular at 14px -> cell 8x18, ascent 13.0 (raster 1.00x, 16 faces, 4 bold, 2 italic)`.

Bold/italic come from the family's own faces: collection faces inside a `.ttc`,
or sibling files next to the primary (`DejaVuSansMono-Bold.ttf`,
`LiberationMono-Bold.ttf`, `Arial Narrow Bold.ttf`). Only when a family has no
such face is the glyph emboldened synthetically (1px horizontal smear), which is
also what most CJK fallbacks get.

### Nerd Fonts

Nerd Font icons live in the Unicode Private Use Area and only exist in patched
fonts. Installed Nerd Font **Mono** files under `~/Library/Fonts` and
`/Library/Fonts` (or `/usr/share/fonts`, `/usr/local/share/fonts`,
`~/.local/share/fonts` on Linux) are discovered automatically and prepended to
the fallback chain, so `lsd`/`eza` icons, Powerline separators, devicons, Font
Awesome and Material Design glyphs render without configuration. Set
`[font] path` to use a Nerd Font as the *primary* face (metrics come from it):

```toml
[font]
path = "/Users/you/Library/Fonts/JetBrainsMonoNerdFontMono-Regular.ttf"
size = 16
```

The Mono variants keep every icon inside a single cell; the proportional
"Propo" variants are also usable, but wide icons get scaled down to the cell.
CJK and colour-emoji fallback keep working with a Nerd Font as the primary.
Glyphs are allowed a small overhang (Powerline separators are 1px wider and a
few pixels taller than the cell) so tiled bars stay seamless.

Setting `POPTERM_BENCH=1` in the environment makes the app log stage timings
(config, SDL init, window/renderer, fonts, PTY) plus show-to-first-frame and
show-to-fully-visible latency.

## Layout

```
src/core      value types, transition math, logging, hotkey parsing, theme presets/import, locale
src/term      libvterm wrapper, PTY, I/O thread
src/render    FreeType glyphs, atlas, SDL geometry batching
src/app       app shell, window controller/animations, config, IPC
src/ui        Dear ImGui settings panel (lazily initialised), tab strip layout
src/platform  macOS (Carbon/AppKit) and Linux (X11/portal) shims
```

## Measured on macOS (Release, arm64)

| metric | value |
|---|---|
| binary | ~1.4 MB (SDL3/FreeType dynamic; ImGui is statically linked) |
| physical footprint | ~23 MB idle before the settings panel is ever opened; ~27 MB with a full 8 MB scrollback and fallback fonts; while the panel is open it adds the ~25 MB ImGui CJK atlas, which is released again when the panel closes |
| threads | 3 (main + I/O + child reaper) |
| cold start (`POPTERM_BENCH`, warm caches) | ~140–160 ms to first frame: SDL init ~85–105 ms, window+renderer ~22–32 ms, PTY+fonts+engine ~5–8 ms |
| SDL floor (same machine, blank window, no terminal) | ~95–120 ms |
| wake-up latency | ~12–23 ms to first frame; "fully visible" ~235–245 ms including the 200 ms animation |
| settings open (`--settings` or the gear) | ~55–60 ms extra for the ImGui context + font atlas (incl. CJK merge), paid on every open (the context is destroyed on close) |

Cold start is essentially the SDL3/Cocoa floor: there is only ~5–10 ms of
terminal-specific work left to remove. A very first launch after a rebuild also
pays about 1 s of code-signature validation (`SDL_Init` alone shows ~740 ms),
so benchmark warm-cache runs, not the first one.

### PTY spawn and tab teardown

`popterm_bench_pty` measures the spawn and teardown paths without SDL
(`cmake --build build --target popterm_bench_pty`, then run it). Numbers below
are 3 runs, `-O3`, same machine; the "before" column was compiled from
`c1b36c6` (the commit before the re-exec helper):

| phase | before (`fork`, blocking) | after (helper + reaper) |
|---|---|---|
| spawn (mean) | 2.85 ms | 4.22 ms |
| spawn with a concurrent allocating thread | 1.77 ms | 3.02 ms |
| close tab, child exits on SIGHUP | 10.9 ms UI block | 0.02 ms |
| close tab, child ignores SIGHUP | 174.4 ms UI block | 0.04 ms (reaped off-thread at ~171 ms) |

The helper costs ~1.4 ms per spawn (one extra exec). It buys the removal of
`fork()` from a multithreaded process and a controlling terminal without the
Darwin file-action ordering trap. Tab close no longer blocks the UI; the 150 ms
SIGHUP grace and SIGKILL escalation happen on the reaper thread.

### Startup vs other terminals

Reported numbers vary 3–5x with hardware and methodology, so treat them as
orders of magnitude:

- **Ghostty on macOS**: community benchmarks report ~45–95 ms; it uses a native
  AppKit + Metal shell rather than a cross-platform toolkit.
- **Ghostty on Linux (GTK)**: the maintainers themselves put normal cold start
  at 300–500 ms, almost all of it GTK initialization that Ghostty "can do
  nothing about" ([discussion #8475](https://github.com/ghostty-org/ghostty/discussions/8475),
  [single-instance docs](https://ghostty.org/docs/help/gtk-single-instance)).
- **Alacritty / foot / st**: roughly 50–100 ms on Linux in several independent
  comparisons; Alacritty is usually the fastest mainstream terminal.
- **popterm**: ~140–160 ms on macOS with SDL3, of which ~95–120 ms is the SDL
  floor. It is ~2x Ghostty-macOS and several times faster than GTK Ghostty, but
  it will not reach native-AppKit numbers without replacing SDL on macOS.

For a resident hotkey terminal the number that matters is wake-up latency
(~12–23 ms to first frame), which is already in the same class as the fastest
terminals. `prewarm = true` (the default) spawns the shell at startup and keeps
it warm; `prewarm = false` defers that cost to the first summon.

## Notes / known limitations

- PTY creation uses a re-exec helper: `posix_spawn(self, "--pty-helper", ...)`
  starts a fresh process, that process calls `setsid()` and opens the slave,
  then `execve()`s the shell, so the pid stays valid and no `fork()` happens in
  a multithreaded process. **Any executable that links `Pty` must dispatch
  `isPtyHelperInvocation()`/`runPtyHelper()` at the top of `main`** (`popterm`,
  `popterm_pty_tests` and `popterm_bench_pty` do). A
  `POPTERM_PTY_HELPER_DEPTH` recursion guard turns a forgotten dispatch into a
  single spawn failure instead of recursive self-exec that exhausts the process
  table.
- Closing a tab (or the last shell exiting) closes the master and hands the
  child to `ChildReaper`: SIGHUP immediately, SIGKILL after a 150 ms grace if
  needed, reaped on a dedicated thread, so no zombie survives and the UI never
  blocks on teardown.
- Text is rasterised at the window's backing-store density (measured from
  `SDL_GetWindowSizeInPixels` / `SDL_GetWindowSize`, clamped to 1–4×): 1x
  displays get 1x bitmaps, Retina/HiDPI gets 2x bitmaps drawn into the same
  logical grid. Startup logs the measured ratio and the resolved face
  (`display: raster density …`, `font: … -> cell …`). The sync path is covered
  by `popterm_font_tests` and a forced-density render, but no physical 2x
  display was available for a visual check.
- Bold uses the font file's designed bold face when it has one; only fonts
  without one (most CJK fallbacks) get the synthetic embolden.
- A shell that exits closes the popup: the window hides and the next hotkey
  press spawns a fresh shell, so `exit`/`q`-to-exit behaves like a normal
  terminal instead of leaving a dead window on screen. With several tabs only
  that tab closes; the popup hides when the last one goes. Set
  `[app] quit_on_shell_exit = true` to quit the whole process instead (the
  resident daemon and its hotkey die with it).
- Each tab owns a shell and its own scrollback budget, so memory grows with
  the number of open tabs (`scrollback_bytes` is per tab).
- The settings panel merges a CJK font (≈ simplified-common range) into the
  ImGui atlas so it can switch between English and Chinese at runtime. The
  context and atlas are created when the panel opens and destroyed when it
  closes (including Cancel, Esc, focus-loss hide and app shutdown), so the
  ~25 MB RGBA8888 atlas is only resident while the panel is on screen. The
  next open pays the atlas build again; cold start and the terminal grid never
  pay it.
- `Config::diff` rewrites `theme.palette` (the first 16 colours only) when the
  preset name or theme file changes, and when the custom palette itself
  differs. It also emits the four base colours on a name/file change, because
  reload starts from the default preset and a Custom theme has no preset to
  restore them. This lets a preset switch overwrite an older
  imported/overridden palette, while explicit `[colors.*]` blocks in the file
  still win on load by design. Selecting a preset in the settings panel also
  clears `theme.file` so an external scheme cannot override it after reload;
  selecting Custom clears both `theme.name` and `theme.file` and keeps the
  current colours.
- Whole-window opacity uses the compositor's per-window alpha; text fades with
  the background. Background-only transparency is not implemented.
- With `prewarm = true` (the default) the shell is spawned before SDL
  initialises, and a requested show waits for its first output (capped at
  1.2 s) so the popup never opens as an empty rectangle while the prompt
  framework loads. Warm start: popup + prompt in ~250 ms.
- A settled window is rendered 1:1: the SDL logical size is kept equal to the
  window size whenever the show/hide animation is not running. Any mismatch
  makes SDL rescale the frame, which resamples every glyph and looks soft.
- `SDL_SetWindowOpacity` semantics vary by compositor; keep `opacity = 1.0` for
  a fully opaque window.
- Keyboard input was verified through libvterm encoding unit tests; end-to-end
  keystroke injection needs a GUI session with Accessibility permission.
- Scrollback viewport, selection and copy/paste are covered by
  `popterm_term_tests` (`scrollback_bytes` byte accounting, soft-wrap joining,
  wide-cell preservation, sticky scrolling, alternate screen).
- Font fallback and colour emoji are covered by `popterm_font_tests`. The
  fallback chain is a platform default (Hiragino/Arial Unicode/Apple Color
  Emoji on macOS, Noto CJK/Noto Color Emoji on Linux); `FontSpec::fallbackPaths`
  is the extension point, but no config key exposes it yet.
- Grapheme clusters are not shaped: libvterm gives one base codepoint per cell,
  so combining marks and ZWJ emoji sequences render as separate cells until the
  HarfBuzz/`ExtCell` work lands.
- The IME path (preedit overlay, candidate-window positioning, start/stop on
  focus) is implemented and the preedit overlay was verified from a rendered
  frame, but a real Input Method session was not driven end-to-end in this
  environment (needs an input source plus GUI automation).
- The context menu is rendered and hit-tested in-app; its Copy/Paste actions
  share the keyboard paths (`copySelection` / `pasteClipboard`), but mouse
  clicks were not injected end-to-end in this environment.
- Window rounding/shadow are macOS-only (`NSWindow` layer); on Linux the
  compositor owns both, and `corner_radius` / `shadow` are ignored.
- Keybinding parsing and matching are covered by `popterm_hotkey_tests`; the
  end-to-end path from an OS key event to the action still needs GUI injection.
- Nerd Font icons come from auto-discovered `*NerdFont*Mono*Regular*` files in
  the user and system font folders; there is still no family-name lookup, so a
  font installed in a non-standard location needs `[font] path`. Verified with
  JetBrainsMono NFM and CaskaydiaMono NFM (Powerline tiling, devicons, Font
  Awesome and plane-15 Material Design icons, plus mixed CJK).
- The settings panel is available in English and Chinese and applies on
  **Apply & Save** (no live preview). `Cmd/Ctrl+,` and other modifier combos
  could not be verified with synthetic key events (macOS reports modifiers as 0
  for injected events); the menu item and `popterm --settings` were verified
  end-to-end, as was Apply/Cancel writing and discarding `font.size`.
- ImGui is only used for the settings overlay; the terminal grid never goes
  through it (see the design red line).
- The PTY owns `TERM` (`xterm-256color`), `COLORTERM` and `TERM_PROGRAM`
  (`popterm`); the launcher's values are ignored, so starting popterm from a
  `TERM=dumb`/tmux/screen shell cannot change the child shell's prompt or
  colour behaviour.
