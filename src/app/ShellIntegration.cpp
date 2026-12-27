#include "app/ShellIntegration.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>

#include "ShellIntegrationScripts.h"

namespace pt {
namespace {

namespace fs = std::filesystem;

std::string baseName(std::string_view path) {
    const std::size_t slash = path.find_last_of('/');
    std::string name =
        slash == std::string_view::npos ? std::string(path)
                                        : std::string(path.substr(slash + 1));
    if (!name.empty() && name.front() == '-') name.erase(0, 1);
    return name;
}

bool fileContainsLine(const std::string& path, std::string_view line) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::string current;
    while (std::getline(in, current)) {
        if (!current.empty() && current.back() == '\r') current.pop_back();
        if (current == line) return true;
    }
    return false;
}

std::string errorText(const std::error_code& ec) {
    return ec.message();
}

// Absolute, lexically normalized path; empty on failure.
std::string absolutePath(const fs::path& path) {
    std::error_code ec;
    fs::path absolute = fs::absolute(path, ec);
    if (ec || absolute.empty()) return {};
    return absolute.lexically_normal().string();
}

// The user's popterm config directory. Prefers the standard per-user location
// (XDG_CONFIG_HOME/popterm on Linux, ~/Library/Application Support/popterm on
// macOS) so a custom --config path never writes into the source tree. Falls
// back to the loaded config file's directory only when the environment has no
// HOME/XDG_CONFIG_HOME (e.g. a stripped systemd service), still resolving it
// to an absolute path for the startup-file source line.
std::string poptermConfigDir(const ShellIntegrationEnv& env) {
#if defined(__APPLE__)
    if (!env.home.empty()) {
        const std::string home = absolutePath(env.home);
        if (!home.empty()) {
            return (fs::path(home) / "Library" / "Application Support" /
                    "popterm")
                .string();
        }
    }
#else
    if (!env.xdgConfigHome.empty() &&
        fs::path(env.xdgConfigHome).is_absolute()) {
        const std::string xdg = absolutePath(env.xdgConfigHome);
        if (!xdg.empty()) {
            return (fs::path(xdg) / "popterm").string();
        }
    }
    if (!env.home.empty()) {
        const std::string home = absolutePath(env.home);
        if (!home.empty()) {
            return (fs::path(home) / ".config" / "popterm").string();
        }
    }
#endif
    if (!env.configPath.empty()) {
        const std::string config = absolutePath(env.configPath);
        if (!config.empty()) {
            const fs::path parent = fs::path(config).parent_path();
            if (!parent.empty()) return parent.string();
        }
    }
    return {};
}

ShellIntegrationBlocker rcPathBlocker(ShellKind kind,
                                      const ShellIntegrationEnv& env) {
    if (kind == ShellKind::Zsh && !env.zdotdir.empty() &&
        !fs::path(env.zdotdir).is_absolute()) {
        return ShellIntegrationBlocker::RelativeZdotdir;
    }
    return ShellIntegrationBlocker::MissingHome;
}

std::string blockerMessage(const ShellIntegrationState& state) {
    switch (state.blocker) {
        case ShellIntegrationBlocker::UnsupportedShell:
            return "unsupported shell: " + state.shellName;
        case ShellIntegrationBlocker::MissingHome:
            return "cannot determine shell startup file: HOME is not set";
        case ShellIntegrationBlocker::RelativeZdotdir:
            return "cannot determine shell startup file: ZDOTDIR must be "
                   "absolute";
        case ShellIntegrationBlocker::MissingConfigDir:
            return "cannot determine popterm config directory";
        case ShellIntegrationBlocker::None:
            break;
    }
    return {};
}

}  // namespace

std::string resolveShellProgram(std::string_view configuredShell,
                                std::string_view environmentShell) {
    if (!configuredShell.empty()) return std::string(configuredShell);
    if (!environmentShell.empty()) return std::string(environmentShell);
    return "/bin/sh";
}

ShellKind shellKindForProgram(std::string_view program) {
    const std::string name = baseName(program);
    if (name == "bash") return ShellKind::Bash;
    if (name == "zsh") return ShellKind::Zsh;
    if (name == "fish") return ShellKind::Fish;
    return ShellKind::Unsupported;
}

const char* shellKindName(ShellKind kind) {
    switch (kind) {
        case ShellKind::Bash: return "bash";
        case ShellKind::Zsh: return "zsh";
        case ShellKind::Fish: return "fish";
        case ShellKind::Unsupported: break;
    }
    return "";
}

std::string shellIntegrationScriptName(ShellKind kind) {
    switch (kind) {
        case ShellKind::Bash: return "popterm-integration.bash";
        case ShellKind::Zsh: return "popterm-integration.zsh";
        case ShellKind::Fish: return "popterm-integration.fish";
        case ShellKind::Unsupported: break;
    }
    return {};
}

std::string_view shellIntegrationScript(ShellKind kind) {
    switch (kind) {
        case ShellKind::Bash:
            return generated::kShellIntegrationScriptBash;
        case ShellKind::Zsh:
            return generated::kShellIntegrationScriptZsh;
        case ShellKind::Fish:
            return generated::kShellIntegrationScriptFish;
        case ShellKind::Unsupported:
            break;
    }
    return {};
}

std::string shellIntegrationScriptPath(ShellKind kind,
                                       const ShellIntegrationEnv& env) {
    const std::string name = shellIntegrationScriptName(kind);
    if (name.empty()) return {};
    const std::string dir = poptermConfigDir(env);
    if (dir.empty()) return {};
    return (fs::path(dir) / "shell-integration" / name).string();
}

std::string shellIntegrationRcPath(ShellKind kind,
                                   const ShellIntegrationEnv& env) {
    std::string homeText;
    if (!env.home.empty()) homeText = absolutePath(env.home);
    const fs::path home(homeText);
    const bool hasHome = !homeText.empty();
    switch (kind) {
        case ShellKind::Bash: {
            if (!hasHome) return {};
            // popterm starts the shell as a login shell (-bash), so bash
            // reads the first existing login file and skips ~/.bashrc unless
            // that file sources it.
            for (const char* name :
                 {".bash_profile", ".bash_login", ".profile"}) {
                std::error_code ec;
                const fs::path candidate = home / name;
                if (fs::is_regular_file(candidate, ec)) {
                    return candidate.string();
                }
            }
            return (home / ".bash_profile").string();
        }
        case ShellKind::Zsh: {
            if (!env.zdotdir.empty()) {
                const fs::path zdot(env.zdotdir);
                if (!zdot.is_absolute()) return {};
                const std::string resolved = absolutePath(zdot);
                if (resolved.empty()) return {};
                return (fs::path(resolved) / ".zshrc").string();
            }
            if (!hasHome) return {};
            return (home / ".zshrc").string();
        }
        case ShellKind::Fish: {
            fs::path base;
            if (!env.xdgConfigHome.empty() &&
                fs::path(env.xdgConfigHome).is_absolute()) {
                const std::string xdg = absolutePath(env.xdgConfigHome);
                if (!xdg.empty()) base = xdg;
            } else if (hasHome) {
                base = home / ".config";
            }
            if (base.empty()) return {};
            return (base / "fish" / "config.fish").string();
        }
        case ShellKind::Unsupported:
            break;
    }
    return {};
}

std::string shellIntegrationQuote(ShellKind kind, std::string_view text) {
    std::string out;
    out.reserve(text.size() + 2);
    out.push_back('\'');
    if (kind == ShellKind::Fish) {
        // fish single quotes recognize \' and \\ only.
        for (const char c : text) {
            if (c == '\'' || c == '\\') out.push_back('\\');
            out.push_back(c);
        }
    } else {
        for (const char c : text) {
            if (c == '\'') {
                out += "'\\''";
            } else {
                out.push_back(c);
            }
        }
    }
    out.push_back('\'');
    return out;
}

std::string shellIntegrationSourceLine(ShellKind kind,
                                       std::string_view scriptPath) {
    if (kind == ShellKind::Unsupported || scriptPath.empty()) return {};
    return "source " + shellIntegrationQuote(kind, scriptPath);
}

ShellIntegrationState probeShellIntegration(const ShellIntegrationEnv& env) {
    ShellIntegrationState state;
    state.shell = env.shell.empty() ? "/bin/sh" : env.shell;
    state.shellName = baseName(state.shell);
    if (state.shellName.empty()) state.shellName = state.shell;

    const ShellKind kind = shellKindForProgram(state.shell);
    if (kind == ShellKind::Unsupported) {
        state.blocker = ShellIntegrationBlocker::UnsupportedShell;
        return state;
    }
    state.supported = true;

    state.rcPath = shellIntegrationRcPath(kind, env);
    state.scriptPath = shellIntegrationScriptPath(kind, env);
    if (state.rcPath.empty()) {
        state.blocker = rcPathBlocker(kind, env);
        return state;
    }
    if (state.scriptPath.empty()) {
        state.blocker = ShellIntegrationBlocker::MissingConfigDir;
        return state;
    }
    std::error_code ec;
    state.installed =
        fs::is_regular_file(state.scriptPath, ec) &&
        fileContainsLine(state.rcPath,
                         shellIntegrationSourceLine(kind, state.scriptPath));
    return state;
}

Result<ShellIntegrationInstallResult> installShellIntegration(
    const ShellIntegrationEnv& env) {
    const ShellIntegrationState state = probeShellIntegration(env);
    const ShellKind kind = shellKindForProgram(state.shell);
    if (state.blocker != ShellIntegrationBlocker::None) {
        return fail(blockerMessage(state));
    }
    if (kind == ShellKind::Unsupported) {
        return fail("unsupported shell: " + state.shellName);
    }
    if (state.rcPath.empty() || state.scriptPath.empty()) {
        return fail("cannot determine shell startup file for " +
                    state.shellName);
    }

    const std::string_view script = shellIntegrationScript(kind);
    if (script.empty()) {
        return fail("missing shell integration script for " +
                    std::string(shellKindName(kind)));
    }

    std::error_code ec;
    const fs::path scriptPath(state.scriptPath);
    if (scriptPath.has_parent_path()) {
        fs::create_directories(scriptPath.parent_path(), ec);
        if (ec) {
            return fail("cannot create " +
                        scriptPath.parent_path().string() + ": " +
                        errorText(ec));
        }
    }
    const std::string scriptTmp = state.scriptPath + ".tmp";
    {
        std::ofstream out(scriptTmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            return fail("cannot write " + scriptTmp + ": " +
                        std::strerror(errno));
        }
        out.write(script.data(), static_cast<std::streamsize>(script.size()));
        out.flush();
        if (!out) {
            const int code = errno;
            std::remove(scriptTmp.c_str());
            return fail("write failed: " + scriptTmp + ": " +
                        std::strerror(code));
        }
    }
    if (std::rename(scriptTmp.c_str(), state.scriptPath.c_str()) != 0) {
        const int code = errno;
        std::remove(scriptTmp.c_str());
        return fail("rename failed: " + state.scriptPath + ": " +
                    std::strerror(code));
    }

    const std::string line = shellIntegrationSourceLine(kind, state.scriptPath);
    if (!fileContainsLine(state.rcPath, line)) {
        std::string existing;
        {
            std::ifstream in(state.rcPath, std::ios::binary);
            if (in) {
                existing.assign(std::istreambuf_iterator<char>(in),
                                std::istreambuf_iterator<char>());
            }
        }
        const fs::path rcPath(state.rcPath);
        if (rcPath.has_parent_path()) {
            fs::create_directories(rcPath.parent_path(), ec);
            if (ec) {
                return fail("cannot create " + rcPath.parent_path().string() +
                            ": " + errorText(ec));
            }
        }
        std::ofstream out(state.rcPath, std::ios::binary | std::ios::app);
        if (!out) {
            return fail("cannot write " + state.rcPath + ": " +
                        std::strerror(errno));
        }
        if (!existing.empty() && existing.back() != '\n') out << '\n';
        out << "# popterm shell integration (managed by popterm)\n";
        out << line << "\n";
        out.flush();
        if (!out) {
            return fail("write failed: " + state.rcPath + ": " +
                        std::strerror(errno));
        }
    }

    return ShellIntegrationInstallResult{state.rcPath, state.scriptPath};
}

}  // namespace pt
