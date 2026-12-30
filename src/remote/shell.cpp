#include "remote/shell.h"

#include <stdexcept>

namespace remote {

std::string shellQuote(const std::string& word) {
    if (word.find('\0') != std::string::npos) {
        throw std::runtime_error("remote::shellQuote: a NUL in an argument");
    }
    std::string out = "'";
    for (const char c : word) {
        if (c == '\'') {
            out += "'\\''";   // ends the quotes, a quote of its own, begins them again
        } else {
            out += c;
        }
    }
    return out + "'";
}

std::string shellCommand(const std::vector<std::string>& words) {
    std::string out;
    for (const std::string& word : words) {
        out += (out.empty() ? "" : " ") + shellQuote(word);
    }
    return out;
}

} // namespace remote
