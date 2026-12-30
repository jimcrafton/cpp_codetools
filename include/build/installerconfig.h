// The part of installer.json5 that Build > Installer Settings edits (ide/InstallerSettingsDialog.h). Changes are made in
// the text, so comments and the keys the dialog doesn't know stay as written. winstaller.exe checks the whole file when
// the installer is built.
#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace build {

// As the version: the one the build gives (InstallerFiles::version).
inline constexpr const char* kBuildVersion = "build";

// UTF-8. Empty: not in the file.
struct InstallerSettings {
    std::string id;
    std::string name;
    std::string publisher;
    std::string version;
    bool everyone = false;   // scope: machine
    std::string icon;        // from the config's folder
    std::string program;     // the start menu shortcut's; a path in the shipped files
    std::string extension;   // a file type `program` opens, with its dot
    std::string typeName;    // what Explorer calls it

    bool operator==(const InstallerSettings& o) const;
};

struct InstallerConfig {
    InstallerSettings settings;
    std::string shortcutName;      // the program's shortcut's, often the app's name
    bool hasId = false;            // the file has one: changing it would break upgrades, so the dialog doesn't
    // The file says more than the dialog can show (two shortcuts, a file type another program opens): left alone.
    bool ownShortcuts = false;
    bool ownFileTypes = false;
};

// False, with `error`, when the text is not valid JSON5 or one of the keys above holds something unexpected.
bool readInstallerConfig(std::wstring_view source, InstallerConfig& out, std::string& error);

// What is wrong with the settings, for the person typing them; "" when nothing is.
std::string checkInstallerSettings(const InstallerSettings& settings);

// `source`, which `before` was read from, with what differs in `after`. nullopt: it can't be changed (it has errors).
std::optional<std::wstring> changeInstallerConfig(std::wstring_view source, const InstallerConfig& before, const InstallerSettings& after);

// A new file. shipped: the folder whose files ship, from the config's folder; empty for CMake, whose install() rules say
// what ships.
std::wstring newInstallerConfig(const InstallerSettings& settings, const std::string& shipped);

} // namespace build
