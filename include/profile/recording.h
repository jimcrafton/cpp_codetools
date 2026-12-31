// Reads a recording from its file (library `profile_read`: Windows only).
#pragma once

#include <profile/trace.h>

#include <filesystem>

namespace profile {

// A Windows trace (.etl), or a Visual Studio recording (.diagsession, a zip with one inside; it is unpacked to a temporary folder
// for as long as it is read). Throws std::runtime_error with a message for the user.
Trace readRecording(const std::filesystem::path& file);

} // namespace profile
