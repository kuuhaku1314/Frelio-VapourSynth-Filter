#pragma once
#include "SurfaceAbi.h"

namespace frelio {
inline bool enabled(const wchar_t *key) {
    wchar_t value[2]{};
    return GetEnvironmentVariableW(key, value, 2) == 1 && value[0] == L'1';
}
} // namespace frelio
