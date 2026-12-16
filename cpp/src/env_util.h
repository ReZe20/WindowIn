// Process environment access through the Win32 API.
// CRT getenv/_wgetenv read an _environ snapshot taken at load time, so they
// miss Environment.SetEnvironmentVariable calls made at runtime by the C# host
// (settings page). Everything that may change at runtime must use these.
#pragma once

#include <string>

namespace wdy {

// Returns the value as UTF-8 (empty string when unset or empty).
std::string env_utf8(const char* name);

// Returns the value as UTF-16 (empty string when unset or empty).
std::wstring env_utf16(const char* name);

} // namespace wdy
