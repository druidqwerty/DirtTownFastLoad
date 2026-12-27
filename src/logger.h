#pragma once

#include <string>

namespace dtfl::log {

void Init(const std::wstring& logFilePath, bool verbose);
void SetVerbose(bool verbose);
void Shutdown();

void Info(const char* fmt, ...);
void Warn(const char* fmt, ...);
void Error(const char* fmt, ...);
void Debug(const char* fmt, ...);

} // namespace dtfl::log
