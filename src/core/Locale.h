// UI language resolution for the settings panel and the few other strings
// that follow the user's language (context menu, tab fallback labels).
#pragma once

#include <string>

namespace pt {

enum class UiLanguage { English, Chinese };

// setting is the raw [app] language value. Explicit spellings are accepted
// case-insensitively: auto, zh, zh-CN, zh_CN, zh-Hans, zh-Hant, chinese, en,
// en-US, en_US, english. Anything else behaves like auto.
// auto follows the OS: macOS preferred languages first, then the POSIX
// LC_ALL/LC_MESSAGES/LANG chain (C/POSIX means English), then LANGUAGE.
UiLanguage resolveUiLanguage(const std::string& setting);

// Canonical config value ("auto", "zh", "en") for a language setting, or an
// empty string when the spelling is not recognised. Used by Config::load so a
// loaded file stores the same canonical value the resolver understands.
std::string canonicalUiLanguageSetting(const std::string& setting);

// Pure resolver used by resolveUiLanguage and by the tests. osPreference is a
// colon-separated list of GUI language identifiers (macOS preferred languages,
// current locale, AppleLocale), most preferred first; empty elsewhere.
UiLanguage resolveUiLanguageFrom(const std::string& setting,
                                 const std::string& lcAll,
                                 const std::string& lcMessages,
                                 const std::string& lang,
                                 const std::string& languageList,
                                 const std::string& osPreference);

// Resolves the OS language once per process. Call sites that need the current
// UI language every frame can use this instead of re-reading the environment.
UiLanguage systemUiLanguage();

// "zh" or "en", for logs.
const char* uiLanguageTag(UiLanguage language);

inline const char* tr(UiLanguage language, const char* en, const char* zh) {
    return language == UiLanguage::Chinese ? zh : en;
}

}  // namespace pt
