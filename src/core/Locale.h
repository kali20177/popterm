// UI language resolution for the settings panel and the few other strings
// that follow the user's language (context menu, tab fallback labels).
#pragma once

#include <string>

namespace pt {

enum class UiLanguage { English, Chinese };

// setting is the raw [app] language value: "auto", "zh", "en" (unknown values
// behave like auto). auto follows the OS locale, not just LANG: a Finder- or
// launcher-started app often has no LANG but still a Chinese system locale.
UiLanguage resolveUiLanguage(const std::string& setting);

// "zh" or "en", for logs.
const char* uiLanguageTag(UiLanguage language);

inline const char* tr(UiLanguage language, const char* en, const char* zh) {
    return language == UiLanguage::Chinese ? zh : en;
}

}  // namespace pt
