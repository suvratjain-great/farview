#pragma once
// Diagnostics for starting and talking to the network process.
#include <string>

namespace tv {

// Appends a line to net.log (see netLogPath) and to the debugger output. With
// `event`, it also goes to the Application event log under "TailRemote".
void netLog(const std::string& line, bool event = false);

// Next to the program for the SYSTEM service (only administrators can write
// there, so nothing can be planted); otherwise under %LOCALAPPDATA%\TailRemote.
std::wstring netLogPath();

}  // namespace tv
