#pragma once

#include <filesystem>
#include <string>

// Small text files the IDE keeps its state in.
namespace codetools::statefile
{
    // False when the file is missing or cannot be read.
    bool read(const std::filesystem::path& path, std::string& text);
    // Replaces the file in one step (through a temporary beside it); makes its folder when missing.
    bool write(const std::filesystem::path& path, const std::string& text);
}
