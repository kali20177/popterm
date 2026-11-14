# popterm

A lightweight, hotkey-driven terminal for macOS and Debian-style Linux.

- Documentation index: [`docs/README.md`](docs/README.md)
- Design: [`docs/跨平台弹出式终端-设计方案.md`](docs/跨平台弹出式终端-设计方案.md)
- Architecture refactor record: [`docs/architecture-refactor.md`](docs/architecture-refactor.md)
- Performance: [`docs/performance.md`](docs/performance.md)
- Known limitations: [`docs/limitations.md`](docs/limitations.md)
- Upgrade strategy: [`docs/upgrade-strategy.md`](docs/upgrade-strategy.md)
- Dependency policy: [`docs/dependencies.md`](docs/dependencies.md)
- Reverse-engineering notes that informed it (external, not tracked here):
  [`../Nutty-逆向分析.md`](../Nutty-逆向分析.md)

## What works today

popterm runs as a resident process with a hidden SDL window and a global
hotkey. The current build covers:

### Window and platform

- Resident single-instance process with Unix-socket IPC (`--toggle`, `--show`,
  `--hide`, `--settings`, `--reload`, `--restart`, `--quit`).
- Global hotkey: Carbon `RegisterEventHotKey` on macOS, `XGrabKey` on X11. No
  Accessibility permission required.
- Placement modes with animated transitions: `center`, `cursor-screen`,
  `dropdown-top`, `bottom`, `left`, `right`. The motion is selectable
  independently (`auto`, `fade`, `scale`, `slide`, `wipe`, `crt`). Opacity, corner
  radius and shadow (macOS) are configurable.
- Menu-bar tray on macOS (`NSStatusItem`). The Linux tray uses a
  StatusNotifierItem when `dbus-1` is found at configure time; without it the
  tray is a documented no-op and the hotkey/IPC path is unchanged.
- Wayland startup detection with a documented degradation order (see Wayland
  below).

### Terminal

- PTY through `posix_openpt` and a `posix_spawn` re-exec helper that setsid and
  opens the slave; a dedicated I/O thread handles reads and writes.
- libvterm parser and reference screen, 256-colour and truecolor, wide cells,
  cursor, byte-limited scrollback with a sticky viewport, a scrollbar overlay
  and alternate scroll.
- Mouse selection (drag, double-click word, triple-click line) and copy/paste
  through the system clipboard.
- In-terminal search over scrollback and the live screen: single-row matching,
  ASCII case-insensitive, `n/m` counter, Enter/Shift+Enter cycling.
- URL hover and `Cmd`/`Ctrl`+click opening for `http`, `https`, `ftp`, `file`
  and bare `www.` addresses, with trailing punctuation and unbalanced brackets
  trimmed.
- IME preedit drawn inline and the candidate window positioned through
  `SDL_SetTextInputArea`; only committed text reaches the PTY.
- Tabs: one shell per tab, `+` / `×`, horizontal scrolling when the strip
  overflows, and configurable `[keys]` bindings.

### Rendering and fonts

- FreeType rasterisation at the display's pixel density, a 1024² or 2048² RGBA
  atlas, and one batched `SDL_RenderGeometry` call per frame.
- Fallback chain for CJK, symbols and colour emoji; real bold/italic faces
  when the family provides them.
- Grapheme clusters shaped per cell. HarfBuzz is optional and shapes from GPOS
  data when installed; otherwise the base is drawn with its own bearings and
  zero-width marks are layered on the cell origin. Cross-cell Arabic or Indic
  joining, bidi and cross-cell ZWJ ligatures are not implemented.
- Kitty and sixel graphics: raw RGB/RGBA, transmit-and-display, chunked
  base64, delete-by-id, sixel palettes, repeats, raster attributes and a
  transparent background.

### Settings and themes

- Dear ImGui settings panel, created on first open and destroyed on close.
  English and Chinese UI with a CJK font merged into the atlas.
- Named themes with complete 16-colour palettes. Alacritty colour blocks work
  directly, and `--import-theme` converts Windows Terminal JSON and iTerm2
  `.itermcolors`.
- TOML config with in-place patches that preserve comments and unknown keys;
  `--reload` and IPC reload work, but there is no file watcher.

### Packaging

- `packaging/macos/package.sh` builds an ad-hoc or Developer ID signed `.dmg`,
  with notarization when `POPTERM_NOTARY_PROFILE` is set.
- `packaging/linux/build-deb.sh` stages a `.deb` with a desktop entry and a
  systemd user unit.

Not implemented yet: cross-line search, run-level shaping (Arabic/Indic
joining across cells, bidi), configurable fallback fonts, the full kitty
graphics protocol (PNG and file transmission, zlib, animation), the kitty
keyboard protocol, Wayland `layer-shell` placement and the GlobalShortcuts
portal, signed and notarized release artifacts plus an apt repository (the
packaging scripts exist; release credentials and infrastructure do not), and
Sparkle auto-update.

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
cursor, bell, focus behaviour, language, keybindings). Every committed change
is validated, applied immediately and patched into the config file, so there
is no Apply step: **Close** (or **Esc**) closes the panel and never reverts a
change. The panel has a title bar: drag it aside and resize it so the terminal
stays visible while a live setting (especially font size or theme) changes.
The font row is a filterable dropdown with one entry per family found in the
system and user font folders; style files (`Regular`, `Bold`, `Italic`, ...)
and extensions are not listed, because the rasterizer loads the family's
bold/italic faces itself. The empty choice is the system monospace font; a
font installed outside those folders can still be set with `[font] path` in
the file. The panel is available in English and Chinese: the Language dropdown
switches immediately, and `[app] language = "auto"` follows the OS locale. A
CJK font is merged into the UI atlas so Chinese labels never render as boxes.

Each change patches only the keys that changed, in place: comments, ordering
and keys the UI does not know about are preserved. Shortcut rows record the
chord instead of asking you to type it: click a row, press the combination,
and Esc cancels the capture; **Clear** disables the binding. Esc also closes
the panel when no capture is pending (an open dropdown consumes the first Esc
itself). Choosing **Custom** in the Theme dropdown detaches the current colours
from a preset or theme file without changing them; reload reproduces exactly
those colours.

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
compiler/linker error. The authoritative floors and checks are in
[`docs/dependencies.md`](docs/dependencies.md).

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
22.04, so vendor or build it (the build looks for a CMake package first and
falls back to `pkg-config`). Ubuntu 22.04's default GCC 11 is too old; install
`g++-12` and point CMake at it:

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
`core` is the base; `term` depends on `core`, `render` on `term`, `config` on
`core`, `ui` on `config`, and `app` sits on top of everything. Tests link the
same libraries instead of re-compiling production sources, so each source file
is compiled once with the application's definitions. Vendor targets live in
`third_party/` and do not inherit the project's warning policy or C++ standard.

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

# Reuse the release build produced by the release preset (no rebuild).
packaging/macos/package.sh --no-build --build-dir build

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

# or reuse the release build:
packaging/linux/build-deb.sh --no-build --build-dir build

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
The default maintainer is a placeholder. Set it before distributing.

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
Only one resident process can run. A second plain launch logs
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

### Shell integration (OSC 133)

With shell integration sourced, popterm shows a command marker rail in its
own column beside the scrollbar: one row per command at a fixed 10 px pitch,
vertically centred, with the command at the viewport top lit as the current
position and finished failures as red marks. A session with more commands
than fit scrolls the ladder with the wheel while keeping the current command
centred. Hovering a row previews the command text, up to three lines of its
output and the exit status; clicking jumps to the command. The rail only
appears when marks were detected, the session has at least two commands and
the scrollable history exceeds a screen, and it stays hidden under the
alternate screen (vim, htop, ...); `[rail] show` in the
[Configuration](#configuration) table turns it off permanently.

Install by sourcing the ready-made snippet from your rc file:

```bash
# ~/.zshrc
source /path/to/popterm/examples/shell-integration/popterm-integration.zsh
```

```bash
# ~/.bashrc
source /path/to/popterm/examples/shell-integration/popterm-integration.bash
```

The snippets emit the four OSC 133 events (prompt start/end, command start,
command done + exit code) around each interactive command, guard against
double registration in nested shells via `POPTERM_SHELL_INTEGRATED`, and
extend `PROMPT_COMMAND` without overwriting it. See
[`examples/shell-integration/README.md`](examples/shell-integration/README.md)
for the sequence details.

Verification: after sourcing, run a few commands that scroll (a build, a
large listing), then a failing one (`sh -c 'exit 3'`) -- the rail appears as
a compact centred ladder, one row per command, and the failed command's row
is red; hovering a row previews its command text, output tail and status,
clicking jumps to it.

If your shell already emits OSC 133 -- VS Code's shell integration, WezTerm's
or iTerm2's scripts -- the rail works with zero configuration; the snippets
are not needed.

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
| `animate` | `true`/`false` | master switch; `false` ignores the style |
| `animation` | `auto`, `fade`, `scale`, `slide`, `wipe`, `crt` | how the popup appears (default `auto`) |
| `duration_ms` | int | 0 = instant |
| `ease` | `linear`, `outcubic`, `outquint`, `inoutcubic`, `outback` | easing curve |
| `margin` | int | distance from the screen edge (drop-down) |
| `opacity` | 0..1 | window opacity |

`placement` chooses where the window rests; `animation` chooses how it gets
there. `auto` keeps the historical per-placement motion, so an unchanged
config looks the same. `fade` moves only the window alpha, `scale` shrinks in
around the target centre from 90%, `slide` slides the content in from the
placement's edge (centred placements come in from the top) without moving the
window, and `wipe` wipes the window itself left to right: the unrevealed part
is transparent and shows the desktop.

`crt` plays a fake picture instead of the terminal for the length of the
animation: it grows from a single scanline at the window's centre, tears
sideways, then a white flash dissolves it into the real scene. The whole window
(every panel included) is covered until the flash clears, which makes it the
one style that shows immediately instead of waiting for the shell's first
output. Because the picture it distorts is synthetic, it needs no renderer
target or shader; every other style is unchanged.

All styles share `duration_ms` and `ease`; there are no per-style knobs and no
separate enter/exit timing. `auto` still moves the window for edge placements;
AppKit clamps a partially off-screen window, so on macOS that legacy motion
reads as a fade. `slide`'s content offset and `wipe`'s clip are renderer-level;
`wipe` needs a transparent window (macOS, or a Linux compositor that supports
transparency) and otherwise shows black in the unrevealed strip. `crt` clears to
transparent in the same way, so above and below its expanding scanline shows the
desktop; without transparency that area is black while the animation still runs. Where
per-window alpha is unavailable, the fade used by `fade`, `scale` and `slide`
becomes a cover in the theme background colour, so the window rectangle appears
at once. The
current style and both window capabilities are logged once at startup.

Adding a placement is a two-step change in `src/core/Transition.h`
(`PlacementMode` + the target/hidden-state switches); the state machine in
`src/app/PresentationController.cpp` and the SDL adapter need no changes.

Other keys:

| key | values | meaning |
|---|---|---|
| `[app] hide_on_focus_loss` | `true`/`false` | hide when another window takes focus |
| `[app] hide_delay_ms` | 0..10000 | grace period before hiding (0 = immediate) |
| `[app] language` | `auto`/`zh`/`en` | settings language; locale spellings (`zh-CN`, `zh_CN`, `Chinese`, `en-US`, …) are accepted and stored canonically; `auto` follows the OS |
| `[window] always_on_top` | `true`/`false` | keep the window above other apps (default `false`; the popup still comes to the front when summoned) |
| `[window] width`, `height` | int | initial window size in points; the grid resnaps it on first paint |
| `[window] screen_padding` | int | keep this much usable screen space around the window |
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
| `[rail] show` | `true`/`false` | command marker rail beside the scrollbar for shell integration (OSC 133); a fixed-pitch ladder with failed commands in red |
| `[font] path` | file path | explicit font file; required for Nerd Font icons |
| `[font] size`, `line_height` | int, float | glyph size and line spacing |
| `[theme] name` | preset slug | base theme with a full 16-colour palette |
| `[theme] file` | file path | load an external theme (Alacritty / WT JSON / iTerm2) |
| `[theme] background`, `foreground` | `#rrggbb`/`#rrggbbaa` | base colours (override the preset; alpha is ignored) |
| `[colors.*]` | Alacritty blocks | `[colors.primary]`, `[colors.normal]`, `[colors.bright]`, `[colors.cursor]`, `[colors.selection]` |

**Resizing, moving and stacking.** The popup is resizable by dragging any
edge or corner — macOS grabs the outer 8 points, X11/Wayland use 5 px edge and
12 px corner bands; it resizes the PTY live, snaps to whole character cells when
the drag settles, and will not shrink below 20 columns × 3 rows. The size and
position you choose last for the current run; a restart returns to
`[window] width`/`height` and `placement`, and changing `placement` or `margin`
re-anchors the window immediately. Summoning the popup pulls a window that was
dragged partly off-screen fully back into that window's own display (not the
screen under the pointer, so a popup pinned on a second monitor stays there), so
the tab-bar controls stay reachable. The whole tab strip acts as the title bar:
a left drag past 4 points moves the window, while a shorter press is still a
tab/close/plus/gear click. Platform caveats (Wayland placement, hidden tab
strips, the macOS resize band) live in
[docs/limitations.md](docs/limitations.md).

## Themes

`[theme] name` selects one of the built-in schemes and brings its complete
16-colour ANSI palette:

`catppuccin-mocha`, `catppuccin-latte`, `nord`, `solarized-dark`,
`gruvbox-dark`, `tokyo-night`.

Explicit `background`/`foreground`/`cursor`/`selection`/`palette` values and
Alacritty `[colors.*]` blocks override the preset, regardless of where they
appear in the file: a pasted colour block is a manual override. While
`theme.name` or `theme.file` is selected, the settings panel also writes the
first 16 palette colours, so a preset switch cannot be undone by an older
imported palette on the next reload. The four base colours follow the same
rule when the base theme changes, so choosing **Custom** keeps the colours
currently on screen instead of snapping back to the default preset. The
settings panel's Theme dropdown applies a whole preset in one step; selecting
a preset also clears `theme.file`.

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
few pixels taller than the cell) so tiled bars have no gaps.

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

See [`docs/performance.md`](docs/performance.md) for the current baseline on
this machine, the stage meanings, and the tray / prompt-wait changes.

## Source layout

| path | target | contents |
|---|---|---|
| `src/core` | `popterm_core` | types, logging, themes, locale, hotkey parsing, geometry, shared TOML |
| `src/term` | `popterm_term` | libvterm engine, PTY, write queue, child reaper, I/O thread, graphics decoding |
| `src/render` | `popterm_render` | FreeType provider, glyph atlas, painters, SDL renderer adapter |
| `src/app` | `popterm_config`, `popterm_app` | config schema and theme selection; App shell, input routing, session, window controller, IPC |
| `src/ui` | `popterm_ui` | Dear ImGui settings panel |
| `src/platform` | `popterm_platform`, `popterm_platform_os` | `IPlatform` seam and Wayland startup logic; macOS and Linux backends |
| `cmake/` | - | compiler checks, dependency discovery, shared flags, header version parsing |
| `third_party/` | `popterm_vterm`, `popterm_imgui` | vendored libvterm and the fetched ImGui build |

The target graph is the layer contract. See [Build layout and presets](#build-layout-and-presets)
for the dependency direction and the commands that build each configuration.

## Performance

Startup, wake-up, PTY spawn, memory and terminal-comparison numbers live in
[`docs/performance.md`](docs/performance.md). They are host-specific; the
document records the measurement method and caveats.

## Limitations

Known gaps, platform caveats and paths that were not verified end-to-end are listed in [`docs/limitations.md`](docs/limitations.md).
