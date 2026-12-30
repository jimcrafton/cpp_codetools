#include "build/installer.h"

#include "build/directories.h"
#include "build/installerconfig.h"
#include "text.h"

#include <lex/json5_edit.h>
#include <mcp/json.h>

#include <windows.h>

#include <fstream>
#include <iterator>
#include <mutex>
#include <optional>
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

std::string member(const json5::value& object, const char* key) {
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
    return !line.empty() && line[0] == '{' && !json5::from_string(line, out.doc()) && out.doc().is_object() && !member(out.doc(), "type").empty();
}

std::string fileText(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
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

// Gives winstaller the build's version when the config asks for it. A config it can't read is winstaller's to complain about.
bool useBuildVersion(const fs::path& config, const fs::path& versionFile, std::vector<std::string>& command, std::string& error) {
    InstallerConfig read;
    std::string ignored;
    if (!readInstallerConfig(text::widen(fileText(config)), read, ignored) || read.settings.version != kBuildVersion) {
        return true;
    }
    std::string version = fileText(versionFile);
    version.erase(version.find_last_not_of(" \t\r\n") + 1);
    if (version.empty()) {
        error = std::string(kInstallerConfig) + " says version: \"" + kBuildVersion + "\", but the build gave none: an install() rule has to write it to " +
                versionFile.u8string();
        return false;
    }
    command.insert(command.end(), {"--set", "version=" + version});
    return true;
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

std::string checkInstallerPlace(const fs::path& folder, const std::string& place) {
    const fs::path path = fs::u8path(place);
    if (text::lower(path.extension().u8string()) != ".json5") {
        return std::string("the settings file must be a .json5 file, like ") + kInstallerConfig + " or deploy/" + kInstallerConfig;
    }
    const char* const outside = "the settings file must be in the project's folder: give its path from there";
    if (path.has_root_path() || *path.lexically_normal().begin() == "..") {
        return outside;   // before anything opens it: a cloned project may name a server
    }
    std::error_code ec;
    const fs::path root = fs::weakly_canonical(folder, ec);   // links followed: a cloned project can bring some
    const fs::path file = ec ? fs::path() : fs::weakly_canonical(folder / path, ec);
    const fs::path inside = ec ? fs::path() : file.lexically_relative(root);
    return inside.empty() || *inside.begin() == ".." ? outside : "";
}

fs::path installerConfigFile(const fs::path& folder, std::string& error) {
    const fs::path project = folder / fs::u8path(kProjectFile);
    std::error_code ec;
    if (!fs::exists(project, ec)) {
        return folder / kInstallerConfig;
    }
    mcp::JsonReply json;
    if (json5::from_string(fileText(project), json.doc()) || !json.doc().is_object()) {
        error = std::string(kProjectFile) + " has a syntax error";
        return {};
    }
    const json5::value place = mcp::jget(json.doc(), "installer");
    if (place.is_null()) {
        return folder / kInstallerConfig;
    }
    const std::string problem = place.is_string() ? checkInstallerPlace(folder, place.get_c_str()) : "\"installer\" must be a path";
    if (!problem.empty()) {
        error = std::string(kProjectFile) + ": " + problem;
        return {};
    }
    return (folder / fs::u8path(place.get_c_str())).lexically_normal().make_preferred();
}

bool setInstallerPlace(const fs::path& folder, const std::string& place, std::string& error) {
    error = checkInstallerPlace(folder, place);
    if (!error.empty()) {
        return false;
    }
    const fs::path project = folder / fs::u8path(kProjectFile);
    std::error_code ec;
    const bool exists = fs::exists(project, ec);
    const std::wstring source = exists ? text::widen(fileText(project)) : L"// About this project, for everyone who works on it: goes into git.\n{\n}\n";
    const std::optional<std::wstring> changed = lex::json5::setValue(source, {L"installer"}, lex::json5::quote(text::widen(place)));
    if (!changed) {
        error = std::string(kProjectFile) + " has a syntax error; correct it in the editor first";
        return false;
    }
    fs::create_directories(project.parent_path(), ec);
    std::ofstream out(project, std::ios::binary);
    out << text::narrow(*changed);
    out.close();
    if (!out) {
        error = "can't write " + project.u8string();
    }
    return error.empty();
}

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
    return {place / "codetools-stage", place / name, place / "version.txt"};
}

bool InstallerPlan::prepare(const fs::path& folder, const fs::path& buildDir, std::string& error) {
    std::error_code ec;
    config_ = installerConfigFile(folder, error);
    if (config_.empty()) {
        return false;
    }
    if (!fs::is_regular_file(config_, ec)) {
        error = "the folder has no " + config_.lexically_relative(folder).generic_u8string() + " (Build > Installer Settings makes one)";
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
    empty.work = [files = files_](const std::function<void(const std::string&)>&, std::string& error) {
        std::error_code ignored;
        fs::remove(files.version, ignored);
        return emptyFolder(files.stage, error);
    };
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
    make.command = {winstaller_.u8string(), "build", config_.u8string(), "--json"};
    if (fromStage) {
        make.command.insert(make.command.end(), {"--set", "source=" + files_.stage.u8string()});
    }
    make.command.insert(make.command.end(), {"--out", files_.msi.u8string()});
    make.ready = [config = config_, version = files_.version](std::vector<std::string>& command, std::string& error) {
        return useBuildVersion(config, version, command, error);
    };
    make.parser = [folder = folder_]() { return std::make_unique<WinstallerOutputParser>(folder); };
    steps.push_back(std::move(make));
}

WinstallerOutputParser::WinstallerOutputParser(fs::path folder) : folder_(std::move(folder)) {}

std::vector<Diagnostic> WinstallerOutputParser::feed(const std::string& line) {
    mcp::JsonReply json;
    if (!read(line, json) || member(json.doc(), "type") != "diagnostic") {
        return {};
    }
    Diagnostic d;
    const std::string severity = member(json.doc(), "severity");
    d.severity = severity == "warning" ? Severity::Warning : severity == "note" ? Severity::Note : Severity::Error;
    d.code = member(json.doc(), "code");
    d.message = member(json.doc(), "message");
    d.tool = "winstaller";
    if (const std::string file = member(json.doc(), "file"); !file.empty()) {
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
    const std::string type = member(json.doc(), "type");
    const std::string file = member(json.doc(), "file");
    if (type == "diagnostic") {
        std::string place = file;
        if (const std::uint32_t at = number(json.doc(), "line"); at > 0) {
            place += "(" + std::to_string(at) + "," + std::to_string(number(json.doc(), "column")) + ")";
        }
        return (place.empty() ? "winstaller" : place) + ": " + member(json.doc(), "severity") + ": " + member(json.doc(), "message");
    }
    if (type == "progress") {
        const std::string step = member(json.doc(), "step");
        const std::string doing = step == "config" ? "Reading " : step == "files" ? "Listing the files in " : step == "package" ? "Writing " : step + " ";
        return doing + file;
    }
    const std::string output = member(json.doc(), "output");
    return type == "result" && !output.empty() ? std::optional<std::string>("Installer: " + output) : std::nullopt;
}

} // namespace build
