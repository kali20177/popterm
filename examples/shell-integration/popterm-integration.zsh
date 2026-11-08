# popterm shell integration for zsh: OSC 133 command marks (marker rail).
#
# Emits the four shell-integration events popterm's marker rail consumes:
#   A  prompt start      (precmd, before the prompt text is written)
#   B  prompt end        (rides at the end of PS1, so it arrives after the
#                         prompt text and records the cursor column where the
#                         typed input starts)
#   C  command start     (preexec)
#   D  command done      (precmd of the next prompt, with the exit code)
#
# Sequence spelling: ESC ] 133 ; <event> BEL -- the same BEL-terminated form
# the iTerm2 / WezTerm integration scripts emit. popterm also accepts ST, but
# BEL is what the proven snippets use.
#
# Usage: source this file from ~/.zshrc.
#
# The POPTERM_SHELL_INTEGRATED sentinel keeps nested shells (and re-sourcing)
# from registering the hooks twice: it is exported, so the outermost
# integrated shell owns the marks and children skip registration.

# Only interactive shells draw prompts to mark.
[[ -o interactive ]] || return 0

# Dumb terminals do not consume OSC 133. Other terminals are left alone:
# the sequences are passive and ignored by terminals that do not know them.
[[ "${TERM:-dumb}" == dumb ]] && return 0

# Already integrated here (or in a parent shell)? Then do nothing.
if [[ -n "${POPTERM_SHELL_INTEGRATED:-}" ]]; then
    return 0
fi
export POPTERM_SHELL_INTEGRATED=1

# One OSC 133 event, BEL-terminated.
__popterm_osc() {
    printf '\033]133;%s\007' "$1"
}

# The B mark as prompt-escape-wrapped text: %{ %} makes zsh count it as zero
# width, so prompt-width math (zle wrapping, right-aligned prompts) is not
# skewed by the escape bytes.
__popterm_ps1_mark=$'%{\e]133;B\a%}'

# PS1 bookkeeping for the B mark: the raw prompt the user (or their theme)
# set, and the marked copy currently displayed. Empty until first marked.
__popterm_raw_ps1=""
__popterm_marked_ps1=""

# Tracks whether preexec ran since the last D, so a Ctrl-C on an empty prompt
# cannot fabricate a finished command.
__popterm_ran=0

__popterm_precmd() {
    # NB: lowercase `status` is zsh's read-only name for $?, so the local
    # takes the uppercase spelling the iTerm2 integration uses too.
    local STATUS=$?

    # D: the previous command finished with this exit code. Emitted only when
    # a command actually ran (preexec fired).
    if [[ "${__popterm_ran}" == 1 ]]; then
        __popterm_osc "D;$STATUS"
        __popterm_ran=0
    fi

    # B rides at the end of PS1 so it lands after the prompt text. Re-add it
    # whenever PS1 does not carry it (first prompt, or a prompt theme that
    # reset PS1); the marked PS1 is never saved over a marked one, so this
    # cannot grow PS1.
    if [[ $PS1 != *"$__popterm_ps1_mark"* ]]; then
        __popterm_raw_ps1=$PS1
        PS1="$PS1$__popterm_ps1_mark"
        __popterm_marked_ps1=$PS1
    fi

    # A: the prompt starts here, before any prompt text is written.
    __popterm_osc "A"
}

__popterm_preexec() {
    # While the command runs, show it the raw prompt it was started from
    # (iTerm2's invariant: PS1 carries our escapes only while the prompt is
    # displayed). Skipped when something else changed PS1 in the meantime.
    if [[ -n "${__popterm_marked_ps1+x}" && $PS1 == "$__popterm_marked_ps1" ]]; then
        PS1="$__popterm_raw_ps1"
    fi
    __popterm_osc "C"
    __popterm_ran=1
}

# Register the hooks ahead of whatever is already registered: our precmd must
# read $? before any other precmd clobbers it. Declaring the arrays global
# keeps them arrays even when the user's rc is stricter than the default.
typeset -ga precmd_functions preexec_functions
precmd_functions=(__popterm_precmd ${precmd_functions[@]-})
preexec_functions=(__popterm_preexec ${preexec_functions[@]-})
