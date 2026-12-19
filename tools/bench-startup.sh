#!/usr/bin/env bash
#
# Cold-start benchmark for popterm.
#
# Runs the app a number of times with POPTERM_BENCH=1, parses the `bench:`
# stage lines from stderr, and prints min/median/max per stage plus the
# total-to-first-frame time. Every run is asked to quit through the normal
# `--quit` IPC command, and the temporary config/socket/log directory is
# removed on exit so no process or artifact is left behind.
#
# Usage:
#   tools/bench-startup.sh [options]
#
#   --binary <path>   binary or .app bundle to run (default: build/popterm.app
#                     on macOS, build/popterm elsewhere)
#   --runs <n>        measured runs (default: 5)
#   --warmup <n>      extra runs discarded before measuring (default: 0)
#   --config <path>   config file to copy into the sandbox
#                     (default: examples/config.toml)
#   --fast-prompt     rewrite the copied config to shell = "/bin/sh": shows
#                     the app-init-bound floor instead of the user's rc time
#   --timeout <sec>   per-run wait for the first frame / prompt (default: 10)
#   --budget-ms <n>   fail (exit 1) when the median process-to-first-frame
#                     time exceeds n ms (default: no budget)
#   --keep-logs <dir> keep the per-run logs in <dir> for inspection
#   -h, --help        show this help
#
# Notes:
#   * Each run gets its own TMPDIR (and XDG_RUNTIME_DIR on Linux), so the
#     single-instance socket never collides with a real running popterm (or
#     with a previous run). In a Wayland session the real Wayland socket is
#     symlinked into that runtime directory so SDL still reaches the compositor.
#   * The result prints the SDL video driver used by each run. When the
#     session is Wayland, SDL is required to select the wayland driver; an X11
#     fallback is an error unless POPTERM_XWAYLAND or SDL_VIDEO_DRIVER was set
#     explicitly.
#   * Run 1 usually pays cold page-cache / code-signature costs. Use
#     `--warmup 1` to report steady-state numbers instead.
#   * `first frame` is measured from App::run(). `process -> first frame`
#     starts at the top of main(), so it also includes argument parsing and
#     child-reaper startup (but not the dynamic loader before main()).
#   * Exit status is non-zero if a measured run never logged the first frame,
#     if a Wayland session silently fell back to X11, or if --budget-ms was
#     given and the budget was exceeded.

set -u

script_dir=$(cd -- "$(dirname -- "$0")" && pwd)
repo_root=$(cd -- "$script_dir/.." && pwd)

binary=""
runs=5
warmup=0
config="$repo_root/examples/config.toml"
fast_prompt=0
timeout_s=10
budget_ms=""
keep_logs=""

usage() {
    cat <<'EOF'
Cold-start benchmark for popterm.

Runs the app N times with POPTERM_BENCH=1, parses the `bench:` stage lines and
prints min/median/max per stage plus the total-to-first-frame time.

Usage: tools/bench-startup.sh [options]

  --binary <path>   binary or .app bundle to run (default: build/popterm.app
                    on macOS, build/popterm elsewhere)
  --runs <n>        measured runs (default: 5)
  --warmup <n>      extra runs discarded before measuring (default: 0)
  --config <path>   config file to copy into the sandbox
                    (default: examples/config.toml)
  --fast-prompt     rewrite the copied config to shell = "/bin/sh": shows
                    the app-init-bound floor instead of the user's rc time
  --timeout <sec>   per-run wait for the first frame / prompt (default: 10)
  --budget-ms <n>   fail (exit 1) when the median process-to-first-frame
                    time exceeds n ms (default: no budget)
  --keep-logs <dir> keep the per-run logs in <dir> for inspection
  -h, --help        show this help

Notes:
  * Each run gets its own TMPDIR (and XDG_RUNTIME_DIR on Linux), so the
    single-instance socket never collides with a real running popterm or a
    previous run. In a Wayland session the real Wayland socket is symlinked
    into that runtime directory so SDL still reaches the compositor.
  * Each run reports the SDL video driver it used. In a Wayland session an X11
    fallback fails the run unless POPTERM_XWAYLAND or SDL_VIDEO_DRIVER was set
    explicitly.
  * Run 1 usually pays cold page-cache / code-signature costs. Use
    --warmup 1 to report steady-state numbers instead.
  * `first frame` is measured from App::run(). `process -> first frame`
    starts at the top of main(), so it also includes argument parsing and
    child-reaper startup (but not the dynamic loader before main()).
  * Exit status is non-zero if a measured run never logged the first frame,
    if a Wayland session silently fell back to X11, or if --budget-ms was
    given and the budget was exceeded.
EOF
}

die() {
    printf 'bench-startup: %s\n' "$1" >&2
    exit 2
}

is_uint() {
    case "$1" in
        '' | *[!0-9]*) return 1 ;;
        *) return 0 ;;
    esac
}

while [ "$#" -gt 0 ]; do
    case "$1" in
        --binary)
            [ "$#" -ge 2 ] || die "--binary requires a path"
            binary=$2
            shift 2
            ;;
        --runs)
            [ "$#" -ge 2 ] || die "--runs requires a number"
            is_uint "$2" && [ "$2" -gt 0 ] || die "--runs must be a positive integer"
            runs=$2
            shift 2
            ;;
        --warmup)
            [ "$#" -ge 2 ] || die "--warmup requires a number"
            is_uint "$2" || die "--warmup must be a non-negative integer"
            warmup=$2
            shift 2
            ;;
        --config)
            [ "$#" -ge 2 ] || die "--config requires a path"
            config=$2
            shift 2
            ;;
        --fast-prompt)
            fast_prompt=1
            shift
            ;;
        --timeout)
            [ "$#" -ge 2 ] || die "--timeout requires a number"
            is_uint "$2" && [ "$2" -gt 0 ] || die "--timeout must be a positive integer"
            timeout_s=$2
            shift 2
            ;;
        --budget-ms)
            [ "$#" -ge 2 ] || die "--budget-ms requires a number"
            is_uint "$2" || die "--budget-ms must be a non-negative integer"
            budget_ms=$2
            shift 2
            ;;
        --keep-logs)
            [ "$#" -ge 2 ] || die "--keep-logs requires a directory"
            keep_logs=$2
            shift 2
            ;;
        -h | --help)
            usage
            exit 0
            ;;
        *)
            die "unknown argument: $1 (try --help)"
            ;;
    esac
done

if [ -z "$binary" ]; then
    case "$(uname -s)" in
        Darwin) default_binary="$repo_root/build/popterm.app/Contents/MacOS/popterm" ;;
        *) default_binary="$repo_root/build/popterm" ;;
    esac
    if [ -x "$default_binary" ]; then
        binary=$default_binary
    else
        die "no binary found at $default_binary; pass --binary <path>"
    fi
fi

# Accept a .app bundle as well as the executable inside it.
case "$binary" in
    *.app)
        app_exec="$binary/Contents/MacOS/$(basename "$binary" .app)"
        if [ ! -x "$app_exec" ] && [ -x "$binary/Contents/MacOS/popterm" ]; then
            app_exec="$binary/Contents/MacOS/popterm"
        fi
        binary=$app_exec
        ;;
esac
[ -x "$binary" ] || die "not executable: $binary"
binary=$(cd -- "$(dirname -- "$binary")" && pwd)/$(basename "$binary")
[ -f "$config" ] || die "config file not found: $config"

# Capture the host session before replacing XDG_RUNTIME_DIR per run. SDL
# locates the Wayland socket under XDG_RUNTIME_DIR; if we only point that at a
# temporary directory, SDL silently falls back to X11/XWayland when DISPLAY is
# set.
host_xdg_runtime_dir=${XDG_RUNTIME_DIR:-}
host_wayland_display=${WAYLAND_DISPLAY:-}
host_session_type=${XDG_SESSION_TYPE:-}
host_sdl_video_driver=${SDL_VIDEO_DRIVER:-${SDL_VIDEODRIVER:-}}
host_xwayland=${POPTERM_XWAYLAND:-}

is_truthy() {
    case "$1" in
        1 | true | TRUE | True | yes | YES | Yes | on | ON | On) return 0 ;;
        *) return 1 ;;
    esac
}

host_wayland_session=0
if [ -n "$host_wayland_display" ] || [ "$host_session_type" = "wayland" ]; then
    host_wayland_session=1
fi

wayland_source=""
if [ -n "$host_wayland_display" ]; then
    case "$host_wayland_display" in
        /*) wayland_source=$host_wayland_display ;;
        *)
            if [ -n "$host_xdg_runtime_dir" ]; then
                wayland_source="$host_xdg_runtime_dir/$host_wayland_display"
            fi
            ;;
    esac
elif [ -n "$host_xdg_runtime_dir" ] && [ -S "$host_xdg_runtime_dir/wayland-0" ]; then
    wayland_source="$host_xdg_runtime_dir/wayland-0"
fi

# Enforce Wayland only in a Wayland session and only when the caller did not
# explicitly ask for another driver (POPTERM_XWAYLAND=1 or SDL_VIDEO_DRIVER).
enforce_wayland=0
if [ "$host_wayland_session" -eq 1 ] && ! is_truthy "$host_xwayland" &&
    [ -z "$host_sdl_video_driver" ]; then
    enforce_wayland=1
fi

if [ "$enforce_wayland" -eq 1 ] && [ ! -S "$wayland_source" ]; then
    die "Wayland session detected but no Wayland socket was found (WAYLAND_DISPLAY='${host_wayland_display}', XDG_RUNTIME_DIR='${host_xdg_runtime_dir}'); refusing to run where SDL could silently fall back to X11. Set POPTERM_XWAYLAND=1 or SDL_VIDEO_DRIVER to measure another driver on purpose."
fi

# Fixed local socket name inside each run's private runtime directory.
wayland_local_display=""
if [ -S "$wayland_source" ]; then
    wayland_local_display="wayland-bench"
fi

# Keep the parent environment from changing the measurement or hiding the
# bench lines: the app's own `--log-level 2` sets the level after arg parsing,
# but POPTERM_LOG would override it later in main().
unset POPTERM_LOG POPTERM_BENCH POPTERM_CONFIG

tmp_base=${TMPDIR:-/tmp}
tmp_base=${tmp_base%/}
work=$(mktemp -d "$tmp_base/popterm-bench.XXXXXX") || die "mktemp failed"
config_copy="$work/config.toml"
raw="$work/raw.txt"
: > "$raw"
app_pid=""
failed=0

cp "$config" "$config_copy" || die "cannot copy $config"

# Fast-prompt profile: keep the benchmark config otherwise untouched and
# replace its [term] shell with /bin/sh, which starts without the user's rc
# files. The default profile measures exactly what the user's shell costs.
if [ "$fast_prompt" -eq 1 ]; then
    awk '
        BEGIN { in_term = 0; done = 0 }
        /^\[/ {
            if (in_term && !done) {
                print "shell = \"/bin/sh\""
                done = 1
            }
            in_term = ($0 ~ /^\[term\][ \t]*$/)
        }
        in_term && !done && /^[ \t]*shell[ \t]*=/ {
            print "shell = \"/bin/sh\""
            done = 1
            next
        }
        { print }
        END {
            if (done) exit
            if (!in_term) print "\n[term]"
            print "shell = \"/bin/sh\""
        }' "$config_copy" >"$config_copy.fast" ||
        die "cannot rewrite $config_copy for --fast-prompt"
    mv "$config_copy.fast" "$config_copy" || die "cannot replace $config_copy"
fi

# True while pid exists and is not a zombie.
alive() {
    state=$(ps -p "$1" -o stat= 2>/dev/null | tr -d ' ')
    case "$state" in
        '' | Z* | z*) return 1 ;;
        *) return 0 ;;
    esac
}

stop_app() {
    [ -n "$app_pid" ] || return 0
    if alive "$app_pid"; then
        # The normal path: the socket exists by the time the first frame was
        # logged, so quit is delivered as a regular IPC command.
        quit_env=(TMPDIR="$run_tmp" XDG_RUNTIME_DIR="$run_tmp")
        [ -n "$wayland_local_display" ] &&
            quit_env+=(WAYLAND_DISPLAY="$wayland_local_display")
        env "${quit_env[@]}" POPTERM_LOG_FILE=none "$binary" --quit \
            >/dev/null 2>&1 || true
        waited=0
        while alive "$app_pid" && [ "$waited" -lt 150 ]; do
            sleep 0.02
            waited=$((waited + 1))
        done
        if alive "$app_pid"; then
            kill -TERM "$app_pid" 2>/dev/null || true
            sleep 0.2
            if alive "$app_pid"; then
                kill -KILL "$app_pid" 2>/dev/null || true
                sleep 0.1
            fi
        fi
    fi
    wait "$app_pid" 2>/dev/null || true
    if alive "$app_pid"; then
        printf 'bench-startup: warning: could not stop pid %s\n' "$app_pid" >&2
        failed=1
    fi
    app_pid=""
}

cleanup() {
    stop_app
    if [ -n "$keep_logs" ] && [ -d "$work" ]; then
        mkdir -p "$keep_logs" || true
        cp -R "$work/." "$keep_logs/" 2>/dev/null || true
        printf 'bench-startup: logs kept in %s\n' "$keep_logs" >&2
    fi
    [ -n "$work" ] && rm -rf "$work"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

# Extracts "<label> <value>" pairs from one log. The first number after the
# `bench: ` prefix is the measured value; labels are everything before it.
extract_pairs() {
    awk '
        /bench: / {
            line = $0
            sub(/.*bench: /, "", line)
            if (!match(line, /[0-9]+(\.[0-9]+)?/)) next
            label = substr(line, 1, RSTART - 1)
            sub(/[ \t]+$/, "", label)
            if (label == "first frame after") label = "first frame"
            print label "|" substr(line, RSTART, RLENGTH)
        }' "$1"
}

value_for() {
    extract_pairs "$2" | awk -F'|' -v want="$1" '$1 == want { print $2; exit }'
}

video_driver_for() {
    awk '
        /video: driver / {
            driver = $NF
        }
        END { print driver }' "$1"
}

# Prints one table row from a sorted values file.
print_stats() {
    awk -v label="$2" '
        { value[NR] = $1 }
        END {
            if (NR == 0) {
                printf "%-26s %8s %8s %8s\n", label, "-", "-", "-"
                exit
            }
            if (NR % 2) median = value[(NR + 1) / 2]
            else median = (value[NR / 2] + value[NR / 2 + 1]) / 2
            printf "%-26s %8.1f %8.1f %8.1f\n", label, value[1], median, value[NR]
        }' "$1"
}

# Prints the median of the measured values for one label, or nothing when the
# label never appeared. Used by the --budget-ms guardrail.
median_of() {
    awk -F'|' -v want="$1" '$2 == want { print $3 }' "$raw" | sort -n |
        awk '
            { value[NR] = $1 }
            END {
                if (NR == 0) exit
                if (NR % 2) median = value[(NR + 1) / 2]
                else median = (value[NR / 2] + value[NR / 2 + 1]) / 2
                printf "%.1f", median
            }'
}

stage_labels=(
    "process -> run"
    "config.load"
    "config.paths"
    "config.lang"
    "config.keys"
    "pty"
    "spawn at"
    "sdl-init"
    "window+gfx"
    "font+atlas"
    "engine"
    "ipc+hotkey"
    "tray setup"
    "shell prompt"
    "process -> first frame"
    "first frame"
    "show -> first frame"
    "show -> fully visible"
)

total_runs=$((warmup + runs))

printf 'popterm startup benchmark\n'
printf 'binary: %s\n' "$binary"
if [ "$fast_prompt" -eq 1 ]; then
    printf 'config: %s (copied, shell = /bin/sh)\n' "$config"
else
    printf 'config: %s (copied)\n' "$config"
fi
if [ -n "$wayland_source" ] && [ -S "$wayland_source" ]; then
    printf 'wayland: socket %s (linked as %s in each isolated runtime dir)\n' \
        "$wayland_source" "$wayland_local_display"
elif [ "$host_wayland_session" -eq 0 ]; then
    printf 'wayland: not a Wayland session\n'
fi
if [ "$enforce_wayland" -eq 1 ]; then
    printf 'video driver: requiring wayland (silent X11 fallback fails the run)\n'
fi
printf 'runs:   %d measured' "$runs"
[ "$warmup" -gt 0 ] && printf ' + %d warmup' "$warmup"
printf '\n\n'

index=0
while [ "$index" -lt "$total_runs" ]; do
    index=$((index + 1))
    log="$work/run-$index.log"
    run_tmp="$work/tmp-$index"
    mkdir -p "$run_tmp"
    : > "$log"

    if [ -n "$wayland_local_display" ]; then
        ln -s "$wayland_source" "$run_tmp/$wayland_local_display" ||
            die "cannot link Wayland socket into $run_tmp"
    fi
    run_env=(TMPDIR="$run_tmp" XDG_RUNTIME_DIR="$run_tmp")
    [ -n "$wayland_local_display" ] &&
        run_env+=(WAYLAND_DISPLAY="$wayland_local_display")

    env "${run_env[@]}" POPTERM_BENCH=1 \
        POPTERM_LOG_FILE="$run_tmp/popterm.log" \
        "$binary" --config "$config_copy" --log-level 2 --show \
        >"$log" 2>&1 &
    app_pid=$!

    # Ready when the first frame is on screen and the shell prompt arrived.
    # The fully-visible line also covers the show animation; it may be absent
    # if the window never becomes visible, so it is only waited for until the
    # per-run deadline.
    waited=0
    while [ "$waited" -lt $((timeout_s * 50)) ]; do
        if grep -q "bench: first frame after" "$log" 2>/dev/null &&
            grep -q "bench: shell prompt" "$log" 2>/dev/null &&
            grep -q "bench: show -> fully visible" "$log" 2>/dev/null; then
            break
        fi
        if ! alive "$app_pid"; then
            break
        fi
        sleep 0.02
        waited=$((waited + 1))
    done

    stop_app

    total=$(value_for "first frame" "$log")
    if [ -z "$total" ]; then
        printf 'run %d: FAILED (no first-frame bench line)\n' "$index" >&2
        tail -n 20 "$log" >&2
        failed=1
        continue
    fi

    driver=$(video_driver_for "$log")
    if [ -z "$driver" ]; then
        printf 'run %d: FAILED (no SDL video driver line in log)\n' "$index" >&2
        tail -n 20 "$log" >&2
        failed=1
        continue
    fi
    printf '%s\n' "$driver" >>"$work/drivers.txt"
    if [ "$enforce_wayland" -eq 1 ] && [ "$driver" != "wayland" ]; then
        printf 'run %d: FAILED (Wayland session selected SDL driver %s)\n' \
            "$index" "$driver" >&2
        grep -E 'video: driver|startup:' "$log" >&2 || true
        failed=1
        continue
    fi

    if [ "$index" -le "$warmup" ]; then
        printf 'warmup %d: %s ms to first frame (driver: %s)\n' \
            "$index" "$total" "$driver"
    else
        printf 'run %d: %s ms to first frame (driver: %s)\n' \
            "$((index - warmup))" "$total" "$driver"
        extract_pairs "$log" |
            while IFS='|' read -r label value; do
                printf '%d|%s|%s\n' "$index" "$label" "$value" >>"$raw"
            done
    fi
done

printf '\n%-26s %8s %8s %8s\n' "stage" "min" "median" "max"
printf '%-26s %8s %8s %8s\n' "--------------------------" "--------" "--------" "--------"
for label in "${stage_labels[@]}"; do
    case "$label" in
        "first frame") display="first frame (App::run)" ;;
        "process -> first frame") display="process -> first frame" ;;
        "spawn at") display="spawn at (from App::run)" ;;
        *) display=$label ;;
    esac
    values="$work/values.txt"
    awk -F'|' -v want="$label" '$2 == want { print $3 }' "$raw" |
        sort -n >"$values"
    print_stats "$values" "$display"
done

# Any new probe that is not in the list above still shows up instead of being
# silently dropped.
awk -F'|' '{ print $2 }' "$raw" | sort -u |
    while IFS= read -r label; do
        known=0
        for candidate in "${stage_labels[@]}"; do
            if [ "$candidate" = "$label" ]; then
                known=1
                break
            fi
        done
        if [ "$known" -eq 0 ]; then
            values="$work/values-other.txt"
            awk -F'|' -v want="$label" '$2 == want { print $3 }' "$raw" |
                sort -n >"$values"
            print_stats "$values" "$label (other)"
        fi
    done

if [ -s "$work/drivers.txt" ]; then
    printf '\nvideo driver: %s\n' \
        "$(sort -u "$work/drivers.txt" | awk 'NR > 1 { printf ", " } { printf "%s", $0 }')"
fi

printf '\n'
if [ "$failed" -ne 0 ]; then
    printf 'bench-startup: one or more runs failed\n' >&2
    exit 1
fi

if [ -n "$budget_ms" ]; then
    # Prefer the process-entry value. Older binaries only log the App::run
    # relative first frame; fall back to it rather than skipping the check
    # silently.
    budget_metric=""
    for candidate in "process -> first frame" "first frame"; do
        if awk -F'|' -v want="$candidate" \
            '$2 == want { found = 1 } END { exit !found }' "$raw"; then
            budget_metric=$candidate
            break
        fi
    done
    if [ -z "$budget_metric" ]; then
        printf 'bench-startup: budget not checked: no first-frame measurement\n' >&2
        exit 1
    fi
    median=$(median_of "$budget_metric")
    if [ -z "$median" ]; then
        printf 'bench-startup: budget not checked: no %s measurement\n' \
            "$budget_metric" >&2
        exit 1
    fi
    over=$(awk -v m="$median" -v b="$budget_ms" \
        'BEGIN { print (m > b) ? 1 : 0 }')
    if [ "$over" -eq 1 ]; then
        printf 'bench-startup: budget exceeded: %s median %s ms > %s ms\n' \
            "$budget_metric" "$median" "$budget_ms" >&2
        exit 1
    fi
    printf 'bench-startup: budget ok: %s median %s ms <= %s ms\n' \
        "$budget_metric" "$median" "$budget_ms"
fi
exit 0
