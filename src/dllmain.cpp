#include "hooks.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <atomic>
#include <cstddef>

namespace dtfl {
namespace {

std::atomic<bool> g_isTargetProcess{false};

wchar_t ToLowerAsciiW(wchar_t ch) noexcept {
    if (ch >= L'A' && ch <= L'Z') {
        return static_cast<wchar_t>(ch + (L'a' - L'A'));
    }
    return ch;
}

bool EqualsIgnoreCaseAsciiW(const wchar_t* a, const wchar_t* b) noexcept {
    if (!a || !b) {
        return false;
    }
    while (*a != L'\0' && *b != L'\0') {
        if (ToLowerAsciiW(*a) != ToLowerAsciiW(*b)) {
            return false;
        }
        ++a;
        ++b;
    }
    return *a == L'\0' && *b == L'\0';
}

bool IsCurrentProcessDirtTown() noexcept {
    wchar_t pathBuf[2048]{};
    const DWORD len = GetModuleFileNameW(nullptr, pathBuf, static_cast<DWORD>(sizeof(pathBuf) / sizeof(pathBuf[0])));
    if (len == 0 || len >= static_cast<DWORD>(sizeof(pathBuf) / sizeof(pathBuf[0]))) {
        return false;
    }

    const wchar_t* baseName = pathBuf;
    for (DWORD i = 0; i < len; ++i) {
        if (pathBuf[i] == L'\\' || pathBuf[i] == L'/') {
            baseName = pathBuf + i + 1;
        }
    }

    return EqualsIgnoreCaseAsciiW(baseName, L"dirttown.exe");
}

} // namespace

bool IsTargetProcess() noexcept {
    return g_isTargetProcess.load(std::memory_order_acquire);
}

} // namespace dtfl

BOOL WINAPI DllMain(HMODULE hModule, DWORD reason, LPVOID lpReserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);

        if (!dtfl::IsCurrentProcessDirtTown()) {
            return TRUE;
        }

        // Pin this DLL in dirttown.exe so installed hooks remain valid for the process lifetime.
        HMODULE pinned = nullptr;
        GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(&DllMain),
            &pinned
        );

        dtfl::g_isTargetProcess.store(true, std::memory_order_release);

        // Zero MinHook, zero file I/O, zero AOB scan inside Loader Lock.
        dtfl::hooks::OnProcessAttach(hModule);
        return TRUE;
    }

    if (reason == DLL_PROCESS_DETACH) {
        if (dtfl::IsTargetProcess()) {
            dtfl::hooks::OnProcessDetach(lpReserved != nullptr);
        }
        return TRUE;
    }

    return TRUE;
}
