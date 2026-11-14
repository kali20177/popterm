# Limitations and known gaps

This document lists what the current build does not implement, platform
caveats, and paths that were not verified end-to-end in the development
environment. Build and usage instructions live in the root
[README](../README.md).

- Wayland is detected at runtime (`SDL_GetCurrentVideoDriver()` plus
  `WAYLAND_DISPLAY`). A plain Wayland toplevel reports
  `nativePlacement=false`, `layerShell=false`, `globalShortcutsPortal=false` and
  `hotkey=false`; `xdgActivation=true` because SDL3's Wayland backend uses
  xdg-activation for `SDL_RaiseWindow`. X11 and XWayland report
  `nativePlacement=true` and attempt `XGrabKey`. See
  [Wayland (Linux)](../README.md#wayland-linux) in the README for the fallbacks;
  layer-shell and the portal are not implemented yet.
- The tray is optional per build/platform. macOS always ships the NSStatusItem
  (the bundle is `LSUIElement`, so the menu bar is its only presence). On Linux
  the StatusNotifierItem compiles only when `pkg-config` finds `dbus-1`;
  libdbus-1 is never a required dependency. A build without it logs one line
  when the app first asks for the icon and reports `capabilities().tray=false`.
  GNOME additionally needs an AppIndicator/SNI extension to show SNI items.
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
  `SDL_GetWindowSizeInPixels` / `SDL_GetWindowSize`, clamped to 1-4×): 1x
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
  restore them. This lets a preset switch overwrite an older imported palette,
  while explicit `[colors.*]` blocks in the file still win on load by design.
  Selecting a preset in the settings panel also clears `theme.file` so an
  external scheme cannot override it after reload; selecting Custom clears both
  `theme.name` and `theme.file` and keeps the current colours.
- Kitty/sixel graphics are a deliberate v1 subset. Kitty: raw `f=24`/`f=32`
  payloads, `a=t`/`a=T`, chunked `m=` transmissions and `a=d` deletes. Sixel:
  `#n;2;r;g;b` palettes, repeats, raster attributes and transparent background.
  PNG (`f=100`), file/shared-memory transmission (`t=f`/`t=t`/`t=s`), zlib
  (`o=z`), animation frames, per-placement placement ids and the kitty keyboard
  protocol are not implemented; each unsupported feature logs once. Placements
  are anchored to live-screen cells when the payload is parsed and are cleared
  by a full ED (CSI 2 J), RIS, an alternate-screen switch and a grid resize;
  they do not follow scrollback and are hidden while the viewport is scrolled
  up. Image data is capped at 8192x8192 and 64 MiB total, placements at 256
  (oldest evicted), and the renderer's texture cache at 32 MiB / 64 textures.
- Window resizing, moving and stacking have platform limits. macOS uses an
  8-point transparent edge overlay to widen AppKit's native resize band; the
  outer 8 points of the window resize, including the top strip above the tabs.
  X11/Wayland use SDL hit-test bands (5 px edges, 12 px corners, normal
  everywhere else). Wayland cannot position a toplevel from the app, so the
  tab-bar drag is disabled there and tab clicks stay press-based; the compositor
  still handles resize. `[tabs] show = false` removes the only in-app drag
  handle: on macOS the window then cannot be moved (Linux window managers still
  provide Super/Alt+drag). The resized or moved rect lasts for the current
  process only; a restart returns to `[window] width`/`height` plus
  `placement`, and changing `placement` or `margin` re-anchors the window
  immediately. A summon pulls a window that was dragged partly off-screen fully
  back into that window's own display (never into the screen under the pointer,
  so a popup pinned on a second monitor stays there); a live drag is not
  clamped, so the window can still follow the pointer outside the screen until
  it is dismissed and summoned again.
- `[window] always_on_top` defaults to `false`: the popup comes to the front
  when summoned, but clicking another app leaves it behind (and visible unless
  `hide_on_focus_loss` is set). Existing configs without the key change
  behaviour after upgrade; set `always_on_top = true` to keep the old
  quake-style pinning.
- Whole-window opacity uses the compositor's per-window alpha; text fades with
  the background. Background-only transparency is not implemented.
- Animation styles have platform limits. `slide`'s content offset and `wipe`'s
  clip are renderer-level. `wipe` clears the window to transparent and reveals
  the desktop through the clip, so it needs a transparent window: macOS supports
  it, X11 needs a compositing manager, and Wayland depends on the compositor's
  alpha support. Without transparency the unrevealed strip is black, but the
  wipe still runs. `crt` clears to transparent the same way, so the area above
  and below its expanding scanline shows the desktop, or black where
  transparency is unavailable; it needs neither window alpha nor window
  positioning. `auto` keeps the historical window movement for edge
  placements, but AppKit clamps a partially off-screen window to the screen, so
  on macOS that motion reads as a fade; this is pre-existing behaviour, not a
  new degradation. Wayland cannot place a toplevel at all, so `auto`'s edge
  motion does not move there either. `fade`, `scale` and `slide` fade the
  window, which needs per-window alpha; when the compositor does not provide
  `wp_alpha_modifier_v1`, the fade becomes a cover in the theme background
  colour, so the window rectangle appears at once and the desktop cannot show
  through. Whether GNOME/Mutter provides `wp_alpha_modifier_v1` is not
  guaranteed. The startup log records the active style and both capabilities;
  the settings panel shows no platform warning, and the degraded path is not an
  error.
- With `prewarm = true` (the default) the shell is spawned before SDL
  initialises, and a requested show waits for its first output (capped at
  1.2 s) so the popup never opens as an empty rectangle while the prompt
  framework loads. Warm start: popup + prompt in ~250 ms. `animation = "crt"`
  is the one exception: it opens immediately, because its placeholder picture is
  what covers the wait; if the shell is still silent when the animation ends,
  the window rests on the empty terminal background.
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
- The scrollbar is covered by `popterm_scrollbar_tests` (thumb proportions and
  the 16 px floor, offset 0 at the bottom / oldest at the top, track-click and
  inverse mappings, zero history and degenerate tracks) and
  `popterm_input_tests` (drag ownership, hover, release swallowed off-bar and
  no forwarding to a mouse-reporting application).
- In-terminal search is implemented in `ScreenView::search()`/`revealRow()` and
  covered by `popterm_term_tests`: ASCII letters fold case, other codepoints
  compare exactly, a match never spans a line break (including a soft wrap),
  wide-cell right halves are skipped, and results are capped at 10,000. The
  field opens with an empty query (the last query is not restored), takes
  committed SDL text input only (IME preedit is not previewed in the bar), and
  a click outside the panel closes it before the click reaches the grid.
- Font fallback and colour emoji are covered by `popterm_font_tests`. The
  fallback chain is a platform default (Hiragino/Arial Unicode/Apple Color
  Emoji on macOS, Noto CJK/Noto Color Emoji on Linux); `FontSpec::fallbackPaths`
  is the extension point, but no config key exposes it yet.
- Grapheme clusters are shaped **per cell**: libvterm merges a base codepoint
  with its combining marks (and a ZWJ) into one `VTermScreenCell`, the engine
  exposes that sequence through `ScreenView::cellCluster()`, and the renderer
  shapes it with HarfBuzz when the build has it, layering marks with FreeType
  otherwise. Covered by `popterm_term_tests` (live cells, wide bases, ZWJ,
  cache invalidation on feed/resize/scroll/alternate screen, scrollback
  survival, copy fidelity), `popterm_shaping_tests` (cache-key distinctness,
  glyph-index rasterisation, shaped vs layered paths) and
  `popterm_painter_tests` (truncation never splits base from marks). Still
  missing: run-level shaping (Arabic/Indic joining across cells), bidi
  reordering, and cross-cell ZWJ emoji ligatures. libvterm ends a cluster at
  the first non-combining codepoint, so `👩‍💻` occupies two wide cells and each
  cell is shaped on its own. Colour ZWJ sequences therefore depend on what the
  font provides for the in-cell sequence. Search still matches the base
  codepoint only.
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
  font installed in a non-standard location needs `[font] path`. The settings
  font dropdown scans the same standard folders (plus the usual Linux font
  roots) and shows one row per family: extensions and `Regular`/`Bold`/
  `Italic` suffixes are stripped and the regular file is stored (the
  rasterizer loads the sibling style faces itself). A path outside those
  folders stays selectable as a custom row. Verified with JetBrainsMono NFM
  and CaskaydiaMono NFM (Powerline tiling, devicons, Font Awesome and
  plane-15 Material Design icons, plus mixed CJK).
- The settings panel is available in English and Chinese, can be dragged by
  its title bar and resized, and applies and persists each committed change
  immediately (no Apply/Cancel step); `Close` or Esc closes it. Shortcut rows
  record the next chord (Esc cancels the capture, `Clear` disables the
  binding); chord formatting and its parse round-trip are covered by
  `popterm_hotkey_tests`. `Cmd/Ctrl+,` and other modifier combos could not be
  verified with synthetic key events (macOS reports modifiers as 0 for
  injected events); the menu item and `popterm --settings` were verified
  end-to-end, as were live font-file selection, font-size apply, and terminal
  typing after closing the panel.
- ImGui is only used for the settings overlay; the terminal grid never goes
  through it (see the design red line).
- The PTY owns `TERM` (`xterm-256color`), `COLORTERM` and `TERM_PROGRAM`
  (`popterm`); the launcher's values are ignored, so starting popterm from a
  `TERM=dumb`/tmux/screen shell cannot change the child shell's prompt or
  colour behaviour.
