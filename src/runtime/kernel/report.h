// What the game is at, for the log: what each of its threads waits in and since when, from where it was
// called, and what it reads. For loading that never ends.
#pragma once
#include <cstdint>
#include <string>

namespace kernel {

// Any thread but the game's. Two of them, some seconds apart, show what still goes on.
void Report(const char *why);
// Call it a few times a second while the log is at Debug: reports by itself when the game has read no file for
// 20 s, after 20 s more, and then every 5 minutes. A menu that is left alone looks the same.
void ReportIfQuiet();

// "eboot.bin+0x1234", or the plain address.
std::string Place(uint64_t address);

} // namespace kernel
