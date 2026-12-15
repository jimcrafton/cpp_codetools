#pragma once

#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace json5
{
    class value;
}

namespace CodeToolsVsix
{
    class Settings;

    // The user's settings file (docs/ide-plan.md I-1). Nested JSON5 objects name a Settings key without its "CodeTools."
    // prefix: { mcp: { policy: "read-only" } } sets CodeTools.mcp.policy. (Our json5 reads only identifier keys, so a
    // flat "CodeTools.mcp.policy" key would not parse.) Feeds Settings in place of VS's Options pages.
    class SettingsFile
    {
    public:
        static constexpr const char* kKeyPrefix = "CodeTools.";

        // %APPDATA%\codetools++\settings.json5; empty when there is no such folder.
        static std::filesystem::path defaultPath();

        SettingsFile(Settings& settings, std::filesystem::path path);

        // Reads the file into the settings: its keys are set, and keys an earlier load set that the file no longer has go back
        // to their defaults. A missing file counts as empty; one that does not parse changes nothing. Returns the problems.
        std::vector<std::string> load();
        const std::filesystem::path& path() const { return path_; }

    private:
        // Adds the scalars under `object` (keys joined with '.' after `path`) to values; anything else is a problem.
        static void flatten(const std::string& path, const json5::value& object, std::map<std::string, std::wstring>& values,
                            std::vector<std::string>& problems);

        Settings& settings_;
        std::filesystem::path path_;
        std::set<std::string> loaded_;
    };
}
