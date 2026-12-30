#include "build/presets.h"

#include "text.h"

#include <json5/json5.hpp>
#include <json5/json5_input.hpp>

#include <fstream>
#include <functional>
#include <memory>
#include <regex>
#include <set>
#include <sstream>
#include <tuple>

namespace build {

namespace {

json5::value get(const json5::value& obj, std::string_view key) {
    if (!obj.is_object()) {
        return json5::value(nullptr);
    }
    json5::object_view ov(obj);
    auto it = ov.find(key);
    return it == ov.end() ? json5::value(nullptr) : (*it).second;
}

std::string str(const json5::value& obj, std::string_view key) {
    const json5::value v = get(obj, key);
    return v.is_string() ? v.get_c_str() : "";
}

std::vector<std::string> strings(const json5::value& v) {
    std::vector<std::string> out;
    if (v.is_string()) {
        out.push_back(v.get_c_str());
    } else if (v.is_array()) {
        for (const json5::value& item : json5::array_view(v)) {
            if (item.is_string()) {
                out.push_back(item.get_c_str());
            }
        }
    }
    return out;
}

// What the macros stand for, on this computer or on a host.
struct Places {
    std::string sourceDir;
    std::string sourceParentDir;
    std::string sourceDirName;
    std::string fileDir;
    std::string system;
    std::function<std::optional<std::string>(const std::string&)> env;   // nullopt: the macro stays
};

std::string slashed(const std::filesystem::path& p) {
    std::string s = p.u8string();
    for (char& c : s) {
        if (c == '\\') {
            c = '/';
        }
    }
    return s;
}

Places placesHere(const std::filesystem::path& sourceDir, const std::filesystem::path& fileDir) {
    return {slashed(sourceDir), slashed(sourceDir.parent_path()), sourceDir.filename().u8string(), slashed(fileDir), "Windows",
            [](const std::string& name) { return std::optional<std::string>(text::getEnv(name)); }};
}

Places placesOn(const PresetHost& host, const std::filesystem::path& sourceDir, const std::filesystem::path& fileDir) {
    const std::string source = normalPosixPath(host.sourceDir);
    const std::size_t slash = source.rfind('/');
    return {source, source.substr(0, slash), source.substr(slash + 1), normalPosixPath(source + "/" + slashed(fileDir.lexically_relative(sourceDir))), host.system,
            [&host](const std::string& name) {
                const auto found = host.env.find(name);
                return found == host.env.end() ? std::nullopt : std::optional<std::string>(found->second);
            }};
}

std::string expandWith(const std::string& text, const Places& places, const std::string& presetName, const std::string& generator);

// One preset as written, before inheritance.
struct Raw {
    json5::value v;
    std::filesystem::path fileDir;
    bool user = false;
};

class Loader {
public:
    Loader(Presets& out, const PresetHost* host) : out_(out), host_(host) {}

    void loadFile(const std::filesystem::path& file, bool user, bool required) {
        std::error_code ec;
        const std::filesystem::path canonical = std::filesystem::weakly_canonical(file, ec);
        const std::string key = text::lower((ec ? file : canonical).u8string());
        if (!visited_.insert(key).second) {
            return;
        }
        std::ifstream in(file, std::ios::binary);
        if (!in) {
            if (required) {
                out_.errors.push_back("cannot read " + file.u8string());
            }
            return;
        }
        std::stringstream ss;
        ss << in.rdbuf();
        std::string content = ss.str();
        if (content.rfind("\xEF\xBB\xBF", 0) == 0) {
            content.erase(0, 3);
        }
        docs_.push_back(std::make_unique<json5::document>());
        json5::document& doc = *docs_.back();
        if (auto err = json5::from_string(content, doc)) {
            out_.errors.push_back(file.u8string() + ": not valid JSON (line " + std::to_string(err.line + 1) + ")");
            return;
        }
        const std::filesystem::path dir = file.parent_path();
        // Included files come first: a file may inherit from presets it includes.
        for (const std::string& inc : strings(get(doc, "include"))) {
            std::filesystem::path p = std::filesystem::u8path(expandMacros(inc, out_.sourceDir, "", "", dir));
            loadFile(p.is_absolute() ? p : dir / p, user, true);
        }
        add(get(doc, "configurePresets"), configure_, configureOrder_, dir, user);
        add(get(doc, "buildPresets"), build_, buildOrder_, dir, user);
    }

    void resolve() {
        for (const std::string& name : configureOrder_) {
            out_.configure.push_back(resolveConfigure(name));
        }
        for (const std::string& name : buildOrder_) {
            out_.build.push_back(resolveBuild(name));
        }
    }

private:
    void add(const json5::value& list, std::map<std::string, Raw>& into, std::vector<std::string>& order, const std::filesystem::path& dir, bool user) {
        if (!list.is_array()) {
            return;
        }
        for (const json5::value& p : json5::array_view(list)) {
            const std::string name = str(p, "name");
            if (name.empty()) {
                continue;
            }
            if (into.count(name) != 0) {
                out_.errors.push_back("preset \"" + name + "\" is defined twice");
                continue;
            }
            into[name] = Raw{p, dir, user};
            order.push_back(name);
        }
    }

    // A field from the preset or the first of its ancestors (inherits order, depth first) that has it.
    json5::value inherited(const std::map<std::string, Raw>& all, const std::string& name, std::string_view field, std::filesystem::path* fileDir,
                           std::set<std::string>& seen) {
        auto it = all.find(name);
        if (it == all.end() || !seen.insert(name).second) {
            return json5::value(nullptr);
        }
        const json5::value own = get(it->second.v, field);
        if (!own.is_null()) {
            if (fileDir != nullptr) {
                *fileDir = it->second.fileDir;
            }
            return own;
        }
        for (const std::string& parent : strings(get(it->second.v, "inherits"))) {
            const json5::value v = inherited(all, parent, field, fileDir, seen);
            if (!v.is_null()) {
                return v;
            }
        }
        return json5::value(nullptr);
    }

    json5::value inherited(const std::map<std::string, Raw>& all, const std::string& name, std::string_view field, std::filesystem::path* fileDir = nullptr) {
        std::set<std::string> seen;
        return inherited(all, name, field, fileDir, seen);
    }

    // cacheVariables: the preset's own win over its parents', earlier parents over later ones.
    void mergeCache(const std::string& name, std::map<std::string, std::string>& into, std::set<std::string>& seen) {
        auto it = configure_.find(name);
        if (it == configure_.end() || !seen.insert(name).second) {
            return;
        }
        const json5::value vars = get(it->second.v, "cacheVariables");
        if (vars.is_object()) {
            for (auto kv : json5::object_view(vars)) {
                const json5::value& v = kv.second;
                std::string value;
                if (v.is_string()) {
                    value = v.get_c_str();
                } else if (v.is_boolean()) {
                    value = v.get_bool() ? "TRUE" : "FALSE";
                } else if (v.is_object()) {
                    value = str(v, "value");
                } else {
                    continue;
                }
                into.emplace(kv.first, value);
            }
        }
        for (const std::string& parent : strings(get(it->second.v, "inherits"))) {
            mergeCache(parent, into, seen);
        }
    }

    bool condition(const json5::value& c, const std::string& presetName, const std::filesystem::path& fileDir) {
        if (c.is_null()) {
            return true;
        }
        if (c.is_boolean()) {
            return c.get_bool();
        }
        const Places places = host_ != nullptr ? placesOn(*host_, out_.sourceDir, fileDir) : placesHere(out_.sourceDir, fileDir);
        const auto expand = [&](const std::string& s) { return expandWith(s, places, presetName, ""); };
        const std::string type = str(c, "type");
        if (type == "const") {
            return get(c, "value").get_bool(true);
        }
        if (type == "equals" || type == "notEquals") {
            const bool eq = expand(str(c, "lhs")) == expand(str(c, "rhs"));
            return type == "equals" ? eq : !eq;
        }
        if (type == "inList" || type == "notInList") {
            const std::string s = expand(str(c, "string"));
            bool found = false;
            for (const std::string& item : strings(get(c, "list"))) {
                found = found || expand(item) == s;
            }
            return type == "inList" ? found : !found;
        }
        if (type == "matches" || type == "notMatches") {
            try {
                const bool m = std::regex_search(expand(str(c, "string")), std::regex(str(c, "regex")));
                return type == "matches" ? m : !m;
            } catch (const std::regex_error&) {
                return false;
            }
        }
        if (type == "anyOf" || type == "allOf") {
            const json5::value list = get(c, "conditions");
            bool any = false;
            bool all = true;
            if (list.is_array()) {
                for (const json5::value& item : json5::array_view(list)) {
                    const bool r = condition(item, presetName, fileDir);
                    any = any || r;
                    all = all && r;
                }
            }
            return type == "anyOf" ? any : all;
        }
        if (type == "not") {
            return !condition(get(c, "condition"), presetName, fileDir);
        }
        return true;
    }

    ConfigurePreset resolveConfigure(const std::string& name) {
        const Raw& raw = configure_.at(name);
        ConfigurePreset p;
        p.name = name;
        p.displayName = str(raw.v, "displayName");
        if (p.displayName.empty()) {
            p.displayName = name;
        }
        p.hidden = get(raw.v, "hidden").get_bool(false);
        p.user = raw.user;
        p.enabled = condition(get(raw.v, "condition"), name, raw.fileDir);
        p.generator = inherited(configure_, name, "generator").get_c_str("");
        std::filesystem::path binaryFileDir = raw.fileDir;
        const json5::value binary = inherited(configure_, name, "binaryDir", &binaryFileDir);
        if (binary.is_string()) {
            std::filesystem::path dir = std::filesystem::u8path(expandMacros(binary.get_c_str(), out_.sourceDir, name, p.generator, binaryFileDir));
            p.binaryDir = (dir.is_absolute() ? dir : out_.sourceDir / dir).lexically_normal();
            if (host_ != nullptr) {
                const Places places = placesOn(*host_, out_.sourceDir, binaryFileDir);
                const std::string there = expandWith(binary.get_c_str(), places, name, p.generator);
                p.hostBinaryDir = normalPosixPath(!there.empty() && there[0] == '/' ? there : places.sourceDir + "/" + there);
            }
        }
        std::set<std::string> seen;
        mergeCache(name, p.cacheVariables, seen);
        return p;
    }

    BuildPreset resolveBuild(const std::string& name) {
        const Raw& raw = build_.at(name);
        BuildPreset p;
        p.name = name;
        p.displayName = str(raw.v, "displayName");
        if (p.displayName.empty()) {
            p.displayName = name;
        }
        p.hidden = get(raw.v, "hidden").get_bool(false);
        p.user = raw.user;
        p.enabled = condition(get(raw.v, "condition"), name, raw.fileDir);
        p.configurePreset = inherited(build_, name, "configurePreset").get_c_str("");
        p.configuration = inherited(build_, name, "configuration").get_c_str("");
        p.targets = strings(inherited(build_, name, "targets"));
        return p;
    }

    Presets& out_;
    const PresetHost* host_ = nullptr;
    std::vector<std::unique_ptr<json5::document>> docs_;   // the Raw values point into these
    std::set<std::string> visited_;
    std::map<std::string, Raw> configure_;
    std::map<std::string, Raw> build_;
    std::vector<std::string> configureOrder_;
    std::vector<std::string> buildOrder_;
};

} // namespace

bool ConfigurePreset::needsDevEnvironment() const {
    return generator.find("Visual Studio") == std::string::npos;
}

bool ConfigurePreset::writesCompileCommands() const {
    auto it = cacheVariables.find("CMAKE_EXPORT_COMPILE_COMMANDS");
    if (it != cacheVariables.end()) {
        const std::string v = text::lower(it->second);
        if (v == "off" || v == "false" || v == "0" || v == "no") {
            return false;
        }
    }
    return generator.find("Ninja") != std::string::npos || generator.find("Makefiles") != std::string::npos;
}

const ConfigurePreset* Presets::findConfigure(const std::string& name) const {
    for (const ConfigurePreset& p : configure) {
        if (p.name == name) {
            return &p;
        }
    }
    return nullptr;
}

const BuildPreset* Presets::findBuild(const std::string& name) const {
    for (const BuildPreset& p : build) {
        if (p.name == name) {
            return &p;
        }
    }
    return nullptr;
}

std::vector<BuildChoice> Presets::choices() const {
    std::vector<BuildChoice> out;
    std::set<std::string> covered;
    for (const BuildPreset& b : build) {
        const ConfigurePreset* c = findConfigure(b.configurePreset);
        if (b.hidden || !b.enabled || c == nullptr || !c->enabled) {
            continue;
        }
        out.push_back({b.name, b.displayName, b.configurePreset, b.name});
        covered.insert(b.configurePreset);
    }
    for (const ConfigurePreset& c : configure) {
        if (!c.hidden && c.enabled && covered.count(c.name) == 0) {
            out.push_back({c.name, c.displayName, c.name, ""});
        }
    }
    return out;
}

std::optional<BuildChoice> Presets::choice(const std::string& id) const {
    for (const BuildChoice& c : choices()) {
        if (c.id == id) {
            return c;
        }
    }
    return std::nullopt;
}

Presets loadPresets(const std::filesystem::path& sourceDir, const PresetHost* host) {
    Presets out;
    out.sourceDir = sourceDir;
    Loader loader(out, host);
    loader.loadFile(sourceDir / "CMakePresets.json", false, false);
    loader.loadFile(sourceDir / "CMakeUserPresets.json", true, false);
    loader.resolve();
    std::error_code ec;
    if (out.configure.empty() && out.errors.empty() && !std::filesystem::exists(sourceDir / "CMakePresets.json", ec) &&
        !std::filesystem::exists(sourceDir / "CMakeUserPresets.json", ec) && std::filesystem::exists(sourceDir / "CMakeLists.txt", ec)) {
        for (const auto& [name, display, type] : {std::tuple<const char*, const char*, const char*>{"default-debug", "Debug (default)", "Debug"},
                                                  {"default-release", "Release (default)", "RelWithDebInfo"}}) {
            ConfigurePreset p;
            p.name = name;
            p.displayName = display;
            p.generator = "Ninja";
            p.binaryDir = (sourceDir / "out" / "build" / name).lexically_normal();
            p.hostBinaryDir = host != nullptr ? normalPosixPath(host->sourceDir + "/out/build/" + name) : std::string();
            p.cacheVariables["CMAKE_BUILD_TYPE"] = type;
            p.builtIn = true;
            out.configure.push_back(std::move(p));
        }
    }
    return out;
}

std::string expandMacros(const std::string& text, const std::filesystem::path& sourceDir, const std::string& presetName,
                         const std::string& generator, const std::filesystem::path& fileDir) {
    return expandWith(text, placesHere(sourceDir, fileDir), presetName, generator);
}

std::string normalPosixPath(const std::string& path) {
    std::vector<std::string> parts;
    for (std::size_t at = 0; at < path.size();) {
        const std::size_t end = path.find('/', at) == std::string::npos ? path.size() : path.find('/', at);
        const std::string part = path.substr(at, end - at);
        if (part == ".." && !parts.empty()) {
            parts.pop_back();
        } else if (!part.empty() && part != "." && part != "..") {
            parts.push_back(part);
        }
        at = end + 1;
    }
    std::string out;
    for (const std::string& part : parts) {
        out += "/" + part;
    }
    return out.empty() ? "/" : out;
}

namespace {

std::string expandWith(const std::string& text, const Places& places, const std::string& presetName, const std::string& generator) {
    std::string out;
    size_t i = 0;
    while (i < text.size()) {
        if (text[i] != '$') {
            out += text[i++];
            continue;
        }
        const size_t open = text.find('{', i);
        const size_t close = open == std::string::npos ? std::string::npos : text.find('}', open);
        if (close == std::string::npos) {
            out += text.substr(i);
            break;
        }
        const std::string ns = text.substr(i + 1, open - i - 1);   // "" for ${x}, "env" for $env{x}
        const std::string name = text.substr(open + 1, close - open - 1);
        const std::string whole = text.substr(i, close - i + 1);
        std::string value = whole;
        if (ns.empty()) {
            if (name == "sourceDir") {
                value = places.sourceDir;
            } else if (name == "sourceParentDir") {
                value = places.sourceParentDir;
            } else if (name == "sourceDirName") {
                value = places.sourceDirName;
            } else if (name == "presetName") {
                value = presetName;
            } else if (name == "generator") {
                value = generator;
            } else if (name == "hostSystemName") {
                value = places.system;
            } else if (name == "fileDir") {
                value = places.fileDir;
            } else if (name == "dollar") {
                value = "$";
            } else if (name == "pathListSep") {
                value = ";";
            }
        } else if (ns == "env" || ns == "penv") {
            value = places.env(name).value_or(whole);
        } else if (ns.find_first_of(" \t$") != std::string::npos) {
            out += text[i++];   // not a macro: a lone '$'
            continue;
        }
        out += value;
        i = close + 1;
    }
    return out;
}

} // namespace

} // namespace build
