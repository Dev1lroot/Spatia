#pragma once
// The game's threads by name ("st-main", "st-server", "st-chunks"...): the system then knows them by it (htop, a
// debugger, the Windows task manager's details), and the F3 screen sums up each one's share of the processor by it
// (client/sysinfo.cpp). Names are cut to 15 characters (Linux's most).
#include <string>

namespace spatia {

void nameThisThread(const std::string& name);

// A crash leaves its reason behind (Linux, where a core dump is usually off): which thread, why (a signal, an exception
// nothing caught, or what crashNote says), and the stack, appended to this file and printed.
void installCrashLog(const std::string& path);
void crashNote(const char* what);   // (just before an abort: what went wrong)

}   // namespace spatia
