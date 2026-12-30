// POSIX shell quoting: what a command line on a host is made with, never by hand.
#pragma once

#include <string>
#include <vector>

namespace remote {

// One word for sh, whatever is in it. Throws for a NUL, which no argument can hold.
std::string shellQuote(const std::string& word);
// The words, quoted, with a space between them.
std::string shellCommand(const std::vector<std::string>& words);

} // namespace remote
