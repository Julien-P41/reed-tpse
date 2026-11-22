#pragma once

// Which application rule, if any, applies right now.
//
// Split in two so the decision can be tested without a process table: the
// scan reads /proc, the match is a pure function over what the scan returned.

#include <optional>
#include <string>
#include <vector>

#include "reed/config.hpp"

namespace reed::apps {

// What a process *is*, as opposed to what it was asked to do: argv[0], plus
// argv[1] when argv[0] is a wine binary.
//
// Matching the whole command line was the first version, and it matched the
// wrong things: `grep Cyberpunk2077.exe`, an editor opened on a file of that
// name, and `reed-tpse app-rules add Cyberpunk2077.exe ...` itself all carry
// the pattern as an *argument*. The daemon would have flipped the panel to the
// game clip whenever someone searched for it.
//
// Wine normally rewrites a game process's argv so that argv[0] is the Windows
// path of the .exe, which is what `ps` shows for it. argv[1] is a fallback for
// a wine launcher that did not -- unverified on this machine, and cheap.
std::string program_of(const std::vector<std::string>& argv);

// Every running process's program string (see program_of). Kernel threads
// (empty cmdline) and this process itself are skipped.
//
// Reads /proc directly and forks nothing. Processes that exit mid-scan, or
// whose cmdline is unreadable, are simply absent: a scan is a snapshot.
std::vector<std::string> scan_programs();

// The first rule whose `match` occurs in any program string, compared
// case-insensitively. Rules are tried in order, so the most specific belongs
// first. Returns the rule's media as the device stores it (a path reduced to
// its basename, a .gif mapped to the .mp4 `upload` made of it).
std::optional<std::string> match(const std::vector<AppRule>& rules,
                                 const std::vector<std::string>& programs);

// Index of the rule `match` would pick, for reporting which one fired.
std::optional<size_t> matching_rule(const std::vector<AppRule>& rules,
                                    const std::vector<std::string>& programs);

}  // namespace reed::apps
