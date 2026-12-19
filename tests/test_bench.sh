#!/usr/bin/env bash
# Benchmark plumbing checks under SDL's dummy video driver:
#   * an instant shell prompt drained before the I/O pump still logs
#     `bench: shell prompt` (otherwise the benchmark table shows `-`);
#   * tools/bench-startup.sh reports the actual video driver and a fast
#     prompt numeric in its output.
# Exits 77 (CTest SKIP_RETURN_CODE) when SDL's dummy driver is unavailable.
set -u

binary=${1:?popterm binary path required}
repo_root=${2:?repo root path required}

work=$(mktemp -d "${TMPDIR:-/tmp}/popterm-bench-test.XXXXXX") || exit 2
daemon_pid=""

cleanup() {
    if [ -n "$daemon_pid" ] && kill -0 "$daemon_pid" 2>/dev/null; then
        kill -TERM "$daemon_pid" 2>/dev/null || true
        sleep 0.1
        kill -KILL "$daemon_pid" 2>/dev/null || true
    fi
    [ -n "$daemon_pid" ] && wait "$daemon_pid" 2>/dev/null || true
    rm -rf "$work"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

fail() {
    printf 'test_bench: %s\n' "$1" >&2
    if [ -f "$work/daemon.log" ]; then
        printf '%s\n' '--- daemon.log ---' >&2
        tail -n 40 "$work/daemon.log" >&2
    fi
    exit 1
}

mkdir -p "$work/rt"
fastshell="$work/fastshell.sh"
cat >"$fastshell" <<'SH'
#!/bin/sh
printf 'ready\n'
sleep 30
SH
chmod +x "$fastshell"

config="$work/config.toml"
cat >"$config" <<CFG
[app]
prewarm = true

[term]
shell = "$fastshell"
CFG

SDL_VIDEO_DRIVER=dummy XDG_RUNTIME_DIR="$work/rt" TMPDIR="$work/rt" \
    POPTERM_BENCH=1 POPTERM_LOG_FILE=none \
    "$binary" --config "$config" --log-level 2 --show \
    >"$work/daemon.log" 2>&1 &
daemon_pid=$!

for _ in $(seq 1 300); do
    if grep -q "bench: first frame after" "$work/daemon.log" 2>/dev/null; then
        break
    fi
    if ! kill -0 "$daemon_pid" 2>/dev/null; then
        break
    fi
    sleep 0.02
done

SDL_VIDEO_DRIVER=dummy XDG_RUNTIME_DIR="$work/rt" TMPDIR="$work/rt" \
    POPTERM_LOG_FILE=none "$binary" --quit >/dev/null 2>&1 || true
for _ in $(seq 1 100); do
    if ! kill -0 "$daemon_pid" 2>/dev/null; then
        break
    fi
    sleep 0.02
done
if kill -0 "$daemon_pid" 2>/dev/null; then
    kill -TERM "$daemon_pid" 2>/dev/null || true
fi
wait "$daemon_pid" 2>/dev/null || true
daemon_pid=""

if ! grep -q "video: driver dummy" "$work/daemon.log"; then
    if grep -q "SDL_Init failed" "$work/daemon.log"; then
        printf '%s\n' 'test_bench: skipped: SDL dummy video driver unavailable'
        exit 77
    fi
    fail "popterm did not select the dummy video driver"
fi

grep -q "bench: shell prompt [0-9]" "$work/daemon.log" ||
    fail "shell prompt was not logged when drained before the I/O pump"
grep -q "bench: first frame after" "$work/daemon.log" ||
    fail "first frame was not logged"

# The shell script's startup table must show the driver and a numeric prompt
# row in the same fast-prompt profile.
out=$(SDL_VIDEO_DRIVER=dummy "$repo_root/tools/bench-startup.sh" \
    --binary "$binary" --config "$config" --fast-prompt \
    --runs 1 --warmup 0 --timeout 5 2>&1) ||
    fail "bench-startup.sh failed: $out"
printf '%s\n' "$out" | grep -q "(driver: dummy)" ||
    fail "bench-startup.sh did not report the dummy driver: $out"
printf '%s\n' "$out" | grep -q "^video driver: dummy$" ||
    fail "bench-startup.sh did not summarize the dummy driver: $out"
printf '%s\n' "$out" | grep -Eq '^shell prompt[[:space:]]+[0-9]' ||
    fail "bench-startup.sh reported no shell prompt timing: $out"
if [ -n "${WAYLAND_DISPLAY:-}" ] &&
    [ -S "${XDG_RUNTIME_DIR:-}/$WAYLAND_DISPLAY" ]; then
    printf '%s\n' "$out" | grep -q "wayland: socket " ||
        fail "bench-startup.sh did not report the linked Wayland socket: $out"
fi

# A Wayland session with no socket must refuse to run instead of silently
# falling back to X11, unless the caller explicitly chose another driver.
if env -u SDL_VIDEO_DRIVER -u SDL_VIDEODRIVER -u POPTERM_XWAYLAND \
    XDG_SESSION_TYPE=wayland WAYLAND_DISPLAY=wayland-missing \
    XDG_RUNTIME_DIR="$work/no-wayland-rt" \
    "$repo_root/tools/bench-startup.sh" --binary "$binary" --config "$config" \
    --runs 1 --timeout 5 >"$work/wayland-refuse.log" 2>&1; then
    fail "bench-startup.sh ran a Wayland session without a Wayland socket"
fi
grep -q "no Wayland socket was found" "$work/wayland-refuse.log" ||
    fail "bench-startup.sh did not explain the missing Wayland socket"

out=$(env -u POPTERM_XWAYLAND SDL_VIDEO_DRIVER=dummy \
    XDG_SESSION_TYPE=wayland WAYLAND_DISPLAY=wayland-missing \
    XDG_RUNTIME_DIR="$work/no-wayland-rt" \
    "$repo_root/tools/bench-startup.sh" --binary "$binary" --config "$config" \
    --fast-prompt --runs 1 --warmup 0 --timeout 5 2>&1) ||
    fail "explicit SDL_VIDEO_DRIVER override failed: $out"
printf '%s\n' "$out" | grep -q "(driver: dummy)" ||
    fail "explicit SDL_VIDEO_DRIVER override did not report dummy: $out"

printf '%s\n' "benchmark checks passed"
