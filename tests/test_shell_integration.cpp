// Shell integration installer: shell detection, startup-file selection, quote
// rules and idempotent script + rc installation.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#include "app/ShellIntegration.h"

using namespace pt;

namespace {

int gFailures = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, \
                         __LINE__, #cond);                              \
            ++gFailures;                                                \
        }                                                               \
    } while (0)

namespace fs = std::filesystem;

struct TempDir {
    std::string path;

    TempDir() {
        char tmpl[] = "/tmp/popterm-shell-integration-XXXXXX";
        if (char* dir = ::mkdtemp(tmpl)) path = dir;
    }
    ~TempDir() {
        if (!path.empty()) {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

struct CurrentPathGuard {
    fs::path old;

    explicit CurrentPathGuard(const fs::path& next) {
        std::error_code ec;
        old = fs::current_path(ec);
        fs::current_path(next, ec);
    }
    ~CurrentPathGuard() {
        std::error_code ec;
        if (!old.empty()) fs::current_path(old, ec);
    }
    CurrentPathGuard(const CurrentPathGuard&) = delete;
    CurrentPathGuard& operator=(const CurrentPathGuard&) = delete;
};

std::string readAll(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    return std::string((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
}

void writeAll(const fs::path& path, std::string_view text) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

bool contains(std::string_view text, std::string_view needle) {
    return text.find(needle) != std::string_view::npos;
}

fs::path configDirectory(const fs::path& home, const fs::path& xdg = {}) {
#if defined(__APPLE__)
    (void)xdg;
    return home / "Library" / "Application Support" / "popterm";
#else
    return (xdg.empty() ? home / ".config" : xdg) / "popterm";
#endif
}

ShellIntegrationEnv baseEnv(const TempDir& root, std::string shell) {
    ShellIntegrationEnv env;
    env.shell = std::move(shell);
    env.home = (fs::path(root.path) / "home").string();
    env.configPath = (fs::path(root.path) / "config" / "config.toml").string();
    fs::create_directories(env.home);
    return env;
}

void testShellKinds() {
    CHECK(shellKindForProgram("/bin/bash") == ShellKind::Bash);
    CHECK(shellKindForProgram("bash") == ShellKind::Bash);
    CHECK(shellKindForProgram("-bash") == ShellKind::Bash);
    CHECK(shellKindForProgram("/usr/bin/zsh") == ShellKind::Zsh);
    CHECK(shellKindForProgram("/opt/homebrew/bin/fish") == ShellKind::Fish);
    CHECK(shellKindForProgram("/bin/sh") == ShellKind::Unsupported);
    CHECK(shellKindForProgram("/usr/bin/dash") == ShellKind::Unsupported);
    CHECK(shellKindForProgram("/bin/ksh") == ShellKind::Unsupported);
    CHECK(shellKindForProgram("") == ShellKind::Unsupported);

    CHECK(std::string_view(shellKindName(ShellKind::Bash)) == "bash");
    CHECK(std::string_view(shellKindName(ShellKind::Zsh)) == "zsh");
    CHECK(std::string_view(shellKindName(ShellKind::Fish)) == "fish");
    CHECK(std::string_view(shellKindName(ShellKind::Unsupported)).empty());

    CHECK(resolveShellProgram("/bin/zsh", "/bin/bash") == "/bin/zsh");
    CHECK(resolveShellProgram("", "/bin/bash") == "/bin/bash");
    CHECK(resolveShellProgram("", "") == "/bin/sh");
    {
        ShellIntegrationEnv empty;
        const ShellIntegrationState state = probeShellIntegration(empty);
        CHECK(!state.supported);
        CHECK(state.blocker == ShellIntegrationBlocker::UnsupportedShell);
        CHECK(state.shell == "/bin/sh");
        CHECK(state.shellName == "sh");
        CHECK(state.error.empty());
    }

    CHECK(shellIntegrationScriptName(ShellKind::Bash) ==
          "popterm-integration.bash");
    CHECK(shellIntegrationScriptName(ShellKind::Zsh) ==
          "popterm-integration.zsh");
    CHECK(shellIntegrationScriptName(ShellKind::Fish) ==
          "popterm-integration.fish");
    CHECK(shellIntegrationScriptName(ShellKind::Unsupported).empty());

    for (const ShellKind kind :
         {ShellKind::Bash, ShellKind::Zsh, ShellKind::Fish}) {
        const std::string_view script = shellIntegrationScript(kind);
        CHECK(!script.empty());
        CHECK(contains(script, "POPTERM_SHELL_INTEGRATED"));
        CHECK(contains(script, "133;"));
        CHECK(contains(script, "TERM"));
    }
    CHECK(contains(shellIntegrationScript(ShellKind::Fish), "fish_preexec"));
    CHECK(contains(shellIntegrationScript(ShellKind::Fish), "fish_postexec"));
    CHECK(contains(shellIntegrationScript(ShellKind::Fish), "fish_prompt"));
    CHECK(shellIntegrationScript(ShellKind::Unsupported).empty());
}

void testRcPathSelection() {
    TempDir root;
    CHECK(!root.path.empty());
    if (root.path.empty()) return;
    ShellIntegrationEnv env = baseEnv(root, "/bin/bash");
    const fs::path home(env.home);

    // No login file yet: create ~/.bash_profile.
    CHECK(fs::path(shellIntegrationRcPath(ShellKind::Bash, env)) ==
          home / ".bash_profile");

    // popterm launches bash as a login shell, so the first existing login
    // file wins, in bash's own order.
    writeAll(home / ".profile", "# profile\n");
    CHECK(fs::path(shellIntegrationRcPath(ShellKind::Bash, env)) ==
          home / ".profile");
    writeAll(home / ".bash_login", "# bash_login\n");
    CHECK(fs::path(shellIntegrationRcPath(ShellKind::Bash, env)) ==
          home / ".bash_login");
    writeAll(home / ".bash_profile", "# bash_profile\n");
    CHECK(fs::path(shellIntegrationRcPath(ShellKind::Bash, env)) ==
          home / ".bash_profile");

    // zsh honours an absolute ZDOTDIR; relative ZDOTDIR depends on the shell's
    // cwd, so the installer refuses to guess and leaves it unavailable.
    CHECK(fs::path(shellIntegrationRcPath(ShellKind::Zsh, env)) ==
          home / ".zshrc");
    env.zdotdir = "/zdot";
    CHECK(fs::path(shellIntegrationRcPath(ShellKind::Zsh, env)) ==
          fs::path("/zdot") / ".zshrc");
    env.zdotdir = "rel-zdot";
    CHECK(shellIntegrationRcPath(ShellKind::Zsh, env).empty());

    // fish uses an absolute XDG_CONFIG_HOME, falling back to ~/.config; a
    // relative XDG_CONFIG_HOME is ignored like the XDG spec says.
    env.zdotdir.clear();
    CHECK(fs::path(shellIntegrationRcPath(ShellKind::Fish, env)) ==
          home / ".config" / "fish" / "config.fish");
    env.xdgConfigHome = "/xdg";
    CHECK(fs::path(shellIntegrationRcPath(ShellKind::Fish, env)) ==
          fs::path("/xdg") / "fish" / "config.fish");
    env.xdgConfigHome = "rel-xdg";
    CHECK(fs::path(shellIntegrationRcPath(ShellKind::Fish, env)) ==
          home / ".config" / "fish" / "config.fish");

    CHECK(shellIntegrationRcPath(ShellKind::Unsupported, env).empty());
    ShellIntegrationEnv noHome = env;
    noHome.home.clear();
    noHome.xdgConfigHome.clear();
    CHECK(shellIntegrationRcPath(ShellKind::Bash, noHome).empty());
    CHECK(shellIntegrationRcPath(ShellKind::Zsh, noHome).empty());
    CHECK(shellIntegrationRcPath(ShellKind::Fish, noHome).empty());
    noHome.zdotdir = "/zdot-only";
    CHECK(fs::path(shellIntegrationRcPath(ShellKind::Zsh, noHome)) ==
          fs::path("/zdot-only") / ".zshrc");
    noHome.xdgConfigHome = "/xdg-only";
    CHECK(fs::path(shellIntegrationRcPath(ShellKind::Fish, noHome)) ==
          fs::path("/xdg-only") / "fish" / "config.fish");
}

void testScriptPathAndQuoting() {
    TempDir root;
    CHECK(!root.path.empty());
    if (root.path.empty()) return;
    ShellIntegrationEnv env = baseEnv(root, "/usr/bin/zsh");
    const fs::path home(env.home);
    env.configPath = (fs::path(root.path) / "cfg dir" / "config.toml").string();
    const fs::path expected =
        configDirectory(home) / "shell-integration" /
        "popterm-integration.zsh";
    const std::string scriptPath =
        shellIntegrationScriptPath(ShellKind::Zsh, env);
    CHECK(fs::path(scriptPath) == expected);
    CHECK(fs::path(scriptPath).is_absolute());

    const std::string spaced = "/tmp/a b/it's/popterm-integration.zsh";
    CHECK(shellIntegrationQuote(ShellKind::Zsh, spaced) ==
          "'/tmp/a b/it'\\''s/popterm-integration.zsh'");
    CHECK(shellIntegrationSourceLine(ShellKind::Zsh, spaced) ==
          "source '/tmp/a b/it'\\''s/popterm-integration.zsh'");

    const std::string fishPath = "/tmp/a b/it's\\x";
    CHECK(shellIntegrationQuote(ShellKind::Fish, fishPath) ==
          "'/tmp/a b/it\\'s\\\\x'");
    CHECK(shellIntegrationSourceLine(ShellKind::Fish, fishPath) ==
          "source '/tmp/a b/it\\'s\\\\x'");
    CHECK(shellIntegrationSourceLine(ShellKind::Unsupported, spaced).empty());
    CHECK(shellIntegrationSourceLine(ShellKind::Bash, "").empty());

    // With no HOME/XDG_CONFIG_HOME and no config path there is no place for
    // the managed script.
    ShellIntegrationEnv bare;
    bare.shell = "/usr/bin/zsh";
    bare.zdotdir = "/zd";
    CHECK(shellIntegrationScriptPath(ShellKind::Zsh, bare).empty());
}

void testRelativeConfigAndZdotdirFallback() {
    TempDir root;
    CHECK(!root.path.empty());
    if (root.path.empty()) return;
    const fs::path rootPath(root.path);

    // A relative --config / POPTERM_CONFIG must not make the source line
    // relative or write beside the config file when HOME names the config dir.
    {
        ShellIntegrationEnv env = baseEnv(root, "/usr/bin/zsh");
        const fs::path home(env.home);
        env.configPath = "examples/config.toml";
        CurrentPathGuard cwd(rootPath);
        const std::string scriptPath =
            shellIntegrationScriptPath(ShellKind::Zsh, env);
        CHECK(fs::path(scriptPath).is_absolute());
        CHECK(fs::path(scriptPath) ==
              configDirectory(home) / "shell-integration" /
                  "popterm-integration.zsh");
        writeAll(home / ".zshrc", "alias ll='ls -l'\n");
        const ShellIntegrationState state = probeShellIntegration(env);
        CHECK(state.supported);
        CHECK(state.blocker == ShellIntegrationBlocker::None);
        CHECK(!state.installed);
        auto installed = installShellIntegration(env);
        CHECK(installed.has_value());
        if (installed) {
            const std::string rcText = readAll(home / ".zshrc");
            CHECK(contains(rcText, "source '/"));
            CHECK(!fs::exists(rootPath / "examples"));
        }
    }

    // No HOME/XDG_CONFIG_HOME: an absolute ZDOTDIR still resolves the startup
    // file, and the loaded config file's absolute directory hosts the script.
    {
        ShellIntegrationEnv env;
        env.shell = "/usr/bin/zsh";
        env.zdotdir = (rootPath / "zd").string();
        env.configPath = "cfg/config.toml";
        CurrentPathGuard cwd(rootPath);
        const ShellIntegrationState state = probeShellIntegration(env);
        CHECK(state.supported);
        CHECK(state.blocker == ShellIntegrationBlocker::None);
        CHECK(fs::path(state.rcPath) == rootPath / "zd" / ".zshrc");
        CHECK(fs::path(state.scriptPath) ==
              rootPath / "cfg" / "shell-integration" /
                  "popterm-integration.zsh");
        CHECK(fs::path(state.scriptPath).is_absolute());
        CHECK(!state.installed);
        auto installed = installShellIntegration(env);
        CHECK(installed.has_value());
        if (installed) {
            CHECK(fs::exists(installed->scriptPath));
            const std::string rcText = readAll(state.rcPath);
            CHECK(contains(rcText, "source '/"));
            CHECK(probeShellIntegration(env).installed);
        }
    }
}

void testInstallZshIdempotent() {
    TempDir root;
    CHECK(!root.path.empty());
    if (root.path.empty()) return;
    ShellIntegrationEnv env = baseEnv(root, "/usr/bin/zsh");
    const fs::path home(env.home);
    const fs::path rc = home / ".zshrc";
    writeAll(rc, "alias ll='ls -l'");

    const ShellIntegrationState before = probeShellIntegration(env);
    CHECK(before.supported);
    CHECK(before.blocker == ShellIntegrationBlocker::None);
    CHECK(!before.installed);
    CHECK(before.shell == "/usr/bin/zsh");
    CHECK(before.shellName == "zsh");
    CHECK(fs::path(before.rcPath) == rc);
    CHECK(fs::path(before.scriptPath) ==
          configDirectory(home) / "shell-integration" /
              "popterm-integration.zsh");
    CHECK(before.error.empty());

    auto installed = installShellIntegration(env);
    CHECK(installed.has_value());
    if (!installed) return;
    CHECK(fs::path(installed->rcPath) == rc);
    CHECK(fs::path(installed->scriptPath) == fs::path(before.scriptPath));

    const std::string script = readAll(installed->scriptPath);
    CHECK(script == shellIntegrationScript(ShellKind::Zsh));
    const std::string expectedLine =
        shellIntegrationSourceLine(ShellKind::Zsh, installed->scriptPath);
    const std::string rcText = readAll(rc);
    CHECK(contains(rcText, "alias ll='ls -l'\n"));
    CHECK(contains(rcText, "# popterm shell integration (managed by popterm)\n"));
    CHECK(contains(rcText, expectedLine + "\n"));

    const ShellIntegrationState after = probeShellIntegration(env);
    CHECK(after.supported);
    CHECK(after.installed);
    CHECK(after.error.empty());

    // The rc line alone is not installed state when the managed script is gone.
    {
        const std::string saved = readAll(installed->scriptPath);
        std::remove(installed->scriptPath.c_str());
        CHECK(!probeShellIntegration(env).installed);
        CHECK(installShellIntegration(env).has_value());
        CHECK(readAll(installed->scriptPath) == saved);
        CHECK(probeShellIntegration(env).installed);
    }

    // A second install is idempotent for the rc file but refreshes the script.
    writeAll(installed->scriptPath, "stale");
    const std::string firstRc = readAll(rc);
    auto again = installShellIntegration(env);
    CHECK(again.has_value());
    CHECK(readAll(rc) == firstRc);
    CHECK(readAll(installed->scriptPath) ==
          shellIntegrationScript(ShellKind::Zsh));

    // A commented-out source line does not count as installed.
    TempDir other;
    CHECK(!other.path.empty());
    if (!other.path.empty()) {
        ShellIntegrationEnv env2 = baseEnv(other, "/usr/bin/zsh");
        const fs::path rc2 = fs::path(env2.home) / ".zshrc";
        const std::string script2 =
            shellIntegrationScriptPath(ShellKind::Zsh, env2);
        const std::string line2 =
            shellIntegrationSourceLine(ShellKind::Zsh, script2);
        writeAll(rc2, "# " + line2 + "\n");
        CHECK(!probeShellIntegration(env2).installed);
        CHECK(installShellIntegration(env2).has_value());
        CHECK(probeShellIntegration(env2).installed);
        CHECK(contains(readAll(rc2), "\n# popterm shell integration"));
    }
}

void testBashLoginFiles() {
    TempDir root;
    CHECK(!root.path.empty());
    if (root.path.empty()) return;
    ShellIntegrationEnv env = baseEnv(root, "/bin/bash");
    const fs::path home(env.home);
    const fs::path bashrc = home / ".bashrc";
    const fs::path profile = home / ".bash_profile";
    writeAll(profile, "export PATH=\"$HOME/bin:$PATH\"\n");

    CHECK(fs::path(shellIntegrationRcPath(ShellKind::Bash, env)) == profile);
    auto installed = installShellIntegration(env);
    CHECK(installed.has_value());
    if (!installed) return;
    CHECK(fs::path(installed->rcPath) == profile);
    CHECK(!fs::exists(bashrc));
    const std::string rcText = readAll(profile);
    CHECK(contains(rcText, "export PATH=\"$HOME/bin:$PATH\"\n"));
    CHECK(contains(rcText, shellIntegrationSourceLine(
                               ShellKind::Bash, installed->scriptPath)));
    CHECK(contains(readAll(installed->scriptPath),
                   shellIntegrationScript(ShellKind::Bash)));
}

void testFishInstall() {
    TempDir root;
    CHECK(!root.path.empty());
    if (root.path.empty()) return;
    ShellIntegrationEnv env = baseEnv(root, "/usr/bin/fish");
    // Spaces in HOME exercise the fish quote in the startup line.
    env.home = (fs::path(root.path) / "home dir").string();
    fs::create_directories(env.home);
    const fs::path home(env.home);

    const fs::path rc =
        home / ".config" / "fish" / "config.fish";
    CHECK(fs::path(shellIntegrationRcPath(ShellKind::Fish, env)) == rc);
    CHECK(!probeShellIntegration(env).installed);
    auto installed = installShellIntegration(env);
    CHECK(installed.has_value());
    if (!installed) return;
    CHECK(fs::path(installed->rcPath) == rc);
    CHECK(fs::exists(installed->scriptPath));
    const std::string rcText = readAll(rc);
    const std::string expectedLine =
        shellIntegrationSourceLine(ShellKind::Fish, installed->scriptPath);
    CHECK(contains(rcText, expectedLine + "\n"));
    CHECK(contains(installed->scriptPath, "home dir/"));
    CHECK(probeShellIntegration(env).installed);
    CHECK(readAll(installed->scriptPath) ==
          shellIntegrationScript(ShellKind::Fish));
}

void testUnsupportedAndFailures() {
    TempDir root;
    CHECK(!root.path.empty());
    if (root.path.empty()) return;
    ShellIntegrationEnv sh = baseEnv(root, "/bin/sh");
    const ShellIntegrationState state = probeShellIntegration(sh);
    CHECK(!state.supported);
    CHECK(state.blocker == ShellIntegrationBlocker::UnsupportedShell);
    CHECK(!state.installed);
    CHECK(state.shellName == "sh");
    CHECK(state.rcPath.empty());
    CHECK(state.error.empty());
    auto rejected = installShellIntegration(sh);
    CHECK(!rejected.has_value());
    if (!rejected) CHECK(contains(rejected.error().message, "unsupported"));

    // Supported shell type with no HOME: distinct unavailable state, not an
    // unsupported shell and not an install failure.
    ShellIntegrationEnv noHome = baseEnv(root, "/usr/bin/zsh");
    noHome.home.clear();
    const ShellIntegrationState missing = probeShellIntegration(noHome);
    CHECK(missing.supported);
    CHECK(missing.blocker == ShellIntegrationBlocker::MissingHome);
    CHECK(missing.rcPath.empty());
    CHECK(missing.error.empty());
    auto noHomeInstall = installShellIntegration(noHome);
    CHECK(!noHomeInstall.has_value());
    if (!noHomeInstall) {
        CHECK(contains(noHomeInstall.error().message, "HOME"));
    }

    // Relative ZDOTDIR cannot be resolved without knowing the shell's cwd.
    ShellIntegrationEnv relZdot = baseEnv(root, "/usr/bin/zsh");
    relZdot.zdotdir = "rel-zdot";
    const ShellIntegrationState relState = probeShellIntegration(relZdot);
    CHECK(relState.supported);
    CHECK(relState.blocker == ShellIntegrationBlocker::RelativeZdotdir);
    CHECK(relState.rcPath.empty());
    CHECK(relState.error.empty());
    auto relInstall = installShellIntegration(relZdot);
    CHECK(!relInstall.has_value());
    if (!relInstall) {
        CHECK(contains(relInstall.error().message, "ZDOTDIR"));
    }

    // No config directory, even with an absolute ZDOTDIR.
    ShellIntegrationEnv noConfigDir;
    noConfigDir.shell = "/usr/bin/zsh";
    noConfigDir.zdotdir = (fs::path(root.path) / "zd").string();
    const ShellIntegrationState noDirState =
        probeShellIntegration(noConfigDir);
    CHECK(noDirState.supported);
    CHECK(noDirState.blocker == ShellIntegrationBlocker::MissingConfigDir);
    CHECK(!noDirState.rcPath.empty());
    CHECK(noDirState.scriptPath.empty());
    CHECK(noDirState.error.empty());
    CHECK(!installShellIntegration(noConfigDir).has_value());

    // A regular file where a directory must be created fails cleanly.
    ShellIntegrationEnv blocked = baseEnv(root, "/usr/bin/zsh");
    const fs::path blocker = fs::path(root.path) / "not-a-dir";
    writeAll(blocker, "x");
    blocked.home = blocker.string();
    auto failed = installShellIntegration(blocked);
    CHECK(!failed.has_value());
    if (!failed) CHECK(!failed.error().message.empty());
}

}  // namespace

int main() {
    testShellKinds();
    testRcPathSelection();
    testScriptPathAndQuoting();
    testRelativeConfigAndZdotdirFallback();
    testInstallZshIdempotent();
    testBashLoginFiles();
    testFishInstall();
    testUnsupportedAndFailures();
    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return 1;
    }
    std::printf("all tests passed\n");
    return 0;
}
