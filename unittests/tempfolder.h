// A folder for one test, removed after it.
#pragma once

#include <build/process.h>

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include <Windows.h>

class TempFolder {
public:
    explicit TempFolder(const char* name)
        : path_(std::filesystem::canonical(std::filesystem::temp_directory_path()) / (std::string("codetools_push_") + name + "_" + std::to_string(::GetCurrentProcessId()) + "_" + std::to_string(::GetTickCount64()))) {
        std::filesystem::create_directories(path_);
    }
    ~TempFolder() {
        std::error_code ec;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(path_, ec)) {   // git's objects are read-only
            std::filesystem::permissions(entry.path(), std::filesystem::perms::owner_write, std::filesystem::perm_options::add, ec);
        }
        std::filesystem::remove_all(path_, ec);
    }
    const std::filesystem::path& path() const { return path_; }
    void write(const std::string& name, const std::string& text) const {
        const std::filesystem::path file = path_ / std::filesystem::u8path(name);
        std::filesystem::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary) << text;
    }
    void git(const std::vector<std::string>& args) const {
        build::ProcessOptions options;
        options.args = {"git", "-c", "user.name=t", "-c", "user.email=t@t", "-c", "core.autocrlf=false"};
        options.args.insert(options.args.end(), args.begin(), args.end());
        options.cwd = path_;
        std::vector<std::string> lines;
        std::string error;
        EXPECT_EQ(build::runAndCapture(options, lines, error), 0) << error << (lines.empty() ? "" : lines.back());
    }

private:
    std::filesystem::path path_;
};
