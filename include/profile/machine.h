// What a profile says about the computer it was made on (library `profile_read`).
#pragma once

#include <string>

namespace profile {

// The processor's name and how many threads it runs. Not the computer's name: a profile may be passed on.
std::string thisMachine();

} // namespace profile
