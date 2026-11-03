// UI language resolution: spellings, POSIX precedence and macOS preferences.
#include <cstdio>
#include <cstdlib>
#include <string>

#include "core/Locale.h"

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

UiLanguage resolve(const std::string& setting, const std::string& lcAll = "",
                   const std::string& lcMessages = "",
                   const std::string& lang = "",
                   const std::string& languageList = "",
                   const std::string& osPreference = "") {
    return resolveUiLanguageFrom(setting, lcAll, lcMessages, lang,
                                 languageList, osPreference);
}

void testCanonicalSpellings() {
    CHECK(canonicalUiLanguageSetting("auto") == "auto");
    CHECK(canonicalUiLanguageSetting("AUTO") == "auto");
    CHECK(canonicalUiLanguageSetting("zh") == "zh");
    CHECK(canonicalUiLanguageSetting("ZH") == "zh");
    CHECK(canonicalUiLanguageSetting("zh-CN") == "zh");
    CHECK(canonicalUiLanguageSetting("zh_CN") == "zh");
    CHECK(canonicalUiLanguageSetting("zh-Hans") == "zh");
    CHECK(canonicalUiLanguageSetting("zh-Hant") == "zh");
    CHECK(canonicalUiLanguageSetting("Chinese") == "zh");
    CHECK(canonicalUiLanguageSetting("en") == "en");
    CHECK(canonicalUiLanguageSetting("en-US") == "en");
    CHECK(canonicalUiLanguageSetting("en_US") == "en");
    CHECK(canonicalUiLanguageSetting("English") == "en");
    CHECK(canonicalUiLanguageSetting("  EN-us  ") == "en");
    CHECK(canonicalUiLanguageSetting("klingon").empty());
    CHECK(canonicalUiLanguageSetting("").empty());
}

void testExplicitSettingWins() {
    CHECK(resolve("zh", "en_US", "en_US", "en_US") == UiLanguage::Chinese);
    CHECK(resolve("en", "zh_CN", "zh_CN", "zh_CN") == UiLanguage::English);
    CHECK(resolve("Chinese", "", "", "") == UiLanguage::Chinese);
    CHECK(resolve("zh-Hant", "en_US", "en_US", "en_US") ==
          UiLanguage::Chinese);
    CHECK(resolve("ENGLISH", "zh_CN", "zh_CN", "zh_CN") ==
          UiLanguage::English);
}

void testPosixPrecedence() {
    // LC_ALL beats LC_MESSAGES and LANG.
    CHECK(resolve("auto", "zh_CN.UTF-8", "en_US.UTF-8", "en_US.UTF-8") ==
          UiLanguage::Chinese);
    // LC_MESSAGES beats LANG.
    CHECK(resolve("auto", "", "zh_CN", "en_US") == UiLanguage::Chinese);
    // LANG is the last POSIX fallback.
    CHECK(resolve("auto", "", "", "zh_CN.UTF-8") == UiLanguage::Chinese);
    // C and POSIX mean English, even when LANG/LANGUAGE say Chinese.
    CHECK(resolve("auto", "C", "C", "zh_CN", "zh") == UiLanguage::English);
    CHECK(resolve("auto", "POSIX", "", "zh_CN", "zh") == UiLanguage::English);
    CHECK(resolve("auto", "C.UTF-8", "", "zh_CN", "zh") ==
          UiLanguage::English);
}

void testLanguageList() {
    // A locale we do not translate: LANGUAGE provides the ordered preference.
    CHECK(resolve("auto", "fr_FR.UTF-8", "", "", "fr_FR:zh_CN:en_US") ==
          UiLanguage::Chinese);
    CHECK(resolve("auto", "fr_FR.UTF-8", "", "", "fr_FR:en_US:zh_CN") ==
          UiLanguage::English);
    // A directly recognised POSIX locale does not consult LANGUAGE.
    CHECK(resolve("auto", "en_US", "", "", "zh_CN") == UiLanguage::English);
    // C in LANGUAGE means untranslated English, not a fallthrough to zh.
    CHECK(resolve("auto", "fr_FR", "", "", "C:zh_CN") == UiLanguage::English);
    CHECK(resolve("auto", "", "", "", "") == UiLanguage::English);
}

void testMacOsPreference() {
    // Preferred GUI languages are consulted before a stale shell LANG.
    CHECK(resolve("auto", "en_US", "", "", "",
                  "zh-Hans-CN:en-US") == UiLanguage::Chinese);
    CHECK(resolve("auto", "zh_CN", "", "", "",
                  "en-US:zh-Hans-CN") == UiLanguage::English);
    // An unrelated preferred language falls through to the environment.
    CHECK(resolve("auto", "zh_CN.UTF-8", "", "", "",
                  "fr-FR:de-DE") == UiLanguage::Chinese);
    // Explicit setting still wins over the GUI preference.
    CHECK(resolve("en", "", "", "", "", "zh-Hans-CN") == UiLanguage::English);
}

}  // namespace

int main() {
    testCanonicalSpellings();
    testExplicitSettingWins();
    testPosixPrecedence();
    testLanguageList();
    testMacOsPreference();

    if (gFailures) {
        std::fprintf(stderr, "%d locale test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all locale tests passed\n");
    return EXIT_SUCCESS;
}
