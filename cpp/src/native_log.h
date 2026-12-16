// Minimal append-only native diagnostics log.
// The C# host writes mf.log; C++ stderr only reaches the VS debug console, so
// state that the port needs to be verifiable post-hoc (SR attach results,
// scale direction per video) goes to %LOCALAPPDATA%\WinDouYin\native.log.
#pragma once

namespace wdy {

// printf-style; timestamped, one line per call. Safe from any thread.
// Silent no-op when LOCALAPPDATA is unavailable (probes run headless).
void native_log(const char* fmt, ...);

} // namespace wdy
