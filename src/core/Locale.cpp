#include "core/Locale.h"

#include <cctype>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#endif

namespace pt {
namespace {

std::string trim(std::string_view in) {
    size_t begin = 0;
    size_t end = in.size();
    while (begin < end &&
           std::isspace(static_cast<unsigned char>(in[begin]))) {
        ++begin;
    }
    while (end > begin &&
           std::isspace(static_cast<unsigned char>(in[end - 1]))) {
        --end;
    }
    return std::string(in.substr(begin, end - begin));
}

std::string lowerCopy(std::string text) {
    for (char& c : text) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

// Lowercases and drops the encoding/modifier suffix of a POSIX locale name:
// "zh_CN.UTF-8" -> "zh_cn", "en-US@calendar" -> "en-us".
std::string normalizedLocaleToken(std::string_view raw) {
    std::string s = lowerCopy(trim(raw));
    const size_t cut = s.find_first_of(".:@");
    if (cut != std::string::npos) s.resize(cut);
    return s;
}

enum class LanguagePref { Unknown, Chinese, English };

LanguagePref classifyToken(std::string_view raw) {
    const std::string s = normalizedLocaleToken(raw);
    if (s.empty()) return LanguagePref::Unknown;
    if (s == "zh" || s == "chinese" || s.rfind("zh_", 0) == 0 ||
        s.rfind("zh-", 0) == 0) {
        return LanguagePref::Chinese;
    }
    if (s == "en" || s == "english" || s.rfind("en_", 0) == 0 ||
        s.rfind("en-", 0) == 0) {
        return LanguagePref::English;
    }
    return LanguagePref::Unknown;
}

bool isCStyleLocale(std::string_view raw) {
    const std::string s = normalizedLocaleToken(raw);
    return s == "c" || s == "posix";
}

// Takes the first recognised entry from a ':'-separated list (LANGUAGE, or the
// macOS preference list assembled below).
LanguagePref classifyList(const std::string& list) {
    size_t start = 0;
    while (start <= list.size()) {
        size_t end = list.find(':', start);
        if (end == std::string::npos) end = list.size();
        const std::string_view token =
            std::string_view(list).substr(start, end - start);
        // A "C"/"POSIX" entry asks for untranslated (English) messages too.
        if (isCStyleLocale(token)) return LanguagePref::English;
        const LanguagePref pref = classifyToken(token);
        if (pref != LanguagePref::Unknown) return pref;
        start = end + 1;
    }
    return LanguagePref::Unknown;
}

std::string envValue(const char* name) {
    const char* value = std::getenv(name);
    return value ? std::string(value) : std::string();
}

#if defined(__APPLE__)
std::string cfStringToUtf8(CFStringRef text) {
    if (!text) return {};
    const CFIndex length = CFStringGetLength(text);
    // Worst case UTF-8 is 4 bytes per UTF-16 unit.
    const CFIndex capacity = length * 4 + 1;
    std::string out(static_cast<size_t>(capacity), '\0');
    if (!CFStringGetCString(text, out.data(), capacity,
                            kCFStringEncodingUTF8)) {
        return {};
    }
    out.resize(std::char_traits<char>::length(out.c_str()));
    return out;
}

void appendCfIdentifier(std::string* out, CFStringRef text) {
    const std::string value = cfStringToUtf8(text);
    if (value.empty()) return;
    if (!out->empty()) out->push_back(':');
    out->append(value);
}

// Preferred GUI languages first, then the current locale, then AppleLocale.
// Joined with ':' so resolveUiLanguageFrom() can pick the first recognised
// identifier in priority order.
std::string macOsPreferenceList() {
    std::string out;
    CFArrayRef preferred = CFLocaleCopyPreferredLanguages();
    if (preferred) {
        const CFIndex count = CFArrayGetCount(preferred);
        for (CFIndex i = 0; i < count; ++i) {
            appendCfIdentifier(
                &out, static_cast<CFStringRef>(
                          CFArrayGetValueAtIndex(preferred, i)));
        }
        CFRelease(preferred);
    }

    CFLocaleRef current = CFLocaleCopyCurrent();
    if (current) {
        appendCfIdentifier(&out, CFLocaleGetIdentifier(current));
        CFRelease(current);
    }

    CFStringRef appleLocale = static_cast<CFStringRef>(
        CFPreferencesCopyAppValue(CFSTR("AppleLocale"),
                                  CFSTR(".GlobalPreferences")));
    appendCfIdentifier(&out, appleLocale);
    if (appleLocale) CFRelease(appleLocale);
    return out;
}
#endif

}  // namespace

std::string canonicalUiLanguageSetting(const std::string& setting) {
    const std::string s = lowerCopy(trim(setting));
    if (s == "auto") return "auto";
    switch (classifyToken(s)) {
        case LanguagePref::Chinese: return "zh";
        case LanguagePref::English: return "en";
        case LanguagePref::Unknown: return {};
    }
    std::unreachable();
}

UiLanguage resolveUiLanguageFrom(const std::string& setting,
                                 const std::string& lcAll,
                                 const std::string& lcMessages,
                                 const std::string& lang,
                                 const std::string& languageList,
                                 const std::string& osPreference) {
    const std::string canonical = canonicalUiLanguageSetting(setting);
    if (canonical == "zh") return UiLanguage::Chinese;
    if (canonical == "en") return UiLanguage::English;

    // auto (or an unknown spelling behaves like auto).
    const LanguagePref os = classifyList(osPreference);
    if (os != LanguagePref::Unknown) {
        return os == LanguagePref::Chinese ? UiLanguage::Chinese
                                          : UiLanguage::English;
    }

    // POSIX precedence: LC_ALL, else LC_MESSAGES, else LANG. A C/POSIX locale
    // means English even when LANGUAGE asks for Chinese.
    std::string picked;
    for (const std::string& value : {lcAll, lcMessages, lang}) {
        if (!value.empty()) {
            picked = value;
            break;
        }
    }
    if (!picked.empty()) {
        if (isCStyleLocale(picked)) return UiLanguage::English;
        const LanguagePref pref = classifyToken(picked);
        if (pref != LanguagePref::Unknown) {
            return pref == LanguagePref::Chinese ? UiLanguage::Chinese
                                                 : UiLanguage::English;
        }
    }

    // A non-C locale we do not speak directly: gettext consults LANGUAGE as a
    // colon-separated preference list.
    const LanguagePref listed = classifyList(languageList);
    if (listed != LanguagePref::Unknown) {
        return listed == LanguagePref::Chinese ? UiLanguage::Chinese
                                              : UiLanguage::English;
    }
    return UiLanguage::English;
}

UiLanguage resolveUiLanguage(const std::string& setting) {
    const std::string canonical = canonicalUiLanguageSetting(setting);
    if (canonical == "zh") return UiLanguage::Chinese;
    if (canonical == "en") return UiLanguage::English;
    return systemUiLanguage();
}

UiLanguage systemUiLanguage() {
    static const UiLanguage cached = [] {
#if defined(__APPLE__)
        const std::string preference = macOsPreferenceList();
#else
        const std::string preference;
#endif
        return resolveUiLanguageFrom("auto", envValue("LC_ALL"),
                                     envValue("LC_MESSAGES"), envValue("LANG"),
                                     envValue("LANGUAGE"), preference);
    }();
    return cached;
}

const char* uiLanguageTag(UiLanguage language) {
    return language == UiLanguage::Chinese ? "zh" : "en";
}

}  // namespace pt
