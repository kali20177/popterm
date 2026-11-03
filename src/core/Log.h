#pragma once

#include <cstdarg>

namespace pt {

void logSetLevel(int level);   // 0=error 1=warn 2=info 3=debug
void logInfo(const char* fmt, ...);
void logWarn(const char* fmt, ...);
void logError(const char* fmt, ...);

}  // namespace pt
