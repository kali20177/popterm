#include "app/Config.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#if defined(__unix__) || defined(__APPLE__)
#include <pwd.h>
#endif

#include "app/ConfigSchema.h"
#include "core/Log.h"
#include "core/ThemeIO.h"
#include "core/Toml.h"

namespace pt {
namespace {

// Expands "~" and "~user" in a theme path. Relative paths are left alone; the
// caller resolves them against the config file's directory.
std::string expandHomePath(const std::string& path) {
    if (path.empty() || path.front() != '~') return path;
#if defined(__unix__) || defined(__APPLE__)
    if (path.size() == 1 || path[1] == '/') {
        if (const char* home = std::getenv("HOME")) {
            if (*home != '\0') return std::string(home) + path.substr(1);
        }
        return path;
    }
    const size_t slash = path.find('/');
    const std::string user =
        path.substr(1, slash == std::string::npos ? std::string::npos
                                                  : slash - 1);
    if (!user.empty()) {
        if (const passwd* pw = getpwnam(user.c_str())) {
            if (pw->pw_dir && *pw->pw_dir) {
                return std::string(pw->pw_dir) +
                       (slash == std::string::npos ? "" : path.substr(slash));
            }
        }
    }
#endif
    return path;
}

// Atomic byte-for-byte write (tmp + rename). Used for the pre-migration
// backup: an existing .bak is replaced, and a failed write never leaves a
// truncated backup behind.
bool writeFileBytes(const std::string& path, const std::string& bytes,
                    std::string* error) {
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            if (error) *error = "cannot write " + tmp;
            return false;
        }
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        out.flush();
        if (!out) {
            if (error) *error = "write failed: " + tmp;
            std::remove(tmp.c_str());
            return false;
        }
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        if (error) {
            *error = std::string("rename failed: ") + std::strerror(errno);
        }
        std::remove(tmp.c_str());
        return false;
    }
    return true;
}

// A deprecated key: `since` is the config version that deprecated it. Zero
// means the key is current. `message` is optional extra context appended to
// the standard warning.
struct DeprecationInfo {
    bool deprecated = false;
    int since = 0;
    std::string_view message;
};

DeprecationInfo deprecationFor(const ConfigKey& key,
                               std::span<const ConfigDeprecation> extra) {
    if (key.deprecatedSince > 0) {
        return {true, key.deprecatedSince,
                key.deprecatedMessage
                    ? std::string_view(key.deprecatedMessage)
                    : std::string_view()};
    }
    const std::string_view section(key.section);
    const std::string_view name(key.key);
    for (const ConfigDeprecation& entry : extra) {
        if (entry.section == section && entry.key == name) {
            return {true, entry.since, entry.message};
        }
    }
    return {};
}

void replaceAll(std::string* text, std::string_view needle,
                const std::string& value) {
    if (needle.empty()) return;
    std::size_t pos = 0;
    while ((pos = text->find(needle, pos)) != std::string::npos) {
        text->replace(pos, needle.size(), value);
        pos += value.size();
    }
}

std::string deprecationText(const ConfigKey& key,
                            const DeprecationInfo& info) {
    const std::string name = configKeyName(key);
    // Always name the key and say "deprecated": a custom message is extra
    // context, not a replacement for the standard sentence.
    std::string text = name + " is deprecated since config version " +
                       std::to_string(info.since);
    if (!info.message.empty()) {
        std::string detail(info.message);
        replaceAll(&detail, "{name}", name);
        replaceAll(&detail, "{since}", std::to_string(info.since));
        text += ": ";
        text += detail;
    }
    return text;
}

}  // namespace

std::string Config::defaultPath() {
    if (const char* overridePath = std::getenv("POPTERM_CONFIG")) {
        if (*overridePath != '\0') return overridePath;
    }

#ifdef __APPLE__
    if (const char* home = std::getenv("HOME")) {
        if (*home != '\0') {
            return std::string(home) +
                   "/Library/Application Support/popterm/config.toml";
        }
    }
    return "/tmp/popterm/config.toml";
#else
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME")) {
        if (*xdg != '\0') return std::string(xdg) + "/popterm/config.toml";
    }
    if (const char* home = std::getenv("HOME")) {
        if (*home != '\0') {
            return std::string(home) + "/.config/popterm/config.toml";
        }
    }
    return "/tmp/popterm/config.toml";
#endif
}

std::string resolveConfigRelativePath(const std::string& path,
                                      const std::string& configPath) {
    std::string resolved = expandHomePath(path);
    if (!resolved.empty() && resolved.front() != '/' &&
        resolved.front() != '~' && !configPath.empty()) {
        resolved =
            (std::filesystem::path(configPath).parent_path() / resolved)
                .string();
    }
    return resolved;
}

namespace {

// One step per version bump. A step may rename or deprecate a key but must
// never give an existing key a new meaning: that is what keeps old files
// interpretable. Steps must be idempotent, because a migration can run again
// before the file has been rewritten with the new version.
void migrateStep(Config& cfg, int fromVersion) {
    (void)cfg;
    switch (fromVersion) {
        case 0:
            // v0 -> v1: files written before versioning become v1. No key was
            // renamed or deprecated, so every value keeps its meaning. Future
            // renames add `case 1:` here and keep the old spelling loadable,
            // marked deprecated in the schema table.
            break;
        default:
            break;
    }
}

}  // namespace

Result<Config> migrateConfig(Config cfg, int from, int to) {
    // Clamp defensively: Config::load only ever asks for
    // (fileVersion, kConfigVersion), but a hand-built Config or a caller can
    // pass anything. Out-of-range bounds are not a reason to refuse a load.
    if (from < 0) from = 0;
    if (from > kConfigVersion) from = kConfigVersion;
    if (to < 0) to = 0;
    if (to > kConfigVersion) to = kConfigVersion;
    if (from > to) {
        return fail("cannot migrate config from version " +
                    std::to_string(from) + " to " + std::to_string(to) +
                    ": downgrade is not supported");
    }
    for (int version = from; version < to; ++version) {
        migrateStep(cfg, version);
    }
    if (to > from) cfg.configVersion = to;
    return cfg;
}

namespace {

Result<ConfigLoadResult> loadConfigImpl(
    const std::string& path,
    std::span<const ConfigDeprecation> extraDeprecated, bool persistMigration) {
    Config cfg;
    cfg.theme = makeDefaultTheme();
    cfg.path = path;
    std::string warnings;

    logInfo("config: path {}", path.empty() ? "(none)" : path.c_str());

    if (path.empty()) return ConfigLoadResult{std::move(cfg), {}};

    // A missing file is the first-run case, not an error. Only a path that
    // exists but cannot be read (a directory, permission denied) is reported:
    // the caller still starts with defaults, it just gets a message to log.
    std::error_code statusError;
    const std::filesystem::file_status status =
        std::filesystem::status(path, statusError);
    if (statusError == std::errc::no_such_file_or_directory ||
        !std::filesystem::exists(status)) {
        logInfo("config: {} not found, using defaults", path.c_str());
        return ConfigLoadResult{std::move(cfg), {}};
    }
    if (statusError) {
        return fail("cannot read " + path + ": " + statusError.message(),
                    statusError.value());
    }
    if (std::filesystem::is_directory(status)) {
        return fail("cannot read " + path + ": is a directory", EISDIR);
    }

    std::ifstream file(path, std::ios::binary);
    if (!file) {
        const int code = errno;
        return fail("cannot read " + path + ": " + std::strerror(code), code);
    }

    std::string content((std::istreambuf_iterator<char>(file)),
                        std::istreambuf_iterator<char>());
    if (file.bad()) {
        return fail("cannot read " + path + ": read failed");
    }
    // Keep the bytes exactly as read (BOM included): the pre-migration backup
    // must be byte-identical to the original file.
    const std::string original = content;
    if (content.size() >= 3 && content.compare(0, 3, "\xEF\xBB\xBF") == 0) {
        content.erase(0, 3);  // UTF-8 BOM
    }

    const std::vector<toml::LogicalLine> lines = toml::logicalLines(content);

    // Theme base first: [theme] name/file are applied before the line-by-line
    // pass, so explicit colours and [colors.*] blocks override them no matter
    // where they appear in the file. This is what makes a pasted Alacritty
    // colour block win over the selected preset.
    bool themeFromFile = false;
    {
        const ConfigKey* nameKey = findConfigKey("theme", "name");
        const ConfigKey* fileKey = findConfigKey("theme", "file");
        std::string nameSetting;
        std::string fileSetting;
        std::string scanSection;
        for (const toml::LogicalLine& logical : lines) {
            const std::string line =
                toml::trim(toml::stripComment(logical.text));
            if (line.empty()) continue;
            std::string header;
            if (toml::parseSectionHeader(line, &header)) {
                scanSection = std::move(header);
                continue;
            }
            if (line.front() == '[') continue;  // main pass reports this
            if (scanSection != "theme") continue;
            std::string key;
            std::string raw;
            if (!toml::splitKeyValue(line, &key, &raw)) continue;
            std::string value;
            if (nameKey && key == nameKey->key &&
                toml::parseQuoted(raw, &value)) {
                nameSetting = std::move(value);
            } else if (fileKey && key == fileKey->key &&
                       toml::parseQuoted(raw, &value)) {
                fileSetting = std::move(value);
            }
        }

        // Documented precedence: preset name, then an external theme file,
        // then explicit [theme]/[colors.*] values (applied by the main pass).
        if (!nameSetting.empty()) {
            const int index = findThemePreset(nameSetting);
            if (index >= 0) {
                applyThemePreset(index, &cfg.theme);
                cfg.themeName = themePresetSlug(index);
            }
            // Unknown names are warned about by the main pass; the default
            // theme stays and no unknown slug is stored.
        }

        if (!fileSetting.empty()) {
            const std::string resolved =
                resolveConfigRelativePath(fileSetting, path);
            if (auto scheme = loadThemeFile(resolved); scheme) {
                cfg.theme = scheme->theme;
                cfg.themeFile = fileSetting;
                cfg.themeName.clear();
                themeFromFile = true;
                if (scheme->name.empty()) {
                    logInfo("config: theme loaded from {}", resolved.c_str());
                } else {
                    logInfo("config: theme '{}' loaded from {}",
                            scheme->name.c_str(), resolved.c_str());
                }
            } else {
                // Leave themeFile empty: a file that did not load must never be
                // presented as the active theme.
                logWarn("config: theme file {}: {}", resolved.c_str(),
                        scheme.error().message.c_str());
            }
        }
    }

    // Per-key error handling: collect the problems in `warnings` and keep
    // every valid entry. A bad value is never applied partially.
    auto report = [&](int lineNo, const std::string& msg) {
        if (!warnings.empty()) warnings += "; ";
        warnings += "line " + std::to_string(lineNo) + ": " + msg;
    };

    const ConfigKey* versionKey = findConfigKey("app", "config_version");
    // Presence, a successfully parsed value and an unusable value are tracked
    // separately: a malformed config_version must not be mistaken for a
    // pre-versioning file (that would overwrite a good .bak).
    bool versionSeen = false;
    bool versionInvalid = false;
    int versionLine = 0;
    // One warning per deprecated key per load, not one per line: a file that
    // repeats a key (the last one wins) must not spam the log.
    std::vector<char> warnedDeprecated(configKeys().size(), 0);
    bool themeAliasWarned = false;

    std::string section;
    for (const toml::LogicalLine& logical : lines) {
        const std::string text = toml::trim(toml::stripComment(logical.text));
        if (text.empty()) continue;

        if (text.front() == '[') {
            if (text.size() < 2 || text.back() != ']') {
                report(logical.number, "unterminated section header");
                section.clear();
                continue;
            }
            section =
                toml::trim(std::string_view(text).substr(1, text.size() - 2));
            continue;
        }

        const size_t eq = toml::findEquals(text);
        if (eq == std::string::npos) {
            // A bare `config_version` line is still a present-but-invalid
            // version, not a pre-versioning file.
            const bool bareVersion =
                section == "app" && toml::trim(text) == "config_version";
            if (bareVersion) {
                versionLine = logical.number;
                versionSeen = false;
                versionInvalid = true;
            }
            report(logical.number, bareVersion
                                       ? "expected 'key = value' for "
                                         "config_version"
                                       : "expected 'key = value'");
            continue;
        }

        const std::string key = toml::trim(std::string_view(text).substr(0, eq));
        const std::string value =
            toml::trim(std::string_view(text).substr(eq + 1));
        if (key.empty()) {
            report(logical.number, "empty key");
            continue;
        }

        const ConfigKey* descriptor = findConfigKey(section, key);
        const bool isVersionKey = descriptor == versionKey;
        if (isVersionKey) versionLine = logical.number;

        if (value.empty()) {
            if (isVersionKey) {
                versionSeen = false;
                versionInvalid = true;
            }
            report(logical.number, "missing value for '" + key + "'");
            continue;
        }

        if (!descriptor) continue;  // unknown sections/keys are ignored

        // A deprecated spelling still loads; it is only called out once.
        const DeprecationInfo deprecation =
            deprecationFor(*descriptor, extraDeprecated);
        if (deprecation.deprecated) {
            const std::size_t index = configKeyIndex(*descriptor);
            if (index < warnedDeprecated.size() && !warnedDeprecated[index]) {
                warnedDeprecated[index] = 1;
                report(logical.number,
                       deprecationText(*descriptor, deprecation));
            }
        }

        std::string keyError;
        if (!applyConfigValue(cfg, *descriptor, value, themeFromFile,
                              &keyError)) {
            report(logical.number, keyError);
            // The last occurrence decides: an unusable value means the file's
            // version is unknown, not that the file predates versioning.
            if (isVersionKey) {
                versionSeen = false;
                versionInvalid = true;
            }
            continue;
        }
        // An alias resolves to the target preset, so cfg.themeName already
        // holds the canonical slug (applyThemeName writes themePresetSlug).
        // A deprecated alias also gets one warning per load, telling the user
        // which slug a later diff will write.
        if (!themeFromFile && descriptor->special == ConfigSpecial::ThemeName &&
            !themeAliasWarned) {
            std::string themeName;
            bool wasAlias = false;
            bool deprecated = false;
            if (toml::parseQuoted(value, &themeName)) {
                const std::string canonical = canonicalThemePresetSlug(
                    themeName, &wasAlias, &deprecated);
                if (wasAlias && deprecated && !canonical.empty()) {
                    themeAliasWarned = true;
                    report(logical.number,
                           "theme.name '" + themeName +
                               "' is a deprecated alias for '" + canonical +
                               "'");
                }
            }
        }
        if (isVersionKey) {
            versionSeen = true;
            versionInvalid = false;
        }
    }

    // Schema version. A file written before versioning has no key: treat it as
    // v0 so the same migrate-and-backup path covers it. A present-but-invalid
    // value keeps its parse warning and is treated as the current version: it
    // is a typo, not an old file, so it must not trigger the legacy backup
    // (which would replace a good .bak). A file from a newer build is never
    // migrated downward or rewritten: it loads best-effort with a warning.
    const int fileVersion = versionInvalid
                                ? kConfigVersion
                                : (versionSeen ? cfg.configVersion : 0);
    if (versionInvalid) {
        // Do not expose a value left by an earlier, valid occurrence: the
        // effective (last) config_version is unusable, so the loaded Config
        // carries the current version and the warning is the only complaint.
        cfg.configVersion = kConfigVersion;
    }
    if (fileVersion > kConfigVersion) {
        report(versionLine,
               "config_version " + std::to_string(fileVersion) +
                   " is newer than supported version " +
                   std::to_string(kConfigVersion) + "; loading best effort");
    } else if (fileVersion < kConfigVersion) {
        // Back up before migrating. Both the backup and the migration are
        // best-effort: a read-only config directory must not keep the terminal
        // from starting. Read-only callers still migrate in memory but leave
        // the file and its backup untouched.
        if (persistMigration) {
            const std::string backup = path + ".bak";
            std::string backupError;
            if (writeFileBytes(backup, original, &backupError)) {
                logInfo("config: backup written to {}", backup.c_str());
            } else {
                logWarn("config: backup {} failed ({}); continuing",
                        backup.c_str(), backupError.c_str());
            }
        }
        try {
            if (persistMigration) {
                logInfo("config: migrating from version {} to {}", fileVersion,
                        kConfigVersion);
            }
            auto migrated = migrateConfig(cfg, fileVersion, kConfigVersion);
            if (migrated) {
                cfg = std::move(*migrated);
                // Persist the new version so the next launch sees a current
                // file instead of treating it as pre-versioning and
                // overwriting the backup again. patchFile keeps comments and
                // unknown keys; a read-only file is only a warning.
                if (persistMigration) {
                    if (auto patched = Config::patchFile(
                            path, {{"app.config_version",
                                    std::to_string(kConfigVersion)}});
                        !patched) {
                        logWarn("config: cannot write config_version {} to {} "
                                "({}); continuing",
                                kConfigVersion, path.c_str(),
                                patched.error().message.c_str());
                    }
                }
            } else {
                logWarn("config: migration from version {} failed ({}); using "
                        "the file as loaded", fileVersion,
                        migrated.error().message.c_str());
            }
        } catch (const std::exception& error) {
            logWarn("config: migration from version {} failed ({}); using the "
                    "file as loaded", fileVersion, error.what());
        }
    }

    return ConfigLoadResult{std::move(cfg), std::move(warnings)};
}

}  // namespace

Result<ConfigLoadResult> Config::load(const std::string& path) {
    return load(path, std::span<const ConfigDeprecation>{});
}

Result<ConfigLoadResult> Config::load(
    const std::string& path,
    std::span<const ConfigDeprecation> extraDeprecated) {
    return loadConfigImpl(path, extraDeprecated, true);
}

Result<ConfigLoadResult> Config::loadReadOnly(const std::string& path) {
    return loadConfigImpl(path, {}, false);
}

namespace {

// Splits "section.key"; returns false when there is no dot.
bool splitSectionKey(const std::string& entry, std::string* section,
                     std::string* key) {
    const size_t dot = entry.find('.');
    if (dot == std::string::npos || dot == 0 || dot + 1 >= entry.size()) {
        return false;
    }
    *section = entry.substr(0, dot);
    *key = entry.substr(dot + 1);
    return true;
}

// Returns the key of a `key = value` line, or empty for headers/other lines.
std::string keyOfLine(const std::string& line) {
    const std::string text = toml::trim(toml::stripComment(line));
    if (text.empty() || text.front() == '[') return {};
    const size_t eq = toml::findEquals(text);
    if (eq == std::string::npos) return {};
    return toml::trim(std::string_view(text).substr(0, eq));
}

std::string sectionOfLine(const std::string& line) {
    const std::string text = toml::trim(toml::stripComment(line));
    if (text.size() < 2 || text.front() != '[' || text.back() != ']') {
        return {};
    }
    return toml::trim(std::string_view(text).substr(1, text.size() - 2));
}

// True when the line's value starts an array that is still open (multi-line).
bool arrayValueOpen(const std::string& line) {
    const std::string text = toml::stripComment(line);
    const size_t equals = toml::findEquals(text);
    if (equals == std::string::npos) return false;
    const std::string value =
        toml::trim(std::string_view(text).substr(equals + 1));
    return !value.empty() && value.front() == '[' &&
           toml::bracketBalance(text) > 0;
}

}  // namespace

Result<void> Config::patchFile(
    const std::string& path,
    const std::vector<std::pair<std::string, std::string>>& updates) {
    if (path.empty()) return fail("no config path");

    std::string content;
    {
        std::ifstream file(path, std::ios::binary);
        if (file) {
            content.assign(std::istreambuf_iterator<char>(file),
                           std::istreambuf_iterator<char>());
        }
    }
    const bool crlf = content.contains("\r\n");
    bool hadBom = false;
    if (content.size() >= 3 && content.compare(0, 3, "\xEF\xBB\xBF") == 0) {
        content.erase(0, 3);
        hadBom = true;
    }

    std::vector<std::string> lines;
    {
        std::istringstream in(content);
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            lines.push_back(line);
        }
    }
    if (lines.empty()) lines.push_back("# popterm configuration");

    for (const auto& [entry, value] : updates) {
        std::string section;
        std::string keyName;
        if (!splitSectionKey(entry, &section, &keyName)) {
            return fail("bad config key: " + entry);
        }

        // Locate the key, tracking the active section as we scan.
        std::string current;
        size_t matching = std::string::npos;
        size_t sectionHeader = std::string::npos;
        size_t sectionLast = std::string::npos;
        for (size_t i = 0; i < lines.size(); ++i) {
            const std::string header = sectionOfLine(lines[i]);
            if (!header.empty()) current = header;
            if (current != section) continue;
            if (header == section && i != sectionHeader) sectionHeader = i;
            if (!toml::trim(lines[i]).empty()) sectionLast = i;
            if (keyOfLine(lines[i]) == keyName) matching = i;
        }

        if (matching != std::string::npos) {
            // Preserve the original indentation and any inline comment.
            std::string suffix;
            const size_t comment = toml::commentIndex(lines[matching]);
            if (comment != std::string::npos) {
                size_t spaces = comment;
                while (spaces > 0 && (lines[matching][spaces - 1] == ' ' ||
                                      lines[matching][spaces - 1] == '\t')) {
                    --spaces;
                }
                suffix = spaces == 0
                             ? " " + lines[matching].substr(comment)
                             : lines[matching].substr(spaces);
            }

            // Replacing a multi-line array drops its continuation lines.
            if (arrayValueOpen(lines[matching])) {
                int depth =
                    toml::bracketBalance(toml::stripComment(lines[matching]));
                size_t end = matching;
                while (depth > 0 && end + 1 < lines.size()) {
                    ++end;
                    depth +=
                        toml::bracketBalance(toml::stripComment(lines[end]));
                }
                lines.erase(
                    lines.begin() +
                        static_cast<std::ptrdiff_t>(matching + 1),
                    lines.begin() + static_cast<std::ptrdiff_t>(end + 1));
            }

            const size_t indent = lines[matching].find_first_not_of(" \t");
            const std::string prefix =
                indent == std::string::npos ? ""
                                            : lines[matching].substr(0, indent);
            lines[matching] = prefix + keyName + " = " + value + suffix;
            continue;
        }

        if (sectionHeader == std::string::npos) {
            if (!lines.empty() && !toml::trim(lines.back()).empty()) {
                lines.push_back("");
            }
            lines.push_back("[" + section + "]");
            lines.push_back(keyName + " = " + value);
            continue;
        }

        // Append inside the section, after its last non-empty line.
        const size_t insertAt =
            sectionLast == std::string::npos ? sectionHeader + 1
                                             : sectionLast + 1;
        lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(insertAt),
                     keyName + " = " + value);
    }

    // Create the parent directory when the config file does not exist yet.
    std::error_code ec;
    const std::filesystem::path target(path);
    if (target.has_parent_path()) {
        std::filesystem::create_directories(target.parent_path(), ec);
    }

    const std::string tmp = path + ".tmp";
    const char* eol = crlf ? "\r\n" : "\n";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return fail("cannot write " + tmp);
        if (hadBom) out << "\xEF\xBB\xBF";
        for (const std::string& line : lines) out << line << eol;
        out.flush();
        if (!out) return fail("write failed: " + tmp);
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        const int code = errno;
        std::remove(tmp.c_str());
        return fail(std::string("rename failed: ") + std::strerror(code), code);
    }
    return {};
}

std::vector<std::pair<std::string, std::string>> Config::diff(
    const Config& base) const {
    const ConfigKey* nameKey = findConfigKey("theme", "name");
    const ConfigKey* fileKey = findConfigKey("theme", "file");
    const bool themeBaseChanged =
        (nameKey && !configValueEquals(*this, base, *nameKey)) ||
        (fileKey && !configValueEquals(*this, base, *fileKey));

    std::vector<std::pair<std::string, std::string>> out;
    out.reserve(8);
    for (const ConfigKey& key : configKeys()) {
        if (!key.emitInDiff) continue;
        if (!configKeyDiffers(*this, base, key, themeBaseChanged)) continue;
        out.emplace_back(configKeyName(key), renderConfigValue(*this, key));
    }
    return out;
}

}  // namespace pt
