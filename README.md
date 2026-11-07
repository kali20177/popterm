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
- scrollback scrollbar: a slim overlay on the grid's right edge appears
  whenever history exists. Drag the thumb or click the track to jump through
  the scrollback; the wheel and keyboard keep their old behaviour. It is
  hidden in the alternate screen and during the show/hide animation, and the
  search panel stays to its left
- selection: drag, double-click word, triple-click line, highlight overlay and
  copy/paste through the system clipboard
- in-terminal search (`Cmd+F` / `Ctrl+Shift+F`): scans scrollback and the live
  screen, highlights every match with a stronger tint on the current one, shows
  an `n/m` counter in a top-right panel, and cycles matches with
  `Enter`/`Shift+Enter` (Escape closes). Matching is single-row and
  ASCII-case-insensitive; non-ASCII text compares exactly
- URL hover and open: the link under the pointer is underlined (with a
  pointing-hand cursor), and `Cmd+click` on macOS / `Ctrl+click` on Linux
  opens `http://`, `https://`, `ftp://`, `file://` and bare `www.` addresses
  (the bare form gets `https://` when opened). Trailing sentence punctuation
  and unbalanced closing brackets are trimmed, leading `(`/`[`/`<`/`"` are
  ignored, schemes are case-insensitive, and wide CJK neighbours keep the
  highlighted columns aligned. The modified click is consumed by the popup, so
  it starts no selection and is not forwarded to a mouse-reporting
  application; a plain click still selects
- font fallback chain: CJK/symbols from platform fonts, colour emoji (Apple
  Color Emoji / Noto Color Emoji) rasterised into the same RGBA atlas
- grapheme clusters: libvterm stores a base codepoint plus its combining marks
  (and a ZWJ) in one cell, and the renderer paints them as one cluster.
  HarfBuzz shapes the cluster when it is installed (optional, detected with
  `pkg-config`; `-DPOPTERM_WITH_HARFBUZZ=OFF` builds the fallback), so marks
  are positioned from the font's GPOS data; without HarfBuzz the base is drawn
  with its own bearings and each zero-width mark is layered on the cell origin.
  Shaping is per cell: Arabic/Indic joining across cells, bidi reordering and
  cross-cell ZWJ ligatures are not implemented. Copying keeps the marks with
  their base codepoint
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
- inline graphics decoded by the terminal core without an image library: kitty
  raw RGB/RGBA (`f=24`/`f=32`) direct transmissions, transmit-and-display,
  chunked base64 (`m=1`/`m=0`) and delete-by-id/all; sixel with palettes,
  repeats, raster attributes and a transparent background. Images are drawn in
  the grid on an SDL texture (z-ordered) and stay above the text but below the
  menu
- thin tab strip with one shell per tab: `+` to open, `×` to close, click to
  switch, and a gear icon at the far right that opens the settings panel. A
  configured strip height is promoted to at least 20 px so the icons and close
  crosses stay inside and clickable; the `+` hides when the window is too
  narrow to hold it beside the gear, and labels elide without running into the
  close reserve. A row wider than the strip scrolls horizontally with the
  wheel instead of squeezing every tab into a sliver; the fixed gear/plus stay
  in place and the active tab is scrolled into view
- settings UI in English or Chinese (`[app] language`, follows the OS by
  default) with a merged CJK font; whole-window opacity slider
- named themes with complete 16-colour ANSI palettes; Alacritty colour blocks
  paste directly into the config, and `--import-theme` converts Windows
  Terminal JSON / iTerm2 `.itermcolors`
- TOML config, reloaded with `--reload` or the IPC command (no file watcher yet)
- packaging scripts: `packaging/macos/package.sh` builds an ad-hoc or
  Developer ID signed `.dmg` (notarization when `POPTERM_NOTARY_PROFILE` is
  set); `packaging/linux/build-deb.sh` stages a `.deb` with a desktop entry and
  a systemd user unit
- menu-bar tray: macOS shows an `NSStatusItem` labelled `popterm` with
  Show/Hide, Settings and Quit; Linux uses a `StatusNotifierItem`
  (`org.kde.StatusNotifierItem` + `com.canonical.dbusmenu`) when `dbus-1` is
  found at configure time. Without libdbus-1 the Linux tray is a documented
  no-op (`capabilities().tray = false`) and the hotkey/IPC path is unchanged

Not yet implemented (next milestones): cross-line
search, run-level shaping (Arabic/Indic joining across cells, bidi),
configurable fallback fonts, the full kitty graphics protocol (PNG/file
transmission, zlib, animation) and the kitty keyboard protocol, Wayland
`layer-shell` placement, the GlobalShortcuts portal, signed/notarized release
artifacts and an apt repository (the packaging scripts exist, but release
credentials/infrastructure do not), Sparkle auto-update.

## Terminal controls

| input | action (default binding, all rebindable in `[keys]`) |
|---|---|
| wheel | scroll history; in the alternate screen without mouse reporting, sends Up/Down |
| drag the scrollbar / click its track | jump through scrollback (visible only while history exists and not in the alternate screen) |
| `Ctrl+Shift+Up` / `Ctrl+Shift+Down` | scroll one line (`scroll_up` / `scroll_down`) |
| `Shift+PageUp` / `Shift+PageDown` | scroll one page (`page_up` / `page_down`) |
| `Ctrl+Shift+Home` / `Ctrl+Shift+End` | oldest history / live screen (`scroll_top` / `scroll_bottom`) |
| `Cmd+F` / `Ctrl+Shift+F` | search scrollback and the live screen (`search`); Enter/Shift+Enter next/previous, Escape or the same chord closes |
| drag, double-click, triple-click | select range, word, line |
| `Cmd+click` / `Ctrl+click` | open the URL under the pointer (http, https, ftp, file, bare www.); a plain click still selects and Shift keeps the old routing |
| `Cmd+C` / `Ctrl+Shift+C` | copy the selection (`copy`) |
| `Cmd+V` / `Ctrl+Shift+V` | paste (`paste`) |
| right-click | context menu (Copy / Paste / Settings); Shift+right-click when a full-screen app owns the mouse |
| `Cmd+,` / `Ctrl+,` | open the settings panel (`settings` binding) |
| click a tab / `×` / `+` | switch, close, or open a tab (strip above the grid) |
| wheel over the tab strip | scroll the tab row horizontally when it overflows |
| `Cmd+T` / `Ctrl+Shift+T` | new tab (`new_tab`) |
| `Cmd+W` / `Ctrl+Shift+W` | close the active tab (`close_tab`) |
| `Ctrl+Tab` / `Ctrl+Shift+Tab` | next / previous tab (`next_tab` / `prev_tab`) |

The defaults are `super+c` / `super+v` on macOS and `ctrl+shift+c` /
`ctrl+shift+v` elsewhere. An empty binding string disables it. `settings`
opens the settings panel (`super+comma` on macOS, `ctrl+comma` elsewhere), and
`search` opens the search bar (`super+f` on macOS, `ctrl+shift+f` elsewhere).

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
upstream, pinned to the `v1.93.0` commit `c1aaac65`). The ImGui context is
created lazily when the
panel opens and destroyed when it closes, so neither the resident terminal nor
its idle memory footprint includes the UI atlas. For offline
builds, point CMake at a local checkout:
`-DFETCHCONTENT_SOURCE_DIR_IMGUI=/path/to/imgui`.

## Build

Minimum versions are enforced at configure time: SDL3 >= 3.4 and FreeType
>= 2.5.0 are discovered through their CMake packages when available, falling
back to `pkg_check_modules`; the vendored libvterm 0.3.x and Dear ImGui
>= 1.93.0 are checked from the headers actually compiled. A missing or too-old
dependency fails `cmake` with a platform install hint instead of a
compiler/linker error.

HarfBuzz is optional (CMake config package or `harfbuzz>=2.6` through
pkg-config): found, it shapes each grapheme cluster as a unit; absent, the
renderer layers combining marks with FreeType and the build is otherwise
unchanged. `-DPOPTERM_WITH_HARFBUZZ=OFF` forces the fallback. The configure log
states which path is active.

macOS (Homebrew; Xcode 15+ / AppleClang 15+ for C++23):

```bash
brew install sdl3 freetype cmake ninja
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/popterm.app/Contents/MacOS/popterm --config examples/config.toml --show
```

Linux (Debian/Ubuntu) needs SDL3 ≥ 3.4, FreeType ≥ 2.5.0, Xlib, CMake and a
C++23 compiler (GCC 12+ or Clang 16+). SDL3 is not packaged in Debian 12 / Ubuntu
22.04, so vendor or build it (the project is set up to link `sdl3` through
pkg-config). Ubuntu 22.04's default GCC 11 is too old; install `g++-12` and
point CMake at it:

```bash
sudo apt install build-essential g++-12 cmake ninja-build pkg-config libfreetype-dev libx11-dev
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=g++-12
cmake --build build
./build/popterm --help
```

### Build layout and presets

The build is split into module libraries rather than one executable target:
`popterm_core`, `popterm_term`, `popterm_render`, `popterm_platform` /
`popterm_platform_os`, `popterm_config`, `popterm_ui` and `popterm_app`.
Tests link those libraries instead of re-compiling production sources, so each
source file is compiled once with the same definitions as the application, and
the target graph is the layer contract (core ← term ← render, core ← config ←
ui, app on top). Vendor targets live in `third_party/` and do not inherit the
project's warning policy or C++ standard.

`CMakePresets.json` provides the four configurations used during development:

```bash
cmake --preset debug            # build-debug/
cmake --build --preset debug
ctest --preset debug

cmake --preset release          # build/, the default packaging directory
cmake --build --preset release
ctest --preset release

cmake --preset asan             # build-asan/, ASan + UBSan
cmake --preset ubsan            # build-ubsan/
```

`-DPOPTERM_SANITIZE=address,undefined` enables the same instrumentation in a
custom build directory; vendored C code is instrumented too. Add
`-DBUILD_TESTING=OFF` for a packaging-oriented build without test executables.

## Packaging / 打包

Both scripts live in `packaging/`, write to `dist/` (ignored by git), accept an
existing build directory with `--no-build`, and never store credentials.
`--help` lists every flag.

### macOS (`dist/popterm-<version>-macos-<arch>.dmg`)

```bash
# Build Release in ./build if needed, then ad-hoc sign and create the dmg.
packaging/macos/package.sh

# Reuse an existing build directory (no rebuild).
packaging/macos/package.sh --no-build --build-dir build-release

# Developer ID signing + notarization (the keychain profile is created once).
xcrun notarytool store-credentials popterm-notary   # interactive
export POPTERM_CODESIGN_IDENTITY="Developer ID Application: Example (TEAMID1234)"
export POPTERM_NOTARY_PROFILE=popterm-notary
packaging/macos/package.sh
```

The script:

- builds `popterm.app` through CMake/Ninja unless `--no-build` is given;
- copies the bundle into a staging tree next to an `/Applications` symlink and
  signs it there (`codesign --force --options runtime --timestamp` for a
  Developer ID; `codesign --force --deep --sign -` when
  `POPTERM_CODESIGN_IDENTITY` is unset or `-`);
- verifies the bundle with `codesign --verify --deep --strict`;
- creates and verifies the compressed dmg with `hdiutil create` / `verify`;
- submits the dmg with `xcrun notarytool submit --wait`, staples the ticket and
  runs `spctl --assess` only when `POPTERM_NOTARY_PROFILE` is set; otherwise it
  says so and leaves the artifact not notarized;
- prints the final path and removes its temporary directory.

The dmg contains `popterm.app` and an `/Applications` symlink. Install by
dragging the app there (or `cp -R`); the bundle is `LSUIElement` (menu-bar
agent, no Dock icon) and targets macOS 12+. `cmake --install build --prefix
/Applications` also installs `popterm.app` at the prefix root.

Rollback: keep the previous `popterm.app` (for example rename it to
`popterm-previous.app` before copying the new one), restore it when needed, and
run `popterm --restart`. `--restart` asks the running instance to exit and
starts the current binary, so an old process never keeps executing replaced
code.

### Linux (`dist/popterm_<version>_<arch>.deb`)

```bash
sudo apt install dpkg-dev cmake ninja-build pkg-config libfreetype-dev libx11-dev
packaging/linux/build-deb.sh

# or reuse an existing build:
packaging/linux/build-deb.sh --no-build --build-dir build-release

sudo apt install ./dist/popterm_0.1.0_arm64.deb
```

The script stages a package root and calls `dpkg-deb --build
--root-owner-group` (no fakeroot). It requires Linux and `dpkg-deb`; a missing
tool aborts with a clear message. Package contents:

| path | purpose |
|---|---|
| `/usr/bin/popterm` | binary |
| `/usr/share/applications/popterm.desktop` | desktop entry (`Exec=popterm --toggle`, `NoDisplay=true`) for DE hotkey bindings |
| `/usr/lib/systemd/user/popterm.service` | resident instance at graphical login |
| `/usr/share/doc/popterm/` | README, `examples/config.toml`, license if present |
| `/usr/share/icons/hicolor/.../apps/popterm.png` | only when an icon is found |

Enable login start explicitly (the package does not enable user units for
you):

```bash
systemctl --user daemon-reload
systemctl --user enable --now popterm.service

# XDG autostart alternative, if not using systemd:
mkdir -p ~/.config/autostart
cp /usr/share/applications/popterm.desktop ~/.config/autostart/
```

Then bind `/usr/bin/popterm --toggle` to a desktop shortcut (GNOME: Settings →
Keyboard → Custom Shortcuts; see Usage above); the installed desktop entry is
available where the desktop reads application entries.

`Depends` is best-effort: `libc6 (>= 2.34)`, `libstdc++6 (>= 12)`,
`libfreetype6`, `libsdl3-0 (>= 3.4)` and `libx11-6`. SDL3 is not packaged in
Debian 12 or Ubuntu 22.04, so install a backport or ship a statically linked
SDL3 build. Override the field with `POPTERM_DEB_DEPENDS` (and
`POPTERM_DEB_RECOMMENDS`, `POPTERM_DEB_MAINTAINER`) when package names differ.
The default maintainer is a placeholder — set it before distributing.

Icons: the scripts install `packaging/linux/popterm.png` / `.svg` or
`$POPTERM_ICON` when present and then add `Icon=popterm` to the desktop file;
without an icon the key is omitted and the package still works.

Rollback: keep the previous `.deb` (apt also keeps old versions in
`/var/cache/apt/archives` until cleaned), install it explicitly with `sudo apt
install ./popterm_<old-version>_<arch>.deb`, then run `popterm --restart`.
With an apt repository configured, `sudo apt install popterm=<version>` does
the same downgrade.

#### apt repository sketch

This is not a script; it is the shape a release host needs. `reprepro` and
`aptly` both work. Sign the repository key once and serve the pool over HTTPS:

```bash
# One-time, on the release host:
reprepro -b /srv/apt/popterm init stable
gpg --full-generate-key       # repository signing key, then export it

# Each release:
reprepro -b /srv/apt/popterm includedeb stable dist/popterm_0.1.0_arm64.deb
reprepro -b /srv/apt/popterm export stable
# Publish /srv/apt/popterm over HTTPS (nginx/S3/rsync). Clients then add:
#   deb [signed-by=/usr/share/keyrings/popterm.gpg] https://apt.example.invalid/popterm stable main

# aptly alternative:
#   aptly repo create -distribution=stable -component=main popterm
#   aptly repo add popterm dist/popterm_0.1.0_arm64.deb
#   aptly publish repo -gpg-key=<key-id> popterm
```

Signed `Release`/`InRelease` metadata, a hosted keyring and the credentials to
sign at all are release infrastructure, not part of this repository.

### Auto-update (Sparkle, optional, not integrated)

popterm does not link [Sparkle](https://sparkle-project.org/) and ships no
appcast. Adding it later requires:

- an HTTPS appcast feed plus `SUFeedURL` and `SUPublicEDKey` in
  `packaging/macos/Info.plist.in` (release builds only);
- Developer ID signed and notarized releases, with every update archive signed
  by Sparkle's EdDSA key (`generate_appcast`);
- `Sparkle.framework` embedded and signed/notarized together with the app;
- never pointing unsigned or ad-hoc development builds at the feed and never
  enabling automatic updates in them.

Linux updates are expected to come from the apt repository (or the user's
package manager); no self-updater is planned.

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

On X11 the app grabs the hotkey itself with `XGrabKey`; on macOS it uses Carbon
`RegisterEventHotKey` (no Accessibility permission required).

### Wayland (Linux)

Wayland has no core global-hotkey protocol, and a regular toplevel cannot place
itself; under plain Wayland the compositor decides where the window goes and
the animated drop-down/slide placements degrade to that behaviour. `popterm`
detects the SDL video driver at startup and prints the active capabilities.
The supported degradation order is:

1. **wlr-layer-shell placement** (planned, not implemented): compositors such
   as KDE Plasma, Sway and Hyprland could place an overlay surface; GNOME
   Mutter does not support it.
2. **GlobalShortcuts portal** (planned, not implemented): D-Bus
   `org.freedesktop.portal.GlobalShortcuts`; availability varies with the
   desktop version.
3. **Desktop shortcut + IPC** (always works): bind `popterm --toggle` in the
   desktop's custom shortcut settings (GNOME: Settings → Keyboard → Custom
   Shortcuts).
4. **XWayland fallback** (opt-in):

   ```bash
   POPTERM_XWAYLAND=1 popterm
   ```

   Set before startup, this forces `SDL_HINT_VIDEO_DRIVER=x11` (XWayland),
   restoring native placement and `XGrabKey` hotkeys. The trade-off is that IME
   falls back from Wayland text-input-v3 to XIM. The variable is ignored on
   platforms other than Linux and only affects a newly started resident; use
   `POPTERM_XWAYLAND=1 popterm --restart` to replace a running instance.

Under plain Wayland the startup log contains one actionable line naming these
fallbacks; with the fallback active it logs the selected X11 driver instead.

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
`src/app/PresentationController.cpp` and the SDL adapter need no changes.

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
| `[keys] scroll_up`, `scroll_down`, `page_up`, `page_down`, `scroll_top`, `scroll_bottom`, `copy`, `paste`, `search`, `new_tab`, `close_tab`, `next_tab`, `prev_tab` | combo or `""` | terminal bindings (empty disables) |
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
The user-editable palette is the 16 ANSI colours: entries after the 16th are
ignored with a log warning, never saved, and never stored in the 256-colour
resolution slots.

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
and unknown keys preserved). The import itself succeeds even without a running
instance; if one is listening, the follow-up `reload` uses the same `hello`
protocol handshake as `--reload`, so a daemon that speaks another protocol is
reported with its protocol number and must be restarted with `popterm
--restart` rather than being sent a command it could misread. Since protocol 2
the handshake also reports the config file the resident actually loaded. When
that file differs from the one just patched, the import skips the pointless
`reload`: the message names both paths and suggests
`popterm --restart --config <patched-file>`, or patching the resident's file
instead. A daemon from before protocol 2 cannot report its config file and
must be restarted once. `--import-theme` without a non-empty path is a usage
error (exit 2).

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

`POPTERM_BENCH=1` makes the app log stage timings (process entry, config
sub-stages, PTY, SDL init, window/renderer, fonts, engine, IPC/hotkey, tray
setup) plus shell-prompt and show-to-first-frame / fully-visible latency.
It also logs `process -> first frame`, measured from the top of `main()`.
`tools/bench-startup.sh` runs the app N times in an isolated `TMPDIR`
(temporary config copy, IPC `--quit` after each run) and prints min/median/max
per stage:

```bash
tools/bench-startup.sh --runs 5
tools/bench-startup.sh --warmup 1 --runs 10 --binary build/popterm.app
tools/bench-startup.sh --warmup 1 --runs 5 --budget-ms 200
tools/bench-startup.sh --fast-prompt --warmup 1 --runs 5
```

`--budget-ms <n>` is the performance guardrail: after the measured runs the
script exits non-zero with a clear line when the median `process -> first
frame` exceeds `n` ms (it falls back to the `App::run` first frame on binaries
that do not log the process-entry value). No budget is applied unless the flag
is passed. `--fast-prompt` rewrites the copied config to `shell = "/bin/sh"`
to show the app-init-bound floor; the default profile is shell-rc-bound.

See [`docs/cold-start.md`](docs/cold-start.md) for the current baseline on
this machine, the stage meanings, and the tray / prompt-wait changes.

## Layout

```
src/core      value types, transition math, logging, hotkey parsing, theme presets/import, locale
src/term      libvterm wrapper, PTY, I/O thread
src/render    FreeType glyphs, atlas, SDL geometry batching
src/app       app shell, window controller/animations, config, IPC
src/ui        Dear ImGui settings panel (lazily initialised)
src/platform  macOS (Carbon/AppKit + NSStatusItem tray) and Linux (X11 + Wayland startup hints + optional SNI tray) shims
```

## Measured on macOS (Release, arm64)

| metric | value |
|---|---|
| binary | ~1.4 MB (SDL3/FreeType dynamic; ImGui is statically linked) |
| physical footprint | ~23 MB idle before the settings panel is ever opened; ~27 MB with a full 8 MB scrollback and fallback fonts; while the panel is open it adds the ~25 MB ImGui CJK atlas, which is released again when the panel closes |
| threads | 3 (main + I/O + child reaper) |
| cold start (`tools/bench-startup.sh`, warm caches, default config) | 5-run median **165.1 ms** process entry to first frame (164.2–167.5 ms; **165.0 ms** from `App::run`): init path ~94 ms (`SDL_Init` ~57 ms, window+renderer ~20 ms, PTY ~10 ms, config+fonts+engine ~6 ms), then the prewarmed zsh prompt (~161 ms on this host). With an immediate prompt (`--fast-prompt`) the floor is ~107 ms |
| SDL init + window/renderer (same machine) | ~75 ms (`SDL_Init` ~55–57 ms, hidden window + renderer ~19 ms) |
| wake-up latency | ~12–23 ms to first frame; "fully visible" ~235–245 ms including the 200 ms animation |
| settings open (`--settings` or the gear) | ~55–60 ms extra for the ImGui context + font atlas (incl. CJK merge), paid on every open (the context is destroyed on close) |

Cold start is dominated by SDL3/Cocoa: the app's own init path is ~94 ms and
only ~12 ms of that is terminal work (PTY prewarm, font atlas, grid). On the
default config the first frame then waits for the prewarmed shell's prompt
(~161 ms here); the default profile is shell-rc-bound, and with an immediate
prompt (`--fast-prompt`) the floor is ~107 ms. The tray (an `NSStatusItem`
costs ~8 ms) is created after the first frame. A very first launch after a
rebuild also pays about 1 s of code-signature validation (`SDL_Init` alone
shows ~740 ms), so benchmark warm-cache runs, not the first one. The stage
table, profiles and before/after numbers are in
[`docs/cold-start.md`](docs/cold-start.md).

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
- **popterm**: ~165 ms process entry to first frame on macOS arm64 with the
  default zsh prompt (~107 ms with `--fast-prompt`, an immediate `/bin/sh`),
  of which ~94 ms is app init including ~76 ms of SDL3/Cocoa. It is ~2x
  Ghostty-macOS and several times faster than GTK Ghostty, but it will not
  reach native-AppKit numbers without replacing SDL on macOS.

For a resident hotkey terminal the number that matters is wake-up latency
(~12–23 ms to first frame), which is already in the same class as the fastest
terminals. `prewarm = true` (the default) spawns the shell at startup and keeps
it warm; `prewarm = false` defers that cost to the first summon.

## Notes / known limitations

- Wayland is detected at runtime (`SDL_GetCurrentVideoDriver()` plus
  `WAYLAND_DISPLAY`). A plain Wayland toplevel reports
  `nativePlacement=false`, `layerShell=false`, `globalShortcutsPortal=false` and
  `hotkey=false`; `xdgActivation=true` because SDL3's Wayland backend uses
  xdg-activation for `SDL_RaiseWindow`. X11 and XWayland report
  `nativePlacement=true` and attempt `XGrabKey`. See "Wayland (Linux)" above for
  the fallbacks; layer-shell and the portal are not implemented yet.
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
  `popterm_painter_tests` (truncation never splits base from marks). What is
  still missing: run-level shaping (Arabic/Indic joining across cells), bidi
  reordering, and cross-cell ZWJ emoji ligatures — libvterm ends a cluster at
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
