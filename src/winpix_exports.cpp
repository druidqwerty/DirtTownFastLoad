#include "hooks.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <cstdint>

namespace dtfl {
bool IsTargetProcess() noexcept;
} // namespace dtfl

extern "C" {

void WINAPI PIXBeginEventOnCommandList(void* commandList, uint64_t color, const char* formatString, ...) {
    (void)commandList;
    (void)color;
    (void)formatString;
    if (dtfl::IsTargetProcess() && !dtfl::hooks::IsInitDone()) {
        dtfl::hooks::EnsureInitialized();
    }
}

void WINAPI PIXEndEventOnCommandList(void* commandList) {
    (void)commandList;
    if (dtfl::IsTargetProcess() && !dtfl::hooks::IsInitDone()) {
        dtfl::hooks::EnsureInitialized();
    }
}

void WINAPI PIXSetMarkerOnCommandList(void* commandList, uint64_t color, const char* formatString, ...) {
    (void)commandList;
    (void)color;
    (void)formatString;
    if (dtfl::IsTargetProcess() && !dtfl::hooks::IsInitDone()) {
        dtfl::hooks::EnsureInitialized();
    }
}

} // extern "C"
