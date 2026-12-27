// Shell integration (OSC 133 command marks) installer and probe state.
//
// The settings panel shows the detected shell and lets the user install the
// integration with one click. The panel only renders ShellIntegrationState
// and reports ShellIntegrationAction::Install; App runs the filesystem work
// through this module and feeds the probed state back.
#pragma once

#include <string>
#include <string_view>

#include "core/Result.h"

namespace pt {

enum class ShellKind {
    Unsupported,
    Bash,
    Zsh,
    Fish,
};

enum class ShellIntegrationAction {
    None,
    Install,
};

// Why an otherwise supported shell cannot be installed in this environment.
// Separate from `supported` so the panel can distinguish an unsupported shell
// type from a missing HOME/ZDOTDIR instead of calling both unsupported.
enum class ShellIntegrationBlocker {
    None,
    UnsupportedShell,
    MissingHome,
    RelativeZdotdir,
    MissingConfigDir,
};

// View state shared between App and the settings panel. Locale-independent:
// the panel owns the bilingual copy and only appends `error` (an OS/runtime
// reason) after the localized failure prefix.
struct ShellIntegrationState {
    std::string shell;      // resolved shell program, e.g. /usr/bin/zsh
    std::string shellName;  // basename shown in the panel, e.g. zsh
    bool supported = false;
    ShellIntegrationBlocker blocker = ShellIntegrationBlocker::None;
    std::string rcPath;     // startup file that receives the source line
    std::string scriptPath; // managed script written under the config dir
    bool installed = false;
    // Set only after a real install attempt failed; probe leaves it empty.
    std::string error;
};

// Inputs used to resolve the shell and its startup files. Production fills
// this from the active config and environment; tests pass isolated roots.
struct ShellIntegrationEnv {
    // Effective shell popterm launches: [term] shell, else $SHELL, else
    // /bin/sh. Use resolveShellProgram() to build it from the two sources.
    std::string shell;
    // Popterm config file. Only a fallback base directory for scripts when
    // HOME/XDG_CONFIG_HOME cannot name the user config directory.
    std::string configPath;
    std::string home;           // $HOME
    std::string zdotdir;        // $ZDOTDIR (zsh only, optional)
    std::string xdgConfigHome;  // $XDG_CONFIG_HOME (optional)
};

struct ShellIntegrationInstallResult {
    std::string rcPath;
    std::string scriptPath;
};

// Effective shell program from [term] shell and $SHELL.
std::string resolveShellProgram(std::string_view configuredShell,
                                std::string_view environmentShell);

// Classifies a shell program path or name. Only bash, zsh and fish have
// integration scripts; POSIX sh/dash has no portable preexec hook and stays
// unsupported.
ShellKind shellKindForProgram(std::string_view program);
const char* shellKindName(ShellKind kind);

// File name (`popterm-integration.<ext>`) and embedded script text. Empty for
// Unsupported.
std::string shellIntegrationScriptName(ShellKind kind);
std::string_view shellIntegrationScript(ShellKind kind);

// Managed script path under the popterm config directory's shell-integration/
// subdirectory (always absolute), and the startup file the source line goes
// into:
//   bash: first existing of ~/.bash_profile, ~/.bash_login, ~/.profile (bash
//         runs as a login shell in popterm), else ~/.bash_profile
//   zsh:  $ZDOTDIR/.zshrc (or ~/.zshrc); ZDOTDIR must be absolute
//   fish: $XDG_CONFIG_HOME/fish/config.fish (or ~/.config/fish/config.fish)
// Empty when the shell is unsupported or the needed roots are missing.
std::string shellIntegrationScriptPath(ShellKind kind,
                                       const ShellIntegrationEnv& env);
std::string shellIntegrationRcPath(ShellKind kind,
                                   const ShellIntegrationEnv& env);

// Shell-quoted `source <script>` line for the startup file, plus the quoting
// helper (exported for tests).
std::string shellIntegrationQuote(ShellKind kind, std::string_view text);
std::string shellIntegrationSourceLine(ShellKind kind,
                                       std::string_view scriptPath);

// Reads the current state without modifying anything.
ShellIntegrationState probeShellIntegration(const ShellIntegrationEnv& env);

// Writes the embedded script for the detected shell under the config dir and
// appends the managed source line to the startup file when it is not already
// present. Idempotent: a second call rewrites the script but leaves the
// startup file untouched.
Result<ShellIntegrationInstallResult> installShellIntegration(
    const ShellIntegrationEnv& env);

}  // namespace pt
