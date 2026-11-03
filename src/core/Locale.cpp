#include "core/Locale.h"

#include <cstdlib>

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#endif

namespace pt {
namespace {

bool startsWithZh(const char* text) {
    return text && (text[0] == 'z' || text[0] == 'Z') &&
           (text[1] == 'h' || text[1] == 'H');
}

bool envHasChinese() {
    for (const char* name : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
        const char* value = std::getenv(name);
        if (value && *value && startsWithZh(value)) return true;
    }
    return false;
}

bool systemPrefersChinese() {
#if defined(__APPLE__)
    // The GUI locale (AppleLocale / preferred languages) is authoritative for
    // an app launched from Finder or a hotkey, where LANG is often C.UTF-8.
    bool zh = false;
    CFLocaleRef locale = CFLocaleCopyCurrent();
    if (locale) {
        CFStringRef identifier = CFLocaleGetIdentifier(locale);
        char buffer[64] = {};
        if (identifier &&
            CFStringGetCString(identifier, buffer, sizeof(buffer),
                               kCFStringEncodingUTF8)) {
            zh = startsWithZh(buffer);
        }
        CFRelease(locale);
    }
    if (zh) return true;
#endif
    return envHasChinese();
}

}  // namespace

UiLanguage resolveUiLanguage(const std::string& setting) {
    if (setting == "zh" || setting == "zh-cn" || setting == "zh_cn" ||
        setting == "chinese") {
        return UiLanguage::Chinese;
    }
    if (setting == "en" || setting == "en-us" || setting == "en_us" ||
        setting == "english") {
        return UiLanguage::English;
    }
    return systemPrefersChinese() ? UiLanguage::Chinese
                                  : UiLanguage::English;
}

const char* uiLanguageTag(UiLanguage language) {
    return language == UiLanguage::Chinese ? "zh" : "en";
}

}  // namespace pt
