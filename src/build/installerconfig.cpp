#include "build/installerconfig.h"

#include "build/installer.h"
#include "text.h"

#include <lex/json5_ast.h>
#include <lex/json5_edit.h>
#include <lex/json5_parser.h>
#include <mcp/json.h>

#include <cstddef>
#include <tuple>
#include <utility>
#include <vector>

namespace build {

namespace {

namespace json = lex::json5;

std::wstring quoted(const std::string& value) {
    return json::quote(text::widen(value));
}

using Members = std::vector<std::pair<std::wstring, std::string>>;

Members shortcut(const std::string& name, const std::string& program) {
    return {{L"name", name}, {L"target", program}};
}

Members fileType(const InstallerSettings& s) {
    return {{L"ext", s.extension}, {L"name", s.typeName}, {L"open", s.program}};
}

// A list with one item.
std::wstring listText(const Members& members) {
    std::wstring out;
    for (const auto& [key, value] : members) {
        out += (out.empty() ? L"[{ " : L", ") + key + L": " + quoted(value);
    }
    return out + L" }]";
}

const json::ASTNode* child(const json::ASTNode* parent, json::ASTNodeType type, const std::wstring& key = {}) {
    if (parent == nullptr) {
        return nullptr;
    }
    for (const json::ASTNodePtr& node : parent->children()) {
        if (node->type == type && node->key == key) {
            return type == json::ASTNodeType::Property ? node->valueNode() : node.get();
        }
    }
    return nullptr;
}

// `source` with the only item of the list `key` holding `members`: its values are replaced where they are, so comments
// stay. A missing or empty list becomes a new one.
std::optional<std::wstring> setItem(const std::wstring& source, const std::wstring& key, const Members& members) {
    std::wstring out = source;
    for (const auto& [name, value] : members) {
        const json::ParseResult parsed = json::parse(out);   // again: the last value moved the ones after it
        const json::ASTNode* item = child(child(parsed.root.get(), json::ASTNodeType::Property, key), json::ASTNodeType::Object);
        const json::ASTNode* old = child(item, json::ASTNodeType::Property, name);
        if (old == nullptr) {
            return json::setValue(source, {key}, listText(members));
        }
        out.replace(old->startOffset, old->endOffset - old->startOffset, quoted(value));
    }
    return out;
}

// A string member, "" when it is missing; false when it is something else.
bool readText(const json5::value& object, const char* key, std::string& out) {
    const json5::value value = mcp::jget(object, key);
    if (value.is_null()) {
        return true;
    }
    if (!value.is_string()) {
        return false;
    }
    out = value.get_c_str();
    return true;
}

// An array of at most one object that has only `keys`, all strings, into `out` (left empty for a missing or empty
// array). False: it is something else.
bool readOne(const json5::value& config, const char* key, const std::vector<const char*>& keys, std::vector<std::string>& out) {
    const json5::value list = mcp::jget(config, key);
    if (list.is_null()) {
        return true;
    }
    if (!list.is_array()) {
        return false;
    }
    std::size_t count = 0;
    for (const json5::value& item : json5::array_view(list)) {
        if (++count > 1 || !item.is_object()) {
            return false;
        }
        std::size_t members = 0;
        for (const auto [name, value] : json5::object_view(item)) {
            ++members;
        }
        for (const char* wanted : keys) {
            const json5::value value = mcp::jget(item, wanted);
            if (!value.is_string()) {
                return false;
            }
            out.push_back(value.get_c_str());
        }
        if (members != keys.size()) {
            return false;
        }
    }
    return true;
}

bool isLetterOrDigit(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

bool validId(const std::string& id) {
    bool nameStarts = true;   // every name between the dots starts with a letter or digit
    for (const char c : id) {
        if (!isLetterOrDigit(c) && (nameStarts || (c != '.' && c != '-' && c != '_'))) {
            return false;
        }
        nameStarts = c == '.';
    }
    return !nameStarts && id.size() <= 100;
}

bool validVersion(const std::string& version) {
    std::size_t numbers = 0;
    std::size_t digits = 0;
    for (const char c : version + ".") {
        if (c >= '0' && c <= '9') {
            ++digits;
        } else if (c == '.' && digits > 0 && digits <= 5) {
            ++numbers;
            digits = 0;
        } else {
            return false;
        }
    }
    return numbers == 3;
}

} // namespace

bool InstallerSettings::operator==(const InstallerSettings& o) const {
    return std::tie(id, name, publisher, version, everyone, icon, program, extension, typeName) ==
           std::tie(o.id, o.name, o.publisher, o.version, o.everyone, o.icon, o.program, o.extension, o.typeName);
}

bool readInstallerConfig(std::wstring_view source, InstallerConfig& out, std::string& error) {
    out = InstallerConfig{};
    mcp::JsonReply doc;
    if (json5::from_string(text::narrow(std::wstring(source)), doc.doc()) || !doc.doc().is_object()) {
        error = std::string(kInstallerConfig) + " has a syntax error; correct it in the editor first";
        return false;
    }
    const json5::value& root = doc.doc();
    InstallerSettings& s = out.settings;
    std::string scope;
    for (const auto& [key, value] : std::vector<std::pair<const char*, std::string*>>{
             {"id", &s.id}, {"name", &s.name}, {"publisher", &s.publisher}, {"version", &s.version}, {"icon", &s.icon}, {"scope", &scope}}) {
        if (!readText(root, key, *value)) {
            error = std::string("\"") + key + "\" in " + kInstallerConfig + " is not a text; correct it in the editor first";
            return false;
        }
    }
    s.everyone = scope == "machine";
    out.hasId = !s.id.empty();

    std::vector<std::string> link;
    out.ownShortcuts = !readOne(root, "shortcuts", {"name", "target"}, link);
    if (!out.ownShortcuts && !link.empty()) {
        out.shortcutName = link[0];
        s.program = link[1];
    }
    std::vector<std::string> type;
    out.ownFileTypes = !readOne(root, "fileTypes", {"ext", "name", "open"}, type) || (!type.empty() && (out.ownShortcuts || type[2] != s.program));
    if (!out.ownFileTypes && !type.empty()) {
        s.extension = type[0];
        s.typeName = type[1];
    }
    return true;
}

std::string checkInstallerSettings(const InstallerSettings& s) {
    if (s.id.empty()) {
        return "give the app an ID, like com.yourcompany.app";
    }
    if (!validId(s.id)) {
        return "the ID must look like com.yourcompany.app: letters, digits, - and _ in names separated by dots";
    }
    if (s.name.empty()) {
        return "give the app a name";
    }
    if (s.name.find_first_of("\\/:*?\"<>|") != std::string::npos) {
        return "the name is also the install folder's, so it can't have \\ / : * ? \" < > |";
    }
    if (s.publisher.empty()) {
        return "give the publisher: your name or your company's";
    }
    if (s.version != kBuildVersion && !validVersion(s.version)) {
        return "the version must be three numbers, like 1.2.0, or build for the one the build gives";
    }
    const std::string program = text::lower(s.program);
    if (!program.empty() && (program.size() < 5 || program.compare(program.size() - 4, 4, ".exe") != 0 || program.find(':') != std::string::npos ||
                             program[0] == '/' || program[0] == '\\')) {
        return "the program must be an .exe in the installed files, like bin/app.exe";
    }
    if (s.extension.empty() != s.typeName.empty()) {
        return s.extension.empty() ? "give the file type's extension, like .drawing" : "give the file type a name, like Drawing";
    }
    if (!s.extension.empty() && (s.extension[0] != '.' || s.extension.size() < 2)) {
        return "the extension starts with a dot, like .drawing";
    }
    if (!s.extension.empty() && s.program.empty()) {
        return "a file type needs the program that opens it";
    }
    return {};
}

std::optional<std::wstring> changeInstallerConfig(std::wstring_view source, const InstallerConfig& before, const InstallerSettings& after) {
    const InstallerSettings& old = before.settings;
    std::optional<std::wstring> changed = std::wstring(source);
    // rawValue empty: the key goes.
    const auto set = [&changed](const wchar_t* key, const std::wstring& rawValue) {
        if (changed) {
            changed = rawValue.empty() ? json::removeValue(*changed, {key}) : json::setValue(*changed, {key}, rawValue);
        }
    };
    // The list's one item; no members: the list goes.
    const auto setList = [&changed](const wchar_t* key, const Members& members) {
        if (changed) {
            changed = members.empty() ? json::removeValue(*changed, {key}) : setItem(*changed, key, members);
        }
    };
    const auto setText = [&set](const wchar_t* key, const std::string& was, const std::string& now) {
        if (was != now) {
            set(key, now.empty() ? std::wstring() : quoted(now));
        }
    };
    if (!before.hasId) {
        setText(L"id", old.id, after.id);
    }
    setText(L"name", old.name, after.name);
    setText(L"publisher", old.publisher, after.publisher);
    setText(L"version", old.version, after.version);
    setText(L"icon", old.icon, after.icon);
    if (old.everyone != after.everyone) {
        set(L"scope", after.everyone ? L"\"machine\"" : L"\"user\"");
    }
    const bool ownName = !before.shortcutName.empty() && before.shortcutName != old.name;
    const std::string shortcutName = ownName ? before.shortcutName : after.name;
    if (!before.ownShortcuts && (old.program != after.program || (!after.program.empty() && before.shortcutName != shortcutName))) {
        setList(L"shortcuts", after.program.empty() ? Members() : shortcut(shortcutName, after.program));
    }
    const bool typeChanged = old.extension != after.extension || old.typeName != after.typeName;
    if (!before.ownFileTypes && (typeChanged || (!after.extension.empty() && old.program != after.program))) {
        setList(L"fileTypes", after.extension.empty() ? Members() : fileType(after));
    }
    return changed;
}

std::wstring newInstallerConfig(const InstallerSettings& s, const std::string& shipped) {
    std::wstring out = L"// How Build > Build Installer packs this project (winstaller, https://github.com/jimcrafton/winstaller).\n{\n"
                       L"  // NEVER change the id after the first release: Windows finds the installed version by it.\n";
    out += L"  id: " + quoted(s.id) + L",\n";
    out += L"  name: " + quoted(s.name) + L",\n";
    out += L"  version: " + quoted(s.version) + (s.version == kBuildVersion ? L",   // the build's own: an install() rule writes it to <build folder>/installer/version.txt\n" : L",   // raise it for every release\n");
    out += L"  publisher: " + quoted(s.publisher) + L",\n";
    out += std::wstring(L"  scope: ") + (s.everyone ? L"\"machine\"" : L"\"user\"") + L",   // \"user\" or \"machine\" (everyone; needs an administrator)\n\n";
    if (shipped.empty()) {
        out += L"  // The files are what the install() rules in CMakeLists.txt give; the paths below are in there.\n";
    } else {
        out += L"  // Everything in this folder ships, except what \"exclude\" matches; the paths below are in there.\n";
        out += L"  source: " + quoted(shipped) + L",\n";
        out += L"  exclude: [\"installer/**\", \"**/*.pdb\", \"**/*.obj\", \"**/*.lib\", \"**/*.bobi\"],\n";
    }
    if (!s.icon.empty()) {
        out += L"  icon: " + quoted(s.icon) + L",\n";
    }
    if (!s.program.empty()) {
        out += L"  shortcuts: " + listText(shortcut(s.name, s.program)) + L",\n";
    }
    if (!s.extension.empty()) {
        out += L"  fileTypes: " + listText(fileType(s)) + L",\n";
    }
    return out + L"}\n";
}

} // namespace build
