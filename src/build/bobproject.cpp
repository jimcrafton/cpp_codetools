#include "build/bobproject.h"

#include "build/process.h"
#include "text.h"

#include <lex/bob_outline.h>

#include <json5/json5.hpp>
#include <json5/json5_input.hpp>

#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>

namespace build::bob {

namespace {

json5::value get(const json5::value& obj, std::string_view key) {
    if (!obj.is_object()) {
        return json5::value(nullptr);
    }
    json5::object_view ov(obj);
    auto it = ov.find(key);
    return it == ov.end() ? json5::value(nullptr) : (*it).second;
}

// A list of strings, or an error naming `what`.
bool strings(const json5::value& v, const std::string& what, std::vector<std::string>& out, std::vector<std::string>& errors) {
    if (v.is_null()) {
        return true;
    }
    if (!v.is_array()) {
        errors.push_back(std::string(Project::kFile) + ": " + what + " must be a list of strings");
        return false;
    }
    for (const json5::value& item : json5::array_view(v)) {
        if (!item.is_string()) {
            errors.push_back(std::string(Project::kFile) + ": " + what + " must be a list of strings");
            return false;
        }
        out.push_back(item.get_c_str());
    }
    return true;
}

bool string(const json5::value& obj, std::string_view key, const std::string& where, std::string& out, std::vector<std::string>& errors) {
    const json5::value v = get(obj, key);
    if (v.is_null()) {
        return true;
    }
    if (!v.is_string()) {
        errors.push_back(std::string(Project::kFile) + ": " + where + std::string(key) + " must be a string");
        return false;
    }
    out = v.get_c_str();
    return true;
}

// The keys of an object that are not in `known`, as errors.
void unknownKeys(const json5::value& obj, std::initializer_list<const char*> known, const std::string& where, std::vector<std::string>& errors) {
    for (auto kv : json5::object_view(obj)) {
        const std::string key = kv.first;
        bool ok = false;
        for (const char* k : known) {
            ok = ok || key == k;
        }
        if (!ok) {
            errors.push_back(std::string(Project::kFile) + ": unknown key '" + key + "'" + (where.empty() ? "" : " in " + where));
        }
    }
}

std::filesystem::path absolute(const std::filesystem::path& folder, const std::string& path) {
    const std::filesystem::path p = std::filesystem::u8path(path);
    return (p.is_absolute() ? p : folder / p).lexically_normal();
}

std::string readText(const std::filesystem::path& file, bool& ok) {
    std::ifstream in(file, std::ios::binary);
    ok = static_cast<bool>(in);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

std::string firstWord(const std::wstring& s) {
    const std::size_t space = s.find(L' ');
    return text::narrow(s.substr(0, space));
}

// Folders a draft or the "has bob sources" check skips: build output and tool folders.
bool skippedFolder(const std::filesystem::path& folder) {
    const std::string name = text::lower(folder.filename().u8string());
    return name.empty() || name[0] == '.' || name == "out" || name == "build" || name == "node_modules";
}

// Every .bob file under `folder`, build output skipped; stops after `limit` files or Project::kMaxScanEntries entries.
std::vector<std::filesystem::path> bobFiles(const std::filesystem::path& folder, std::size_t limit) {
    std::vector<std::filesystem::path> files;
    std::error_code ec;
    std::filesystem::recursive_directory_iterator it(folder, std::filesystem::directory_options::skip_permission_denied, ec);
    std::size_t entries = 0;
    for (const std::filesystem::recursive_directory_iterator end; !ec && it != end && files.size() < limit && ++entries <= Project::kMaxScanEntries;
         it.increment(ec)) {
        if (it->is_directory(ec)) {
            if (skippedFolder(it->path())) {
                it.disable_recursion_pending();
            }
        } else if (text::lower(it->path().extension().u8string()) == ".bob") {
            files.push_back(it->path());
        }
    }
    std::sort(files.begin(), files.end());
    return files;
}

std::string quoted(const std::string& s) {
    std::string out = "\"";
    for (const char c : s) {
        if (c == '"' || c == '\\') {
            out += '\\';
        }
        out += c;
    }
    return out + "\"";
}

} // namespace

const char* targetKindName(TargetKind kind) {
    switch (kind) {
    case TargetKind::Exe: return "exe";
    case TargetKind::Windows: return "windows";
    case TargetKind::Uefi: return "uefi";
    case TargetKind::Freestanding: return "freestanding";
    case TargetKind::Lib: return "lib";
    case TargetKind::Dll: return "dll";
    case TargetKind::BobDll: return "bobdll";
    }
    return "";
}

std::optional<TargetKind> targetKindFrom(const std::string& name) {
    for (const TargetKind kind : {TargetKind::Exe, TargetKind::Windows, TargetKind::Uefi, TargetKind::Freestanding, TargetKind::Lib,
                                  TargetKind::Dll, TargetKind::BobDll}) {
        if (name == targetKindName(kind)) {
            return kind;
        }
    }
    return std::nullopt;
}

bool isProgramKind(TargetKind kind) {
    return kind == TargetKind::Exe || kind == TargetKind::Windows || kind == TargetKind::Uefi || kind == TargetKind::Freestanding;
}

const Target* Project::target(const std::string& name) const {
    for (const Target& t : targets) {
        if (t.name == name) {
            return &t;
        }
    }
    return nullptr;
}

const Profile* Project::profile(const std::string& name) const {
    for (const Profile& p : profiles) {
        if (p.name == name) {
            return &p;
        }
    }
    return nullptr;
}

std::filesystem::path Project::outputDir(const std::string& profile) const {
    std::string path = output;
    for (std::size_t at = path.find("${profile}"); at != std::string::npos; at = path.find("${profile}", at + profile.size())) {
        path.replace(at, 10, profile);
    }
    return absolute(folder, path);
}

std::filesystem::path Project::moduleDir(const std::string& profile, const Target& target) const {
    return target.linux ? outputDir(profile) / "linux" : outputDir(profile);
}

std::filesystem::path Project::outputOf(const std::string& profile, const Target& target) const {
    if (target.linux) {
        return moduleDir(profile, target) / std::filesystem::u8path(target.kind == TargetKind::Lib ? "lib" + target.name + ".a" : target.name);
    }
    const char* extension = ".exe";
    switch (target.kind) {
    case TargetKind::Uefi: extension = ".efi"; break;
    case TargetKind::Lib: extension = ".lib"; break;
    case TargetKind::Dll:
    case TargetKind::BobDll: extension = ".dll"; break;
    default: break;
    }
    return outputDir(profile) / std::filesystem::u8path(target.name + extension);
}

bool parseProject(const std::string& content, const std::filesystem::path& folder, Project& out, std::vector<std::string>& errors) {
    const std::size_t before = errors.size();
    out = Project{};
    out.folder = folder;
    json5::document doc;
    if (auto err = json5::from_string(content, doc)) {
        errors.push_back(std::string(Project::kFile) + ": not valid JSON5 (line " + std::to_string(err.line + 1) + ")");
        return false;
    }
    if (!doc.is_object()) {
        errors.push_back(std::string(Project::kFile) + ": must be an object { ... }");
        return false;
    }
    unknownKeys(doc, {"bobc", "modules", "output", "profiles", "targets", "qemu", "ovmf", "linuxRuntime"}, "", errors);
    std::string path;
    if (string(doc, "bobc", "", path, errors) && !path.empty()) {
        out.bobc = absolute(folder, path);
    }
    std::vector<std::string> modules;
    strings(get(doc, "modules"), "modules", modules, errors);
    for (const std::string& m : modules) {
        out.moduleFolders.push_back(absolute(folder, m));
    }
    string(doc, "output", "", out.output, errors);
    path.clear();
    if (string(doc, "qemu", "", path, errors) && !path.empty()) {
        out.qemu = absolute(folder, path);
    }
    path.clear();
    if (string(doc, "ovmf", "", path, errors) && !path.empty()) {
        out.ovmf = absolute(folder, path);
    }
    path.clear();
    if (string(doc, "linuxRuntime", "", path, errors) && !path.empty()) {
        out.linuxRuntime = absolute(folder, path);
    }

    const json5::value profiles = get(doc, "profiles");
    if (profiles.is_null()) {
        out.profiles = {{"debug", {"-O0", "-g"}}, {"release", {"-O2"}}};
    } else if (!profiles.is_object()) {
        errors.push_back(std::string(Project::kFile) + ": profiles must be an object, { debug: { flags: [\"-O0\"] } }");
    } else {
        for (auto kv : json5::object_view(profiles)) {
            Profile profile;
            profile.name = kv.first;
            if (!kv.second.is_object()) {
                errors.push_back(std::string(Project::kFile) + ": profile '" + profile.name + "' must be an object, { flags: [...] }");
                continue;
            }
            unknownKeys(kv.second, {"flags"}, "profile '" + profile.name + "'", errors);
            strings(get(kv.second, "flags"), "profile '" + profile.name + "' flags", profile.flags, errors);
            out.profiles.push_back(std::move(profile));
        }
        if (out.profiles.empty()) {
            errors.push_back(std::string(Project::kFile) + ": profiles is empty");
        }
    }

    const json5::value targets = get(doc, "targets");
    if (!targets.is_array() || json5::array_view(targets).size() == 0) {
        errors.push_back(std::string(Project::kFile) + ": targets must list at least one target, { name: \"app\", main: \"src/app.bob\" }");
    } else {
        std::size_t index = 0;
        for (const json5::value& t : json5::array_view(targets)) {
            ++index;
            const std::string where = "target " + std::to_string(index);
            if (!t.is_object()) {
                errors.push_back(std::string(Project::kFile) + ": " + where + " must be an object");
                continue;
            }
            Target target;
            string(t, "name", where + " ", target.name, errors);
            const std::string named = target.name.empty() ? where : "target '" + target.name + "'";
            unknownKeys(t, {"name", "main", "kind", "system", "entry", "flags"}, named, errors);
            std::string main;
            string(t, "main", named + " ", main, errors);
            std::string kind = "exe";
            string(t, "kind", named + " ", kind, errors);
            std::string system = "windows";
            string(t, "system", named + " ", system, errors);
            string(t, "entry", named + " ", target.entry, errors);
            strings(get(t, "flags"), named + " flags", target.flags, errors);
            if (target.name.empty()) {
                errors.push_back(std::string(Project::kFile) + ": " + where + " has no name");
            } else if (out.target(target.name) != nullptr) {
                errors.push_back(std::string(Project::kFile) + ": two targets are named '" + target.name + "'");
            }
            if (main.empty()) {
                errors.push_back(std::string(Project::kFile) + ": " + named + " has no main (its .bob file)");
            } else {
                target.main = absolute(folder, main);
            }
            if (const std::optional<TargetKind> k = targetKindFrom(kind)) {
                target.kind = *k;
            } else {
                errors.push_back(std::string(Project::kFile) + ": " + named + " has kind '" + kind +
                                 "'; the kinds are exe, windows, uefi, freestanding, lib, dll and bobdll");
            }
            target.linux = system == "linux";
            if (!target.linux && system != "windows") {
                errors.push_back(std::string(Project::kFile) + ": " + named + " has system '" + system + "'; the systems are windows and linux");
            } else if (target.linux && target.kind != TargetKind::Exe && target.kind != TargetKind::Lib) {
                errors.push_back(std::string(Project::kFile) + ": " + named + " is for Linux and has kind '" + kind + "'; for Linux there are only exe and lib");
            }
            if (target.kind == TargetKind::Freestanding && target.entry.empty()) {
                errors.push_back(std::string(Project::kFile) + ": " + named + " is freestanding and needs an entry (the symbol it starts at)");
            }
            out.targets.push_back(std::move(target));
        }
    }
    return errors.size() == before;
}

bool readProject(const std::filesystem::path& folder, Project& out, std::vector<std::string>& errors) {
    bool ok = false;
    const std::string content = readText(folder / Project::kFile, ok);
    if (!ok) {
        errors.push_back(std::string(Project::kFile) + ": can't be read");
        return false;
    }
    return parseProject(content, folder, out, errors);
}

Unit unitOf(const std::string& utf8Text, const std::filesystem::path& file) {
    Unit unit;
    unit.file = file;
    for (const lex::bob::OutlineItem& item : lex::bob::outline(text::widen(utf8Text))) {
        if (item.kind != lex::bob::OutlineKind::Unit) {
            continue;
        }
        unit.kind = firstWord(item.detail);
        unit.name = text::narrow(item.name);
        for (const lex::bob::OutlineItem& child : item.children) {
            if (child.kind == lex::bob::OutlineKind::Import) {
                unit.imports.push_back(text::narrow(child.name));
            }
        }
        break;
    }
    return unit;
}

std::optional<Unit> readUnit(const std::filesystem::path& file) {
    bool ok = false;
    const std::string content = readText(file, ok);
    if (!ok) {
        return std::nullopt;
    }
    return unitOf(content, file);
}

bool buildOrder(const Project& project, const Target& target, std::vector<BuildUnit>& out, std::string& error) {
    out.clear();
    const std::optional<Unit> main = readUnit(target.main);
    if (!main) {
        error = "target '" + target.name + "': its main file " + target.main.u8string() + " can't be read";
        return false;
    }
    const bool wantsProgram = isProgramKind(target.kind);
    if (wantsProgram ? main->kind != "program" : main->kind != "module" && main->kind != "lib") {
        error = "target '" + target.name + "': " + target.main.u8string() + " is " +
                (main->kind.empty() ? std::string("not a unit") : "a '" + main->kind + "' unit") + "; a " + targetKindName(target.kind) +
                " target needs a " + (wantsProgram ? "program" : "module or lib");
        return false;
    }
    // The module units of each folder, by name, read once.
    std::map<std::filesystem::path, std::map<std::string, Unit>> folders;
    const auto modulesIn = [&](const std::filesystem::path& folder) -> const std::map<std::string, Unit>& {
        auto found = folders.find(folder);
        if (found != folders.end()) {
            return found->second;
        }
        std::map<std::string, Unit>& units = folders[folder];
        std::error_code ec;
        for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
            if (text::lower(it->path().extension().u8string()) != ".bob") {
                continue;
            }
            if (std::optional<Unit> unit = readUnit(it->path()); unit && (unit->kind == "module" || unit->kind == "lib")) {
                units.emplace(unit->name, std::move(*unit));
            }
        }
        return units;
    };
    std::set<std::string> done;
    std::vector<std::string> stack;
    std::function<bool(const Unit&)> visit = [&](const Unit& unit) -> bool {
        stack.push_back(unit.name);
        for (const std::string& name : unit.imports) {
            for (std::size_t i = 0; i < stack.size(); ++i) {
                if (stack[i] == name) {
                    error = "import cycle: ";
                    for (std::size_t j = i; j < stack.size(); ++j) {
                        error += stack[j] + " -> ";
                    }
                    error += name;
                    return false;
                }
            }
            if (done.count(name) != 0) {
                continue;
            }
            std::vector<std::filesystem::path> dirs{unit.file.parent_path()};
            dirs.insert(dirs.end(), project.moduleFolders.begin(), project.moduleFolders.end());
            const Unit* source = nullptr;
            bool prebuilt = false;
            for (const std::filesystem::path& dir : dirs) {
                const std::map<std::string, Unit>& units = modulesIn(dir);
                if (const auto found = units.find(name); found != units.end()) {
                    source = &found->second;
                    break;
                }
                std::error_code ec;
                if (std::filesystem::exists(dir / std::filesystem::u8path(name + ".bobi"), ec)) {
                    prebuilt = true;
                    break;
                }
            }
            if (source != nullptr) {
                const Unit found = *source;
                if (!visit(found)) {
                    return false;
                }
                out.push_back({found, false});
            } else if (!prebuilt) {
                std::string searched;
                for (const std::filesystem::path& dir : dirs) {
                    searched += (searched.empty() ? "" : ", ") + dir.u8string();
                }
                error = "can't find module '" + name + "' (imported by " + unit.file.filename().u8string() + "): no module source and no " + name +
                        ".bobi in " + searched + " (add its folder to \"modules\" in bob.json5)";
                return false;
            }
            done.insert(name);
        }
        stack.pop_back();
        return true;
    };
    if (!visit(*main)) {
        out.clear();
        return false;
    }
    out.push_back({*main, true});
    return true;
}

const Target* Project::dllFor(const Target& forTarget, const Unit& unit) const {
    if (forTarget.linux || forTarget.kind == TargetKind::Uefi || forTarget.kind == TargetKind::Freestanding) {
        return nullptr;
    }
    for (const Target& t : targets) {
        if (t.kind == TargetKind::BobDll && t.name == unit.name && t.main.lexically_normal() == unit.file.lexically_normal()) {
            return &t;
        }
    }
    return nullptr;
}

std::filesystem::path unitOutput(const Project& project, const Profile& profile, const Target& target, const BuildUnit& unit) {
    if (unit.isMain) {
        return project.outputOf(profile.name, target);
    }
    if (const Target* dll = project.dllFor(target, unit.unit)) {
        return project.outputOf(profile.name, *dll);
    }
    return project.moduleDir(profile.name, target) / std::filesystem::u8path(target.linux ? "lib" + unit.unit.name + ".a" : unit.unit.name + ".lib");
}

std::filesystem::path unitInterface(const Project& project, const Profile& profile, const Target& target, const BuildUnit& unit) {
    std::filesystem::path out = unitOutput(project, profile, target, unit);
    // bobc drops the "lib" only when the module's own name follows it.
    if (target.linux && out.stem() == std::filesystem::u8path("lib" + unit.unit.name)) {
        return out.parent_path() / std::filesystem::u8path(unit.unit.name + ".bobi");
    }
    return out.replace_extension(".bobi");
}

std::filesystem::path findLinuxRuntime(const Project& project, const std::filesystem::path& bobc, std::string& looked) {
    std::vector<std::filesystem::path> folders{project.linuxRuntime};
    if (project.linuxRuntime.empty()) {
        // <root>/out/build/x64-release/bin/bobc.exe
        folders = {bobc.parent_path(), bobc.parent_path().parent_path().parent_path() / "linux-release" / "lib"};
    }
    looked.clear();
    for (const std::filesystem::path& folder : folders) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(folder / "libbobrt.a", ec)) {
            return folder;
        }
        looked += (looked.empty() ? "" : ", ") + folder.u8string();
    }
    return {};
}

bool hasLinuxDebugInfo(const Project& project, const std::filesystem::path& bobc) {
    std::string looked;
    const std::filesystem::path runtime = findLinuxRuntime(project, bobc, looked);
    std::error_code ec;
    return !runtime.empty() && std::filesystem::is_regular_file(runtime / "bobDebug.py", ec);
}

std::vector<std::string> bobcCommand(const Project& project, const std::filesystem::path& bobc, const Profile& profile,
                                     const Target& target, const BuildUnit& unit) {
    if (const Target* dll = unit.isMain ? nullptr : project.dllFor(target, unit.unit)) {
        return bobcCommand(project, bobc, profile, *dll, BuildUnit{unit.unit, true});
    }
    std::vector<std::string> args{bobc.u8string(), unit.unit.file.u8string(), "-o", unitOutput(project, profile, target, unit).u8string()};
    if (target.linux) {
        std::string looked;
        args.push_back("--target=linux");
        args.push_back("--runtime-dir=" + findLinuxRuntime(project, bobc, looked).u8string());
    }
    if (unit.isMain) {
        switch (target.kind) {
        case TargetKind::Windows: args.push_back("--subsystem=windows"); break;
        case TargetKind::Uefi: args.push_back("--profile=uefi"); break;
        case TargetKind::Freestanding:
            args.push_back("--profile=freestanding");
            args.push_back("--entry=" + target.entry);
            break;
        case TargetKind::Dll: args.push_back("--dll"); break;
        case TargetKind::BobDll: args.push_back("--dll=bob"); break;
        default: break;
        }
    }
    args.push_back("--module-path=" + project.moduleDir(profile.name, target).u8string());
    for (const std::filesystem::path& folder : project.moduleFolders) {
        args.push_back("--module-path=" + folder.u8string());
    }
    const bool takesG = !target.linux || hasLinuxDebugInfo(project, bobc);
    for (const std::string& flag : profile.flags) {
        if (takesG || flag != "-g") {
            args.push_back(flag);
        }
    }
    args.insert(args.end(), target.flags.begin(), target.flags.end());
    return args;
}

std::filesystem::path findBobc(const Project& project, const std::filesystem::path& bobRootOption, std::string& looked) {
    if (!project.bobc.empty()) {
        looked = project.bobc.u8string() + " (bob.json5 \"bobc\")";
        return project.bobc;
    }
    looked.clear();
    std::vector<std::filesystem::path> roots;
    if (!bobRootOption.empty()) {
        roots.push_back(bobRootOption);
    }
    if (const std::string env = text::getEnv("BOB_ROOT"); !env.empty()) {
        roots.push_back(std::filesystem::u8path(env));
    }
    for (const std::filesystem::path& root : roots) {
        for (const char* build : {"x64-release", "x64-debug"}) {
            const std::filesystem::path candidate = root / "out" / "build" / build / "bin" / "bobc.exe";
            looked += (looked.empty() ? "" : ", ") + candidate.u8string();
            std::error_code ec;
            if (std::filesystem::exists(candidate, ec)) {
                return candidate;
            }
        }
    }
    looked += std::string(looked.empty() ? "" : ", ") + "PATH";
    return findOnPath("bobc", currentEnvironment());
}

bool hasSourcesWithoutProject(const std::filesystem::path& folder) {
    std::error_code ec;
    if (folder.empty() || std::filesystem::exists(folder / Project::kFile, ec)) {
        return false;
    }
    return !bobFiles(folder, 1).empty();
}

std::string draftProject(const std::filesystem::path& folder) {
    std::vector<std::pair<std::string, std::string>> programs;   // name, main (relative)
    std::set<std::string> moduleFolders;
    std::set<std::string> names;
    for (const std::filesystem::path& file : bobFiles(folder, 2000)) {
        const std::optional<Unit> unit = readUnit(file);
        if (!unit) {
            continue;
        }
        const std::string relative = file.lexically_relative(folder).generic_u8string();
        if (unit->kind == "program") {
            std::string name = unit->name.empty() ? file.stem().u8string() : unit->name;
            for (int n = 2; names.count(name) != 0; ++n) {
                name = (unit->name.empty() ? file.stem().u8string() : unit->name) + "-" + std::to_string(n);
            }
            names.insert(name);
            programs.push_back({name, relative});
        } else if (unit->kind == "module" || unit->kind == "lib") {
            const std::string dir = file.parent_path().lexically_relative(folder).generic_u8string();
            moduleFolders.insert(dir.empty() ? "." : dir);
        }
    }
    std::string out =
        "// How codetools builds this folder: one bobc per module a target imports (modules first), then the\n"
        "// target's main file. Paths are relative to this file.\n"
        "{\n"
        "  // bobc: \"C:/path/to/bobc.exe\",   // else the IDE's bob root option, then BOB_ROOT, then PATH\n";
    out += "  modules: [";
    bool first = true;
    for (const std::string& dir : moduleFolders) {
        out += (first ? "" : ", ") + quoted(dir);
        first = false;
    }
    out += "],   // folders holding module / lib sources (a target's own folder is always searched)\n";
    out += "  output: \"out/${profile}\",\n"
           "  profiles: {\n"
           "    debug: { flags: [\"-O0\", \"-g\"] },   // -g: lines, names and a PDB for the debugger\n"
           "    release: { flags: [\"-O2\"] },\n"
           "  },\n"
           "  targets: [\n";
    if (programs.empty()) {
        out += "    // no program unit found: add { name: \"app\", main: \"app.bob\" }\n";
    }
    for (const auto& [name, main] : programs) {
        out += "    { name: " + quoted(name) + ", main: " + quoted(main) + " },\n";
    }
    out += "  ],\n"
           "}\n";
    return out;
}

bool planUefiRun(const Project& project, const std::string& profile, const Target& target, const std::filesystem::path& qemuOption,
                 const std::filesystem::path& ovmfOption, UefiRun& out, std::string& error) {
    out = UefiRun{};
    const auto exists = [](const std::filesystem::path& p) {
        std::error_code ec;
        return !p.empty() && std::filesystem::is_regular_file(p, ec);
    };
    std::vector<std::string> looked;
    for (const std::filesystem::path& candidate : {project.qemu, qemuOption}) {
        if (out.qemu.empty() && !candidate.empty()) {
            looked.push_back(candidate.u8string());
            if (exists(candidate)) {
                out.qemu = candidate;
            }
        }
    }
    if (out.qemu.empty()) {
        looked.push_back("PATH");
        out.qemu = findOnPath("qemu-system-x86_64.exe", currentEnvironment());
    }
    const std::filesystem::path programFiles = "C:\\Program Files\\qemu\\qemu-system-x86_64.exe";
    if (out.qemu.empty()) {
        looked.push_back(programFiles.u8string());
        if (exists(programFiles)) {
            out.qemu = programFiles;
        }
    }
    std::string missing;
    const auto join = [](const std::vector<std::string>& items) {
        std::string s;
        for (const std::string& i : items) {
            s += (s.empty() ? "" : ", ") + i;
        }
        return s;
    };
    if (out.qemu.empty()) {
        missing = "QEMU (qemu-system-x86_64.exe; looked in " + join(looked) + ")";
    }
    looked.clear();
    for (const std::filesystem::path& candidate :
         {project.ovmf, ovmfOption, out.qemu.empty() ? std::filesystem::path() : out.qemu.parent_path() / "share" / "edk2-x86_64-code.fd"}) {
        if (out.ovmf.empty() && !candidate.empty()) {
            looked.push_back(candidate.u8string());
            if (exists(candidate)) {
                out.ovmf = candidate;
            }
        }
    }
    if (out.ovmf.empty()) {
        missing += std::string(missing.empty() ? "" : " and ") + "OVMF firmware (edk2-x86_64-code.fd" +
                   (looked.empty() ? std::string() : "; looked in " + join(looked)) + ")";
    }
    if (!missing.empty()) {
        error = "can't run " + target.name + ": no " + missing + ". Set qemu / ovmf in bob.json5 or in Options > Build > bob.";
        return false;
    }
    out.efi = project.outputOf(profile, target);
    out.esp = project.outputDir(profile) / std::filesystem::u8path(target.name + ".esp");
    out.bootFile = out.esp / "EFI" / "BOOT" / "BOOTX64.EFI";
    out.args = {"-nodefaults", "-machine", "q35", "-m", "256",
                "-drive", "if=pflash,format=raw,readonly=on,file=" + out.ovmf.u8string(),
                "-drive", "format=raw,file=fat:rw:" + out.esp.u8string(),
                "-serial", "stdio", "-display", "none",
                "-device", "isa-debug-exit,iobase=0xf4,iosize=0x04", "-no-reboot"};
    return true;
}

} // namespace build::bob
