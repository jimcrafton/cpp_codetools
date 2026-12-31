#pragma once

#include <filesystem>
#include <string>

namespace profile {

// Unpacks the largest file whose name ends in `extension` from a zip. Throws when there is none, or the zip is damaged.
void unzipLargest(const std::filesystem::path& zip, const std::string& extension, const std::filesystem::path& to);

} // namespace profile
