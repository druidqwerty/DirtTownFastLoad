#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

namespace dtfl::hooks {

void OnProcessAttach(HMODULE selfModule);
void EnsureInitialized();
bool IsInitDone() noexcept;
void OnProcessDetach(bool processTerminating);

} // namespace dtfl::hooks
