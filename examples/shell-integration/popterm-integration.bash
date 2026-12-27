# popterm shell integration for bash: OSC 133 command marks (marker rail).
#
# Emits the four shell-integration events popterm's marker rail consumes:
#   A  prompt start      (PROMPT_COMMAND, before the prompt text is written)
#   B  prompt end        (rides at the end of PS1, so it arrives after the
#                         prompt text and records the cursor column where the
#                         typed input starts)
#   C  command start     (DEBUG-trap preexec)
#   D  command done      (PROMPT_COMMAND of the next prompt, with the exit code)
#
# Sequence spelling: ESC ] 133 ; <event> BEL -- the same BEL-terminated form
# the iTerm2 / WezTerm integration scripts emit. popterm also accepts ST, but
# BEL is what the proven snippets use.
#
# Usage: source this file from the login startup file popterm's bash reads
# (~/.bash_profile, ~/.bash_login or ~/.profile), or from ~/.bashrc when your
# bash profile sources it.
#
# The POPTERM_SHELL_INTEGRATED sentinel keeps nested shells (and re-sourcing)
# from registering the hooks twice: it is exported, so the outermost
# integrated shell owns the marks and children skip registration.
# PROMPT_COMMAND is extended by prepending/appending, never overwritten, and
# every entry we add is a single simple command, so other integrations keep
# working and remain recognisable to the DEBUG-trap guard below.

# Only interactive shells draw prompts to mark.
case $- in
    *i*) ;;
    *) return 0 ;;
esac

# Dumb terminals do not consume OSC 133. Other terminals are left alone:
# the sequences are passive and ignored by terminals that do not know them.
if [ "${TERM:-dumb}" = dumb ]; then
    return 0
fi

# Already integrated here (or in a parent shell)? Then do nothing.
if [ -n "${POPTERM_SHELL_INTEGRATED:-}" ]; then
    return 0
fi
export POPTERM_SHELL_INTEGRATED=1

# One OSC 133 event, BEL-terminated.
__popterm_osc() {
    printf '\033]133;%s\007' "$1"
}

# The B mark as prompt text: \[ \] make readline count the escape bytes as
# zero width, so line editing and right-aligned prompts keep their math.
__popterm_ps1_mark='\[\e]133;B\a\]'

# True when $1 is one of the PROMPT_COMMAND entries (they are separated by
# ';' or newline). Keeps the DEBUG trap from firing on the prompt machinery
# itself, the way bash-preexec guards it.
__popterm_in_prompt_command() {
    local IFS=$';\n'
    local entry trimmed="${1:-}"
    trimmed="${trimmed#"${trimmed%%[![:space:]]*}"}"
    trimmed="${trimmed%"${trimmed##*[![:space:]]}"}"
    [ -n "$trimmed" ] || return 1
    for entry in ${PROMPT_COMMAND[*]-}; do
        entry="${entry#"${entry%%[![:space:]]*}"}"
        entry="${entry%"${entry##*[![:space:]]}"}"
        [ "$entry" = "$trimmed" ] && return 0
    done
    return 1
}

# precmd equivalent. Runs first in PROMPT_COMMAND so $? is still the
# finished command's status; returns it, so later PROMPT_COMMAND entries and
# a promptvars PS1 keep seeing the real value.
__popterm_precmd() {
    # $?: the finished command's status, still fresh because this entry runs
    # first in PROMPT_COMMAND.
    local STATUS=$?

    # D: the previous command finished with this exit code. Emitted only when
    # a command actually ran (preexec fired), so a Ctrl-C on an empty prompt
    # cannot fabricate a failed command.
    if [ "${__popterm_ran:-0}" = 1 ]; then
        __popterm_osc "D;$STATUS"
        __popterm_ran=0
    fi

    # B rides at the end of PS1 so it lands after the prompt text. Re-add it
    # whenever PS1 does not carry it (first prompt, or a prompt theme that
    # reset PS1); the marked PS1 is never saved over a marked one, so this
    # cannot grow PS1.
    case $PS1 in
        *"$__popterm_ps1_mark"*) ;;
        *) PS1="$PS1$__popterm_ps1_mark" ;;
    esac

    # A: the prompt starts here, before any prompt text is written.
    __popterm_osc "A"

    return "$STATUS"
}

# preexec equivalent: the DEBUG trap fires for every simple command the shell
# executes; the guards below let through exactly one call per interactive
# command line.
__popterm_preexec() {
    # Completions run DEBUG-trapped commands; they are not user commands.
    [ -z "${COMP_LINE:-}" ] || return 0
    # Inside $( ... ) -- including promptvars PS1 expansion -- stdout is
    # captured, not the terminal (bash-preexec's guard).
    [ -t 1 ] || return 0
    # PROMPT_COMMAND entries are not user commands either.
    if __popterm_in_prompt_command "$BASH_COMMAND"; then
        return 0
    fi
    # The one-shot latch armed by __popterm_rearm: the first DEBUG after the
    # prompt is the user's command; loop bodies and subshell internals then
    # see it off and are skipped.
    [ "${__popterm_preexec_mode:-}" = on ] || return 0
    __popterm_preexec_mode=""

    __popterm_osc "C"
    __popterm_ran=1

    # Chain the DEBUG trap that was active before ours (another integration's
    # trap keeps working), the way bash-preexec preserves a prior trap.
    if [ -n "${__popterm_prior_trap:-}" ]; then
        eval "$__popterm_prior_trap"
    fi
}

# Reinstalls our DEBUG trap. Called right after a raw `trap - DEBUG`, so no
# DEBUG trap is active on entry: a trap set here survives the function
# returning on every bash (bash restores a DEBUG trap set inside a function
# when one was already active on entry -- without this dance the install
# would silently vanish on macOS's bash 3.2). Also adopts whatever the
# current trap was as the chained prior trap, so an integration installed
# after us keeps running.
__popterm_install_debug_trap() {
    case "${__popterm_trap_raw:-}" in
        "trap -- '__popterm_preexec' DEBUG" | "__popterm_preexec") ;;
        *)
            # `trap -- 'code' DEBUG` -> code. Parameter expansions instead of
            # a sed pipeline: no forks, and the match reaches the last quote
            # just like bash-preexec's greedy sed.
            __popterm_prior_trap="${__popterm_trap_raw#*\'}"
            __popterm_prior_trap="${__popterm_prior_trap%\'*}"
            ;;
    esac
    trap '__popterm_preexec' DEBUG
    __popterm_trap_installed=1
}

# Arms the one-shot preexec latch at the end of PROMPT_COMMAND and restores
# the $? our append entries consumed, so the prompt and later entries keep
# seeing the value the shell would have had without us.
__popterm_rearm() {
    __popterm_preexec_mode=on
    return "${__popterm_saved_rc:-0}"
}

# Extend PROMPT_COMMAND, never overwrite it: our precmd runs first (fresh $?),
# the append re-arms the preexec latch last. The capture/removal/install
# sequence runs every prompt: bash 3.2 needs the raw `trap - DEBUG` (a
# function cannot replace an active DEBUG trap), and re-capturing keeps a
# later-installed foreign trap chained. Works for the string form (any bash)
# and the array form (bash >= 5.1).
case "${PROMPT_COMMAND[*]:-}" in
    *__popterm_precmd*) ;;
    *)
        case "$(declare -p PROMPT_COMMAND 2>/dev/null)" in
            "declare -a"*)
                PROMPT_COMMAND=("__popterm_precmd" ${PROMPT_COMMAND[@]+"${PROMPT_COMMAND[@]}"} \
                    '__popterm_saved_rc=$?' '__popterm_trap_raw=$(trap -p DEBUG 2>/dev/null)' \
                    'trap - DEBUG' '__popterm_install_debug_trap' '__popterm_rearm')
                ;;
            *)
                PROMPT_COMMAND='__popterm_precmd'"${PROMPT_COMMAND:+;$PROMPT_COMMAND}"';__popterm_saved_rc=$?;__popterm_trap_raw=$(trap -p DEBUG 2>/dev/null);trap - DEBUG;__popterm_install_debug_trap;__popterm_rearm'
                ;;
        esac
        ;;
esac
