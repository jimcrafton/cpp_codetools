#include <claudepanel/conversation.h>

#include <lex/cmake_language.h>
#include <lex/cpp_language.h>
#include <lex/json5_language.h>
#include <claudepanel/sidecar_host.h>
#include <mcp/json.h>
#include <newui/markdown.h>
#include <newui/utils.h>

#include <algorithm>
#include <cstdio>
#include <cwchar>

namespace claudepanel {

namespace {

const lex::Language* languageFor(const std::string& name) {
    for (const char* cpp : {"c", "cpp", "c++", "cxx", "cc", "h", "hpp", "hxx"}) {
        if (name == cpp) {
            return &lex::cppLanguage();
        }
    }
    if (name == "cmake") {
        return &lex::cmakeLanguage();
    }
    if (name == "json" || name == "json5" || name == "jsonc") {
        return &lex::json5Language();
    }
    return nullptr;
}

std::string fileName(const std::string& path) {
    const std::size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string str(const json5::value& object, const char* key) {
    const json5::value v = mcp::jget(object, key);
    return v.is_string() ? v.get_c_str() : std::string();
}

std::string cut(std::string text, std::size_t limit) {
    if (text.size() > limit) {
        text.resize(limit);
        text += "...";
    }
    return text;
}

void addRange(std::vector<newui::text::TextStyleRange>& ranges, std::size_t start, std::size_t length, const char* style) {
    if (length > 0) {
        ranges.push_back(newui::text::TextStyleRange{start, length, style, {}});
    }
}

// "a, b and c" from a JSON list of names.
std::string names(const json5::value& list) {
    std::vector<std::string> items;
    for (const json5::value& item : json5::array_view(list)) {
        if (item.is_string()) {
            items.push_back(item.get_c_str(""));
        }
    }
    std::string out;
    for (std::size_t i = 0; i < items.size(); ++i) {
        out += (i == 0 ? "" : (i + 1 == items.size() ? " and " : ", ")) + items[i];
    }
    return out;
}

// One designer_edit operation as the panel's row reads it.
std::string designerOperation(const json5::value& op) {
    const std::string kind = str(op, "op");
    if (kind == "add") {
        const std::string parent = str(op, "parent");
        std::string name = str(op, "name");
        return "Added " + str(op, "class") + (name.empty() ? "" : " " + name) + " to " + (parent.empty() ? "root" : parent);
    }
    if (kind == "set") {
        std::vector<std::string> keys;
        for (auto [key, value] : json5::object_view(mcp::jget(op, "properties"))) {
            (void)value;
            keys.push_back(key);
        }
        std::string list;
        for (std::size_t i = 0; i < keys.size(); ++i) {
            list += (i == 0 ? "" : (i + 1 == keys.size() ? " and " : ", ")) + keys[i];
        }
        return "Set " + list + " on " + str(op, "component");
    }
    if (kind == "delete") {
        return "Deleted " + names(mcp::jget(op, "components"));
    }
    if (kind == "move") {
        const std::string parent = str(op, "parent");
        return "Moved " + str(op, "component") + (parent.empty() ? std::string() : " to " + parent);
    }
    if (kind == "bounds") {
        return "Placed " + str(op, "component");
    }
    if (kind == "arrange") {
        const std::string what = str(op, "kind");
        const std::string verb = what == "align" ? "Aligned " : what == "distribute" ? "Spaced " : what == "matchSize" ? "Sized " : "Reordered ";
        const std::string option = str(op, "option");
        return verb + names(mcp::jget(op, "components")) + (option.empty() ? std::string() : " " + option);
    }
    if (kind == "select") {
        return "Selected " + names(mcp::jget(op, "components"));
    }
    return kind;
}

bool endsWith(const std::string& text, const std::string& end) {
    return text.size() >= end.size() && text.compare(text.size() - end.size(), end.size(), end) == 0;
}

// The last part of a qualified name.
std::string lastPart(const std::string& qualified) {
    const std::size_t colon = qualified.rfind("::");
    return colon == std::string::npos ? qualified : qualified.substr(colon + 2);
}

// class_* calls in words, from the input: what a class_edit row says until its result has the exact words.
std::string classSummary(const std::string& tool, const json5::value& in) {
    const std::string cls = str(in, "class");
    if (tool == "class_find") {
        const std::string filter = str(in, "filter");
        return filter.empty() ? "Listed the classes" : "Found classes matching \"" + cut(filter, Conversation::kMaxInputSummaryChars) + "\"";
    }
    if (tool == "class_info") {
        return "Read class " + cls;
    }
    if (tool == "class_relations") {
        return "Read the relations of " + cls;
    }
    if (tool == "diagram_edit") {
        return "Edited the diagram";
    }
    if (tool == "workspace_symbols") {
        return "Looked for the symbol " + str(in, "query");
    }
    if (tool == "search_files") {
        const std::string files = str(in, "files");
        return "Searched the files for \"" + str(in, "text") + "\"" + (files.empty() ? "" : " in " + files);
    }
    if (tool == "find_references" || tool == "rename_symbol") {
        std::string what = str(in, "name");
        const std::string path = str(in, "path");
        const std::size_t slash = path.find_last_of("\\/");
        const json5::value at = mcp::jget(in, "line");
        if (what.empty()) {
            what = "the symbol at " + (slash == std::string::npos ? path : path.substr(slash + 1)) +
                   (at.is_number() ? ":" + std::to_string(static_cast<int>(at.get<double>())) : std::string());
        }
        return tool == "find_references" ? "Found the uses of " + what : "Renamed " + what + " to " + str(in, "newName");
    }
    std::string out;
    for (const json5::value& op : json5::array_view(mcp::jget(in, "operations"))) {
        const std::string kind = str(op, "op");
        const std::string owner = lastPart(str(op, "class"));
        const std::string member = str(op, "member");
        std::string words;
        if (kind == "add_relationship") {
            const std::string target = lastPart(str(op, "to"));
            const std::string choice = str(op, "choice");
            words = choice == "inherits" ? "Made " + owner + " derive from " + target : "Added a field for " + target + " to " + owner;
        } else if (kind == "rename") {
            words = "Renamed " + (member.empty() ? owner : owner + "::" + member) + " to " + str(op, "name");
        } else if (kind == "add_field" || kind == "add_method") {
            words = std::string(kind == "add_field" ? "Added field " : "Added method ") + str(op, "declaration") + " to " + owner;
        } else if (kind == "add_class") {
            words = "Added class " + str(op, "name");
        } else {
            words = kind + (owner.empty() ? "" : " " + owner) + (member.empty() ? "" : "::" + member);
        }
        out += (out.empty() ? "" : "; ") + words;
    }
    return out.empty() ? "Edited classes" : out;
}

// The "summary" a tool's answer carries, as the sidecar passes it on (the answer's JSON, or its content blocks, maybe cut
// short); "" when it has none.
std::string resultSummary(const std::string& result) {
    mcp::JsonReply parsed;
    if (!json5::from_string(result, parsed.doc())) {
        json5::value v = parsed.doc();
        if (v.is_array()) {
            for (const json5::value& block : json5::array_view(v)) {
                const std::string text = str(block, "text");
                if (!text.empty()) {
                    return resultSummary(text);
                }
            }
        }
        return v.is_object() ? str(v, "summary") : std::string();
    }
    // Cut short: the key, plain or escaped inside the content's text.
    for (const std::string quote : {std::string("\""), std::string("\\\"")}) {
        const std::string key = quote + "summary" + quote + ":" + quote;
        const std::size_t at = result.find(key);
        if (at == std::string::npos) {
            continue;
        }
        const std::size_t start = at + key.size();
        const std::size_t end = result.find(quote, start);
        if (end != std::string::npos) {
            return result.substr(start, end - start);
        }
    }
    return std::string();
}

// designer_* calls in words ("Added Button okButton to buttonPanel"); empty for any other tool.
std::string designerSummary(const std::string& tool, const json5::value& in) {
    if (tool == "designer_edit") {
        std::string out;
        for (const json5::value& op : json5::array_view(mcp::jget(in, "operations"))) {
            out += (out.empty() ? "" : "; ") + designerOperation(op);
        }
        return out.empty() ? "Edited the design" : out;
    }
    if (tool == "designer_wire") {
        const std::string handler = str(in, "handler");
        return "Wired " + str(in, "component") + "." + str(in, "delegate") + (handler.empty() ? std::string() : " to " + handler);
    }
    if (tool == "designer_create_controller") {
        return "Created controller " + str(in, "className");
    }
    if (tool == "designer_state") {
        const std::string component = str(in, "component");
        return "Read the design" + (component.empty() ? std::string() : " of " + component);
    }
    if (tool == "designer_classes") {
        const std::string clazz = str(in, "class");
        return clazz.empty() ? "Listed the Toolbox" : "Looked up " + clazz;
    }
    return std::string();
}

} // namespace

std::string Conversation::toolSummary(const std::string& name, const std::string& inputJson, std::string& file, int& line) {
    std::string tool = name;
    if (tool.rfind("mcp__", 0) == 0) {
        const std::size_t server = tool.find("__", 5);
        if (server != std::string::npos) {
            tool = tool.substr(server + 2);
        }
    }
    mcp::JsonReply input;
    const bool parsed = !json5::from_string(inputJson, input.doc()) && input.doc().is_object();
    const json5::value& in = input.doc();
    file.clear();
    line = 0;
    if (parsed) {
        for (const char* key : {"path", "file_path", "file"}) {
            if (file.empty()) {
                file = str(in, key);
            }
        }
        const json5::value at = mcp::jget(in, "line");
        if (at.is_number()) {
            line = static_cast<int>(at.get<double>());
        }
    }
    const std::string shown = fileName(file) + (line > 0 ? ":" + std::to_string(line) : std::string());
    struct Verb {
        const char* tool;
        const char* verb;
    };
    for (const Verb& v : {Verb{"read_document", "Read"}, Verb{"Read", "Read"}, Verb{"edit_document", "Edited"}, Verb{"format_document", "Formatted"},
                          Verb{"new_file", "Created"}, Verb{"save_document", "Saved"}, Verb{"open_document", "Opened"},
                          Verb{"close_document", "Closed"}}) {
        if (tool == v.tool && !file.empty()) {
            return std::string(v.verb) + " " + shown;
        }
    }
    if (parsed && (tool.rfind("class_", 0) == 0 || tool == "diagram_edit" || tool == "find_references" || tool == "rename_symbol" ||
                   tool == "workspace_symbols" || tool == "search_files")) {
        return cut(classSummary(tool, in), kMaxInputSummaryChars * 2);
    }
    if (parsed && tool.rfind("git_", 0) == 0) {
        const std::string of = file.empty() ? std::string() : " of " + shown;
        const json5::value at = mcp::jget(in, "line");
        return tool == "git_status" ? "Read git's status"
             : tool == "git_diff"   ? (mcp::jget(in, "staged").get_bool(false) ? "Read the staged changes" : "Read the changes") + of
             : tool == "git_log"    ? "Read the log" + of
             : tool == "git_blame"  ? "Looked up who wrote " + shown + (at.is_number() ? ":" + std::to_string(static_cast<int>(at.get<double>())) : "")
                                    : "Committed: " + cut(str(in, "message").substr(0, str(in, "message").find('\n')), kMaxInputSummaryChars);
    }
    if (parsed && tool == "profile_list") {
        return "Looked at the kept profiles";
    }
    if (parsed && tool == "profile_start") {
        const std::string target = str(in, "target");
        return "Recorded a CPU profile" + (target.empty() ? std::string() : " of " + cut(target, kMaxInputSummaryChars));
    }
    if (parsed && tool == "profile_stop") {
        return "Ended the recording";
    }
    if (parsed && tool == "profile_report") {
        const std::string function = str(in, "function");
        return "Read where the time went" + (function.empty() ? std::string() : " in " + cut(function, kMaxInputSummaryChars));
    }
    if (parsed && tool.rfind("designer_", 0) == 0) {
        const std::string summary = designerSummary(tool, in);
        if (!summary.empty()) {
            return cut(summary, kMaxInputSummaryChars * 2);
        }
    }
    if (parsed && tool == "Grep") {
        return "Searched for \"" + cut(str(in, "pattern"), kMaxInputSummaryChars) + "\"" +
               (file.empty() ? std::string() : " in " + shown);
    }
    if (parsed && tool == "Glob") {
        file.clear();
        return "Listed \"" + cut(str(in, "pattern"), kMaxInputSummaryChars) + "\"";
    }
    const std::string args = parsed ? mcp::valueText(in) : inputJson;
    return tool + (args.empty() || args == "{}" ? std::string() : " " + cut(args, kMaxInputSummaryChars));
}

void Conversation::renderTool(Block& b) const {
    std::string file;
    int line = 0;
    std::string summary = toolSummary(b.name, b.input, file, line);
    // class_edit: once it is done, its answer's words ("Renamed Shape::area to surfaceArea (5 files)").
    if (b.finished && !b.failed && !b.denied && (endsWith(b.name, "class_edit") || endsWith(b.name, "rename_symbol"))) {
        const std::string exact = resultSummary(b.result);
        if (!exact.empty()) {
            summary = cut(exact, kMaxInputSummaryChars * 4);
        }
    }
    std::wstring header(1, b.expanded ? kExpanded : kCollapsed);
    header += L' ';
    header += newui::utf8ToWide(summary);
    if (!b.finished) {
        header += L' ';
        header += kRunning;
    } else {
        if (b.denied || b.failed) {
            header += std::wstring(L"  ") + kDot + (b.denied ? L" denied" : L" failed");
        }
        if (b.seconds >= 0.0 && !b.denied) {
            header += std::wstring(L"  ") + kDot + L" " + durationText(b.seconds);
        }
    }
    b.text = header;
    b.headerLength = header.size();
    addRange(b.ranges, 0, header.size(), b.failed && !b.denied ? kToolFailedStyle : kToolStyle);
    if (!file.empty()) {
        const std::wstring shown = newui::utf8ToWide(fileName(file));
        const std::size_t at = header.find(shown, 2);
        if (at != std::wstring::npos) {
            addRange(b.ranges, at, shown.size(), kFileLinkStyle);
            b.targets.push_back(Target{at, shown.size(), true, file, line});
        }
    }
    b.text += L'\n';
    if (!b.expanded) {
        return;
    }
    const std::size_t detailStart = b.text.size();
    b.text += L"    input: " + newui::utf8ToWide(cut(b.input, kMaxDetailChars)) + L"\n";
    std::wstring result = b.finished ? newui::utf8ToWide(cut(b.result, kMaxDetailChars)) : L"(still running)";
    for (std::size_t nl = result.find(L'\n'); nl != std::wstring::npos; nl = result.find(L'\n', nl + 1)) {
        result.insert(nl + 1, L"            ");
    }
    b.text += L"    result: " + result + L"\n";
    addRange(b.ranges, detailStart, b.text.size() - detailStart, kToolDetailStyle);
}

void Conversation::renderChange(Block& b) const {
    using Kind = TextDiff::Line::Kind;
    const std::wstring name = newui::utf8ToWide(fileName(b.name));
    std::wstring header(1, b.expanded ? kExpanded : kCollapsed);
    header += L" Changed ";
    const std::size_t nameAt = header.size();
    header += name + L"  " + kDot + L" +" + std::to_wstring(TextDiff::count(b.diff, Kind::Added)) + L" -" +
              std::to_wstring(TextDiff::count(b.diff, Kind::Removed));
    b.text = header + L"\n";
    b.headerLength = header.size();
    addRange(b.ranges, 0, header.size(), kToolStyle);
    addRange(b.ranges, nameAt, name.size(), kFileLinkStyle);
    b.targets.push_back(Target{nameAt, name.size(), true, b.name, static_cast<int>(TextDiff::firstChange(b.diff))});
    if (!b.expanded) {
        return;
    }
    std::size_t shown = 0;
    for (const TextDiff::Line& line : b.diff) {
        if (shown == kMaxDiffLines) {
            const std::size_t start = b.text.size();
            b.text += L"    ... " + std::to_wstring(b.diff.size() - shown) + L" more lines\n";
            addRange(b.ranges, start, b.text.size() - start, kDiffGapStyle);
            break;
        }
        ++shown;
        const std::size_t start = b.text.size();
        switch (line.kind) {
        case Kind::Gap:
            b.text += L"    ... " + std::to_wstring(line.skipped) + L" unchanged, then line " + std::to_wstring(line.newLine) + L"\n";
            addRange(b.ranges, start, b.text.size() - start, kDiffGapStyle);
            continue;
        case Kind::Added:
            b.text += L"  + ";
            break;
        case Kind::Removed:
            b.text += L"  - ";
            break;
        case Kind::Same:
            b.text += L"    ";
            break;
        }
        b.text += line.text + L"\n";
        addRange(b.ranges, start, b.text.size() - start,
                 line.kind == Kind::Added ? kDiffAddedStyle : line.kind == Kind::Removed ? kDiffRemovedStyle : kDiffSameStyle);
    }
}

void Conversation::renderContext(Block& b) const {
    std::wstring header(1, b.expanded ? kExpanded : kCollapsed);
    header += L" Context: " + newui::utf8ToWide(b.name);
    b.text = header + L"\n";
    b.headerLength = header.size();
    addRange(b.ranges, 0, header.size(), kToolStyle);
    if (!b.expanded) {
        return;
    }
    const std::size_t detailStart = b.text.size();
    b.text += b.source;   // exactly what was sent
    if (b.text.back() != L'\n') {
        b.text += L'\n';
    }
    addRange(b.ranges, detailStart, b.text.size() - detailStart, kToolDetailStyle);
}

bool Conversation::continues(std::size_t index) const {
    if (index == 0 || blocks_[index].kind != Kind::Assistant || blocks_[index - 1].kind != Kind::Tool) {
        return false;
    }
    for (std::size_t i = index; i-- > 0;) {
        if (blocks_[i].kind == Kind::User) {
            return false;
        }
        if (blocks_[i].kind == Kind::Assistant) {
            return true;
        }
    }
    return false;
}

void Conversation::render(Block& b, bool first, bool continued) const {
    b.text.clear();
    b.ranges.clear();
    b.targets.clear();
    b.headerLength = 0;
    if (b.kind == Kind::Tool) {
        renderTool(b);
        return;
    }
    if (b.kind == Kind::Change) {
        renderChange(b);
        return;
    }
    if (b.kind == Kind::Context) {
        renderContext(b);
        return;
    }
    if (b.kind == Kind::Note) {
        b.text = L"  [" + b.source + L"]\n";
        addRange(b.ranges, 0, b.text.size() - 1, kNoteStyle);
        return;
    }
    const bool user = b.kind == Kind::User;
    if (!continued) {
        if (!first) {
            b.text = L"\n";
        }
        const std::size_t headerStart = b.text.size();
        b.text += user ? L"You:" : L"Claude:";
        addRange(b.ranges, headerStart, b.text.size() - headerStart, user ? kUserHeaderStyle : kClaudeHeaderStyle);
        b.text += L'\n';
    }
    const std::size_t body = b.text.size();
    if (user) {
        b.text += b.source;
    } else {
        const newui::Markdown::Rendered md = newui::Markdown::render(newui::fromWide(b.source));
        const std::wstring mdText = newui::toWideString(md.text);   // same offsets: both are UTF-16
        b.text += mdText;
        for (const newui::text::TextStyleRange& r : md.ranges) {
            b.ranges.push_back(newui::text::TextStyleRange{body + r.start, r.length, r.style, r.annotation});
        }
        for (const newui::Markdown::Link& link : md.links) {
            b.targets.push_back(Target{body + link.start, link.length, false, link.target, 0});
        }
        for (const newui::Markdown::CodeBlock& code : md.codeBlocks) {
            const lex::Language* language = codeStyle_ != nullptr ? languageFor(code.language) : nullptr;
            if (language == nullptr) {
                continue;
            }
            lex::LexState state{};
            for (std::size_t lineStart = code.start; lineStart <= code.start + code.length;) {
                std::size_t lineEnd = mdText.find(L'\n', lineStart);
                if (lineEnd == std::wstring::npos || lineEnd > code.start + code.length) {
                    lineEnd = code.start + code.length;
                }
                lex::LexState exit{};
                for (const lex::HighlightSpan& span :
                     lex::highlightLine(*language, std::wstring_view(mdText).substr(lineStart, lineEnd - lineStart), state, &exit)) {
                    if (const char* style = codeStyle_(span.style)) {
                        addRange(b.ranges, body + lineStart + span.column, span.length, style);
                    }
                }
                state = exit;
                lineStart = lineEnd + 1;
            }
        }
    }
    if (b.text.back() != L'\n') {
        b.text += L'\n';
    }
}

std::size_t Conversation::changed(std::size_t index) {
    const std::size_t from = index < starts_.size() ? starts_[index] : text_.size();
    text_.resize(from);
    starts_.resize(index);
    for (std::size_t i = index; i < blocks_.size(); ++i) {
        render(blocks_[i], i == 0, continues(i));
        starts_.push_back(text_.size());
        text_ += blocks_[i].text;
    }
    ranges_.clear();
    for (std::size_t i = 0; i < blocks_.size(); ++i) {
        for (const newui::text::TextStyleRange& r : blocks_[i].ranges) {
            ranges_.push_back(newui::text::TextStyleRange{starts_[i] + r.start, r.length, r.style, r.annotation});
        }
    }
    return from;
}

std::size_t Conversation::append(Block block) {
    blocks_.push_back(std::move(block));
    return changed(blocks_.size() - 1);
}

std::size_t Conversation::addUser(const std::string& text) {
    replyOpen_ = false;
    Block b;
    b.kind = Kind::User;
    b.source = newui::utf8ToWide(text);
    return append(std::move(b));
}

std::size_t Conversation::appendAssistant(const std::string& delta) {
    if (delta.empty()) {
        return text_.size();
    }
    if (replyOpen_ && !blocks_.empty() && blocks_.back().kind == Kind::Assistant) {
        blocks_.back().source += newui::utf8ToWide(delta);
        return changed(blocks_.size() - 1);
    }
    replyOpen_ = true;
    Block b;
    b.kind = Kind::Assistant;
    b.source = newui::utf8ToWide(delta);
    return append(std::move(b));
}

std::size_t Conversation::endReply() {
    replyOpen_ = false;
    return text_.size();
}

std::size_t Conversation::addNote(const std::string& line) {
    replyOpen_ = false;
    Block b;
    b.kind = Kind::Note;
    b.source = newui::utf8ToWide(line);
    return append(std::move(b));
}

std::size_t Conversation::toolStarted(const std::string& id, const std::string& name, const std::string& inputJson) {
    replyOpen_ = false;
    Block b;
    b.kind = Kind::Tool;
    b.id = id;
    b.name = name;
    b.input = inputJson;
    return append(std::move(b));
}

std::size_t Conversation::addFileChange(const std::string& path, const std::wstring& before, const std::wstring& after) {
    replyOpen_ = false;
    Block b;
    b.kind = Kind::Change;
    b.name = path;
    b.diff = TextDiff::hunks(before, after);
    return append(std::move(b));
}

std::size_t Conversation::addContext(const std::string& summary, const std::string& text) {
    Block b;
    b.kind = Kind::Context;
    b.name = summary;
    b.source = newui::utf8ToWide(text);
    return append(std::move(b));
}

std::wstring Conversation::durationText(double seconds) {
    wchar_t text[32] = {};
    if (seconds < 10.0) {
        std::swprintf(text, 32, L"%.1f s", seconds);
    } else if (seconds < 60.0) {
        std::swprintf(text, 32, L"%d s", static_cast<int>(seconds + 0.5));
    } else {
        const int whole = static_cast<int>(seconds + 0.5);
        std::swprintf(text, 32, L"%d min %d s", whole / 60, whole % 60);
    }
    return text;
}

std::size_t Conversation::toolDenied(const std::string& name) {
    for (std::size_t i = blocks_.size(); i-- > 0;) {
        Block& b = blocks_[i];
        if (b.kind == Kind::Tool && b.name == name && !b.finished) {
            b.denied = true;
            return text_.size();   // shown when it finishes
        }
    }
    return text_.size();
}

std::size_t Conversation::toolFinished(const std::string& id, const std::string& result, bool failed, double seconds) {
    for (std::size_t i = blocks_.size(); i-- > 0;) {
        Block& b = blocks_[i];
        if (b.kind == Kind::Tool && b.id == id && !b.finished) {
            b.finished = true;
            b.failed = failed;
            b.seconds = seconds;
            b.result = result;
            return changed(i);
        }
    }
    return text_.size();
}

void Conversation::clear() {
    blocks_.clear();
    starts_.clear();
    text_.clear();
    ranges_.clear();
    replyOpen_ = false;
}

std::size_t Conversation::blockAt(std::size_t offset) const {
    const auto after = std::upper_bound(starts_.begin(), starts_.end(), offset);
    return after == starts_.begin() ? blocks_.size() : static_cast<std::size_t>(after - starts_.begin()) - 1;
}

Conversation::Click Conversation::click(std::size_t offset) {
    Click out;
    const std::size_t index = blockAt(offset);
    if (index >= blocks_.size()) {
        return out;
    }
    Block& b = blocks_[index];
    const std::size_t rel = offset - starts_[index];
    for (const Target& t : b.targets) {
        if (rel >= t.start && rel <= t.start + t.length) {
            out.kind = t.file ? Click::Kind::OpenFile : Click::Kind::OpenUrl;
            out.target = t.target;
            out.line = t.line;
            return out;
        }
    }
    if ((b.kind == Kind::Tool || b.kind == Kind::Change || b.kind == Kind::Context) && rel <= b.headerLength) {
        b.expanded = !b.expanded;
        out.kind = Click::Kind::Toggled;
        out.changedFrom = changed(index);
    }
    return out;
}

std::size_t Conversation::toolRowCount() const {
    return static_cast<std::size_t>(std::count_if(blocks_.begin(), blocks_.end(), [](const Block& b) { return b.kind == Kind::Tool; }));
}

namespace {

const char* kindName(int kind) {
    static constexpr const char* kNames[] = {"user", "assistant", "note", "tool", "change", "context"};
    return kind >= 0 && kind < 6 ? kNames[kind] : "note";
}

std::string quoted(const std::string& s) {
    return mcp::jsonQuote(s);
}

std::string quotedWide(const std::wstring& s) {
    return mcp::jsonQuote(newui::wideToUtf8(s));
}

std::string numberText(double value) {
    char buffer[40];
    std::snprintf(buffer, sizeof(buffer), "%.6g", value);
    return buffer;
}

} // namespace

std::string Conversation::toJson() const {
    std::string out = "[";
    for (std::size_t i = 0; i < blocks_.size(); ++i) {
        const Block& b = blocks_[i];
        out += i == 0 ? "\n" : ",\n";
        out += "{\"k\":" + quoted(kindName(static_cast<int>(b.kind))) + ",\"source\":" + quotedWide(b.source);
        if (b.kind == Kind::Tool) {
            out += ",\"id\":" + quoted(b.id) + ",\"name\":" + quoted(b.name) + ",\"input\":" + quoted(b.input) +
                   ",\"result\":" + quoted(b.result) + ",\"finished\":" + (b.finished ? "true" : "false") +
                   ",\"failed\":" + (b.failed ? "true" : "false") + ",\"denied\":" + (b.denied ? "true" : "false") +
                   ",\"seconds\":" + numberText(b.seconds);
        } else if (b.kind == Kind::Change || b.kind == Kind::Context) {
            out += ",\"name\":" + quoted(b.name);
        }
        if (b.kind == Kind::Change) {
            out += ",\"diff\":[";
            for (std::size_t n = 0; n < b.diff.size(); ++n) {
                const TextDiff::Line& line = b.diff[n];
                out += std::string(n == 0 ? "" : ",") + "[" + std::to_string(static_cast<int>(line.kind)) + "," +
                       quotedWide(line.text) + "," + std::to_string(line.oldLine) + "," + std::to_string(line.newLine) + "," +
                       std::to_string(line.skipped) + "]";
            }
            out += "]";
        }
        out += "}";
    }
    out += blocks_.empty() ? "]" : "\n]";
    return out;
}

bool Conversation::fromJson(const std::string& json) {
    mcp::JsonReply doc;
    if (json5::from_string(json, doc.doc()) || !doc.doc().is_array()) {
        return false;
    }
    std::vector<Block> blocks;
    const json5::value array = doc.doc();
    for (const json5::value& item : json5::array_view(array)) {
        if (!item.is_object()) {
            return false;
        }
        Block b;
        const std::string kind = str(item, "k");
        static constexpr std::pair<const char*, Kind> kKinds[] = {{"user", Kind::User}, {"assistant", Kind::Assistant},
                                                                  {"note", Kind::Note}, {"tool", Kind::Tool},
                                                                  {"change", Kind::Change}, {"context", Kind::Context}};
        bool known = false;
        for (const auto& [name, value] : kKinds) {
            if (kind == name) {
                b.kind = value;
                known = true;
            }
        }
        if (!known) {
            return false;
        }
        b.source = newui::utf8ToWide(str(item, "source"));
        b.id = str(item, "id");
        b.name = str(item, "name");
        b.input = str(item, "input");
        b.result = str(item, "result");
        const json5::value finished = mcp::jget(item, "finished");
        b.finished = b.kind != Kind::Tool || (finished.is_boolean() && finished.get_bool());
        const json5::value failed = mcp::jget(item, "failed");
        b.failed = failed.is_boolean() && failed.get_bool();
        const json5::value denied = mcp::jget(item, "denied");
        b.denied = denied.is_boolean() && denied.get_bool();
        const json5::value seconds = mcp::jget(item, "seconds");
        b.seconds = seconds.is_number() ? seconds.get<double>() : -1.0;
        if (b.kind == Kind::Tool && !b.finished) {
            b.finished = true;   // it ended with the IDE
            b.failed = true;
            b.result = "(the conversation was closed while this ran)";
        }
        const json5::value diff = mcp::jget(item, "diff");
        if (diff.is_array()) {
            for (const json5::value& line : json5::array_view(diff)) {
                const json5::array_view f(line);
                if (!line.is_array() || f.size() != 5) {
                    return false;
                }
                TextDiff::Line l;
                l.kind = static_cast<TextDiff::Line::Kind>(std::clamp(static_cast<int>(f[0].get<double>()), 0, 3));
                l.text = newui::utf8ToWide(f[1].is_string() ? f[1].get_c_str() : "");
                l.oldLine = static_cast<std::size_t>(f[2].get<double>());
                l.newLine = static_cast<std::size_t>(f[3].get<double>());
                l.skipped = static_cast<std::size_t>(f[4].get<double>());
                b.diff.push_back(std::move(l));
            }
        }
        blocks.push_back(std::move(b));
    }
    clear();
    blocks_ = std::move(blocks);
    starts_.assign(blocks_.size(), 0);
    if (!blocks_.empty()) {
        changed(0);
    }
    return true;
}

std::string Conversation::transcript(std::size_t maxBytes) const {
    std::string out;
    for (const Block& b : blocks_) {
        if (b.kind != Kind::User && b.kind != Kind::Assistant) {
            continue;
        }
        out += std::string(b.kind == Kind::User ? "User: " : "Claude: ") + newui::wideToUtf8(b.source) + "\n\n";
    }
    if (out.size() > maxBytes) {
        // Keep the start (what it was about) and the end (where it got to).
        const std::size_t half = maxBytes / 2;
        std::size_t headEnd = half;
        while (headEnd > 0 && (static_cast<unsigned char>(out[headEnd]) & 0xC0) == 0x80) {
            --headEnd;
        }
        std::size_t tailStart = out.size() - half;
        while (tailStart < out.size() && (static_cast<unsigned char>(out[tailStart]) & 0xC0) == 0x80) {
            ++tailStart;
        }
        out = out.substr(0, headEnd) + "\n[...]\n\n" + out.substr(tailStart);
    }
    return out;
}

} // namespace claudepanel
