#pragma once

#include <Windows.h>
#include <string>

namespace dtfl {
// The name remains private to this synchronous writer even between CloseHandle
// and MoveFileExW. CREATE_NEW / fail-if-exists also protect abandoned files.
inline std::wstring CacheTempPath(const std::wstring& destination) {
    return destination + L"." + std::to_wstring(GetCurrentProcessId()) + L"." +
           std::to_wstring(GetCurrentThreadId()) + L"." + std::to_wstring(GetTickCount64()) + L".tmp";
}
} // namespace dtfl
