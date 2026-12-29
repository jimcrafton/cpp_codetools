#include "build/installer.h"

#include "build/directories.h"

#include <mcp/json.h>

#include <windows.h>

#include <mutex>
#include <system_error>

namespace build {

namespace {

namespace fs = std::filesystem;

std::mutex& optionMutex() {
    static std::mutex m;
    return m;
}

fs::path& option() {
    static fs::path value;
    return value;
}

fs::path ownFolder() {
    std::wstring buffer(32768, L'\0');   // the longest path Windows has
    const DWORD length = ::GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    buffer.resize(length < buffer.size() ? length : 0);
    return fs::path(buffer).parent_path();
}

std::string text(const json5::value& object, const char* key) {
    const json5::value value = mcp::jget(object, key);
    return value.is_string() ? value.get_c_str() : std::string();
}

std::uint32_t number(const json5::value& object, const char* key) {
    const json5::value value = mcp::jget(object, key);
    const double n = value.is_number() ? value.get<double>() : 0;
    return n > 0 && n < 4294967295.0 ? static_cast<std::uint32_t>(n) : 0;
}

// False for a line that isn't winstaller's (a crash message, say).
bool read(const std::string& line, mcp::JsonReply& out) {
    return !line.empty() && line[0] == '{' && !json5::from_string(line, out.doc()) && out.doc().is_object() && !text(out.doc(), "type").empty();
}

bool emptyFolder(const fs::path& folder, std::string& error) {
    std::error_code ec;
    fs::remove_all(folder, ec);
    if (!ec) {
        fs::create_directories(folder, ec);
    }
    if (ec) {
        error = "can't empty " + folder.u8string() + ": " + ec.message() + " (is a file in it open in another program?)";
    }
    return !ec;
}

bool hasFiles(const fs::path& folder) {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code ignored;
        if (!it->is_directory(ignored)) {
            return true;
        }
    }
    return false;
}

} // namespace

void setWinstallerOption(const fs::path& exe) {
    std::lock_guard<std::mutex> lock(optionMutex());
    option() = exe;
}

fs::path findWinstaller(const fs::path& named, const fs::path& ownFolder, const Environment& env, std::string& error) {
    std::error_code ec;
    if (!named.empty()) {
        if (fs::is_regular_file(named, ec)) {
            return named;
        }
        error = "there is no file " + named.u8string() + " (Options, Build, Tools and Directories: winstaller.exe)";
        return {};
    }
    const fs::path beside = ownFolder / "winstaller.exe";
    if (!ownFolder.empty() && fs::is_regular_file(beside, ec)) {
        return beside;
    }
    fs::path found = findOnPath("winstaller", env);
    if (found.empty()) {
        error = "winstaller.exe was not found: name it in Options, Build, Tools and Directories";
    }
    return found;
}

InstallerFiles installerFiles(const fs::path& folder, const fs::path& buildDir) {
    fs::path name = folder.has_filename() ? folder.filename() : folder.parent_path().filename();
    if (name.empty()) {
        name = "installer";   // a drive's root
    }
    name += ".msi";
    const fs::path place = buildDir / "installer";
    return {place / "codetools-stage", place / name};
}

bool InstallerPlan::prepare(const fs::path& folder, const fs::path& buildDir, std::string& error) {
    std::error_code ec;
    if (!fs::is_regular_file(folder / kInstallerConfig, ec)) {
        error = std::string("the folder has no ") + kInstallerConfig + " (Build > Installer Settings makes one)";
        return false;
    }
    if (buildDir.empty()) {
        error = "the preset has no build folder to make the installer in";
        return false;
    }
    fs::path named;
    {
        std::lock_guard<std::mutex> lock(optionMutex());
        named = option();
    }
    winstaller_ = findWinstaller(named, ownFolder(), directories().apply(currentEnvironment()), error);
    folder_ = folder;
    files_ = installerFiles(folder, buildDir);
    return !winstaller_.empty();
}

void InstallerPlan::addCollectSteps(std::vector<std::string> collect, const std::string& installRule, std::vector<BuildStep>& steps) const {
    BuildStep empty;
    empty.work = [stage = files_.stage](const std::function<void(const std::string&)>&, std::string& error) { return emptyFolder(stage, error); };
    steps.push_back(std::move(empty));

    BuildStep run;
    run.note = "Collecting the files...";
    run.command = std::move(collect);
    steps.push_back(std::move(run));

    BuildStep check;
    check.work = [stage = files_.stage, installRule](const std::function<void(const std::string&)>&, std::string& error) {
        if (!hasFiles(stage)) {
            error = "the project installs no files, so there is nothing to ship; add to CMakeLists.txt: " + installRule;
            return false;
        }
        return true;
    };
    steps.push_back(std::move(check));
}

void InstallerPlan::addPackageStep(bool fromStage, std::vector<BuildStep>& steps) const {
    BuildStep old;   // so that a failed run doesn't leave the last one's MSI behind as if it were this one's
    old.work = [msi = files_.msi](const std::function<void(const std::string&)>&, std::string& error) {
        std::error_code ec;
        fs::remove(msi, ec);
        if (!ec) {
            fs::create_directories(msi.parent_path(), ec);
        }
        if (ec) {
            error = "can't replace " + msi.u8string() + ": " + ec.message() + " (is it open in another program?)";
        }
        return !ec;
    };
    steps.push_back(std::move(old));

    BuildStep make;
    make.command = {winstaller_.u8string(), "build", (folder_ / kInstallerConfig).u8string(), "--json"};
    if (fromStage) {
        make.command.insert(make.command.end(), {"--set", "source=" + files_.stage.u8string()});
    }
    make.command.insert(make.command.end(), {"--out", files_.msi.u8string()});
    make.parser = [folder = folder_]() { return std::make_unique<WinstallerOutputParser>(folder); };
    steps.push_back(std::move(make));
}

WinstallerOutputParser::WinstallerOutputParser(fs::path folder) : folder_(std::move(folder)) {}

std::vector<Diagnostic> WinstallerOutputParser::feed(const std::string& line) {
    mcp::JsonReply json;
    if (!read(line, json) || text(json.doc(), "type") != "diagnostic") {
        return {};
    }
    Diagnostic d;
    const std::string severity = text(json.doc(), "severity");
    d.severity = severity == "warning" ? Severity::Warning : severity == "note" ? Severity::Note : Severity::Error;
    d.code = text(json.doc(), "code");
    d.message = text(json.doc(), "message");
    d.tool = "winstaller";
    if (const std::string file = text(json.doc(), "file"); !file.empty()) {
        d.file = (folder_ / fs::u8path(file)).lexically_normal().make_preferred();   // an absolute one stays as it is
        d.line = number(json.doc(), "line");
        d.column = number(json.doc(), "column");
    }
    return {d};
}

std::optional<std::string> WinstallerOutputParser::shown(const std::string& line) const {
    mcp::JsonReply json;
    if (!read(line, json)) {
        return line;
    }
    const std::string type = text(json.doc(), "type");
    const std::string file = text(json.doc(), "file");
    if (type == "diagnostic") {
        std::string place = file;
        if (const std::uint32_t at = number(json.doc(), "line"); at > 0) {
            place += "(" + std::to_string(at) + "," + std::to_string(number(json.doc(), "column")) + ")";
        }
        return (place.empty() ? "winstaller" : place) + ": " + text(json.doc(), "severity") + ": " + text(json.doc(), "message");
    }
    if (type == "progress") {
        const std::string step = text(json.doc(), "step");
        const std::string doing = step == "config" ? "Reading " : step == "files" ? "Listing the files in " : step == "package" ? "Writing " : step + " ";
        return doing + file;
    }
    const std::string output = text(json.doc(), "output");
    return type == "result" && !output.empty() ? std::optional<std::string>("Installer: " + output) : std::nullopt;
}

} // namespace build
