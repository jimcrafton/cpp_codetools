#pragma once

#include <cstdlib>
#include <cstring>
#include <string>

// Developer switches of the test executables are command-line arguments, never environment variables.
// gtest_main leaves the flags it does not know alone, and MSVC's __argc/__argv expose them. gtest closes
// up argv when it takes its own flags out but leaves __argc alone, so the scan stops at the first null.
namespace testargs {

// Whether "--name=value" is on the command line; value gets what follows the '='.
inline bool find(const char* name, std::string& value)
{
    const std::string prefix = std::string("--") + name + "=";
    for (int i = 1; i < __argc && __argv[i] != nullptr; ++i) {
        if (std::strncmp(__argv[i], prefix.c_str(), prefix.size()) == 0) {
            value = __argv[i] + prefix.size();
            return true;
        }
    }
    return false;
}

}  // namespace testargs
