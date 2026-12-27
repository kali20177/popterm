# popterm shell integration for fish: OSC 133 command marks (marker rail).
#
# Emits the four shell-integration events popterm's marker rail consumes:
#   A  prompt start      (fish_prompt event, before the prompt text is written)
#   B  prompt end        (after fish_prompt, so it records the cursor column
#                         where the typed input starts)
#   C  command start     (fish_preexec)
#   D  command done      (fish_postexec of the finished command, with its exit
#                         status)
#
# Sequence spelling: ESC ] 133 ; <event> BEL -- the same BEL-terminated form
# the iTerm2 / WezTerm integration scripts emit. popterm also accepts ST, but
# BEL is what the proven snippets use.
#
# Usage: source this file at the end of ~/.config/fish/config.fish (so it wraps
# any fish_prompt defined earlier).
#
# The POPTERM_SHELL_INTEGRATED sentinel keeps nested shells (and re-sourcing)
# from registering the hooks twice: it is exported, so the outermost
# integrated shell owns the marks and children skip registration.

# Only interactive shells draw prompts to mark.
status is-interactive; or return

# Dumb terminals do not consume OSC 133. Other terminals are left alone:
# the sequences are passive and ignored by terminals that do not know them.
if test "$TERM" = dumb
    return
end

# Already integrated here (or in a parent shell)? Then do nothing.
if set -q POPTERM_SHELL_INTEGRATED
    return
end
set -gx POPTERM_SHELL_INTEGRATED 1

# One OSC 133 event, BEL-terminated.
function __popterm_osc
    builtin printf '\e]133;%s\a' "$argv[1]"
end

# Tracks whether preexec ran since the last D, so a Ctrl-C on an empty prompt
# cannot fabricate a finished command.
set -g __popterm_ran 0

function __popterm_preexec --on-event fish_preexec
    __popterm_osc C
    set -g __popterm_ran 1
end

function __popterm_postexec --on-event fish_postexec
    # Capture $status before any command (including test) can overwrite it.
    set -l saved_status $status
    if test "$__popterm_ran" = 1
        __popterm_osc "D;$saved_status"
        set -g __popterm_ran 0
    end
end

# A: prompt start. The fish_prompt event fires before fish_prompt runs, and
# fish restores the finished command's status/pipestatus for the prompt
# function despite the commands run here.
function __popterm_prompt_start --on-event fish_prompt
    __popterm_osc A
end

# B: prompt end. Wrap the active prompt instead of the event handler so the
# mark lands after the prompt text (the hover preview reads the column where
# typed input starts from it).
if functions --query fish_prompt
    functions --copy fish_prompt __popterm_fish_prompt
    function fish_prompt
        __popterm_fish_prompt $argv
        __popterm_osc B
    end
end
