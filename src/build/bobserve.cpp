#include "build/bobserve.h"

#include <mcp/json.h>

namespace build {

namespace {

std::size_t number(const json5::value& obj, std::string_view key) {
    const json5::value v = mcp::jget(obj, key);
    return v.is_number() && v.get<double>() > 0 ? static_cast<std::size_t>(v.get<double>()) : 0;
}

std::string text(const json5::value& obj, std::string_view key) {
    const json5::value v = mcp::jget(obj, key);
    return v.is_string() ? std::string(v.get_c_str()) : std::string();
}

BobRange rangeOf(const json5::value& v) {
    return BobRange{number(v, "line"), number(v, "column"), number(v, "endLine"), number(v, "endColumn"),
                    number(v, "offset"), number(v, "endOffset")};
}

BobProblem problemOf(const json5::value& item) {
    BobProblem problem;
    problem.range = rangeOf(mcp::jget(item, "range"));
    problem.severity = text(item, "severity");
    problem.code = text(item, "code");
    problem.message = text(item, "message");
    const json5::value fixes = mcp::jget(item, "fixes");
    if (fixes.is_array()) {
        for (const json5::value& fix : json5::array_view(fixes)) {
            problem.fixes.push_back(BobFix{rangeOf(mcp::jget(fix, "range")), text(fix, "text")});
        }
    }
    return problem;
}

// The byte offset of a 1-based line and code-point column in UTF-8 text; npos when the text is shorter.
std::size_t offsetOf(const std::string& text, std::size_t line, std::size_t column) {
    std::size_t at = 0;
    for (std::size_t l = 1; l < line; ++l) {
        at = text.find('\n', at);
        if (at == std::string::npos) {
            return std::string::npos;
        }
        ++at;
    }
    for (std::size_t c = 1; c < column; ++c) {
        if (at >= text.size() || text[at] == '\n') {
            return std::string::npos;
        }
        ++at;
        while (at < text.size() && (static_cast<unsigned char>(text[at]) & 0xC0) == 0x80) {
            ++at;
        }
    }
    return at;
}

std::string positionParams(const std::string& path, std::size_t line, std::size_t column) {
    return "{\"path\":" + mcp::jsonQuote(path) + ",\"line\":" + std::to_string(line) + ",\"column\":" + std::to_string(column) + "}";
}

std::string documentParams(const std::string& path, const std::string& text, std::int64_t version) {
    return "{\"path\":" + mcp::jsonQuote(path) + ",\"text\":" + mcp::jsonQuote(text) + ",\"version\":" + std::to_string(version) + "}";
}

std::string notification(const std::string& method, const std::string& params) {
    return "{\"method\":" + mcp::jsonQuote(method) + ",\"params\":" + params + "}";
}

} // namespace

BobServer::~BobServer() {
    stop();
}

bool BobServer::start(const std::filesystem::path& bobc, const BobServeOptions& options, DiagnosticsHandler onDiagnostics,
                      ExitHandler onExit, std::string& error) {
    stop();
    ProcessOptions run;
    run.args = {bobc.string(), "--serve"};
    for (const std::string& folder : options.modulePaths) {
        run.args.push_back("--module-path=" + folder);
    }
    if (!options.profile.empty()) {
        run.args.push_back("--profile=" + options.profile);
    }
    if (!options.entry.empty()) {
        run.args.push_back("--entry=" + options.entry);
    }
    run.input = true;
    run.lowPriority = false;   // answers while typing
    // stderr is not the protocol: bobc writes nothing there in --serve, but a crash report must not end up parsed.
    run.errorLines = [](const std::string&) {};
    {
        std::lock_guard lock(mutex_);
        onDiagnostics_ = std::move(onDiagnostics);
        onExit_ = std::move(onExit);
        running_ = true;
    }
    if (!process_.start(run, [this](const std::string& line) { onLine(line); }, [this](int code) { this->onExit(code); }, error)) {
        std::lock_guard lock(mutex_);
        running_ = false;
        return false;
    }
    return true;
}

bool BobServer::running() const {
    std::lock_guard lock(mutex_);
    return running_;
}

void BobServer::stop() {
    if (process_.running()) {
        send("{\"method\":\"exit\"}");
        process_.closeInput();
        process_.kill();
        process_.wait();
    }
    failPending();
}

bool BobServer::send(const std::string& line) {
    {
        std::lock_guard lock(mutex_);
        if (!running_) {
            return false;
        }
    }
    return process_.write(line + "\n");
}

bool BobServer::open(const std::string& path, const std::string& text, std::int64_t version, const BobServeOptions* options) {
    std::string params = documentParams(path, text, version);
    if (options != nullptr) {
        std::string paths;
        for (const std::string& folder : options->modulePaths) {
            paths += (paths.empty() ? "" : ",") + mcp::jsonQuote(folder);
        }
        params.pop_back();
        params += ",\"options\":{\"modulePaths\":[" + paths + "],\"profile\":" + mcp::jsonQuote(options->profile) +
                  ",\"entry\":" + mcp::jsonQuote(options->entry) + "}}";
    }
    return send(notification("open", params));
}

bool BobServer::change(const std::string& path, const std::string& text, std::int64_t version) {
    return send(notification("change", documentParams(path, text, version)));
}

bool BobServer::close(const std::string& path) {
    return send(notification("close", "{\"path\":" + mcp::jsonQuote(path) + "}"));
}

void BobServer::request(const std::string& method, const std::string& params, Answer answer) {
    std::int64_t id = 0;
    {
        std::lock_guard lock(mutex_);
        if (running_) {
            id = nextId_++;
            pending_[id] = answer;
        }
    }
    if (id == 0) {
        answer(false, std::string());
        return;
    }
    const std::string line = "{\"id\":" + std::to_string(id) + ",\"method\":" + mcp::jsonQuote(method) + ",\"params\":" + params + "}";
    if (!send(line)) {
        Answer taken;
        {
            std::lock_guard lock(mutex_);
            auto found = pending_.find(id);
            if (found != pending_.end()) {
                taken = std::move(found->second);
                pending_.erase(found);
            }
        }
        if (taken) {
            taken(false, std::string());
        }
    }
}

void BobServer::definition(const std::string& path, std::size_t line, std::size_t column, DefinitionHandler handler) {
    request("definition", positionParams(path, line, column), [handler](bool ok, const std::string& answer) {
        std::vector<BobLocation> locations;
        if (ok) {
            mcp::JsonReply doc;
            if (!json5::from_string(answer, doc.doc())) {
                const json5::value list = mcp::jget(mcp::jget(doc.doc(), "result"), "locations");
                if (list.is_array()) {
                    for (const json5::value& item : json5::array_view(list)) {
                        locations.push_back(BobLocation{text(item, "path"), rangeOf(mcp::jget(item, "range"))});
                    }
                }
            }
        }
        handler(ok, locations);
    });
}

void BobServer::hover(const std::string& path, std::size_t line, std::size_t column, HoverHandler handler) {
    request("hover", positionParams(path, line, column), [handler](bool ok, const std::string& answer) {
        std::optional<BobHover> hover;
        if (ok) {
            mcp::JsonReply doc;
            if (!json5::from_string(answer, doc.doc())) {
                const json5::value result = mcp::jget(doc.doc(), "result");
                if (result.is_object()) {
                    hover = BobHover{rangeOf(mcp::jget(result, "range")), text(result, "text")};
                }
            }
        }
        handler(ok, hover);
    });
}

namespace {

void outlineItems(const json5::value& list, std::vector<BobOutlineItem>& out) {
    if (!list.is_array()) {
        return;
    }
    for (const json5::value& item : json5::array_view(list)) {
        BobOutlineItem entry;
        entry.kind = text(item, "kind");
        entry.name = text(item, "name");
        entry.detail = text(item, "detail");
        entry.range = rangeOf(mcp::jget(item, "range"));
        entry.nameRange = rangeOf(mcp::jget(item, "nameRange"));
        outlineItems(mcp::jget(item, "children"), entry.children);
        out.push_back(std::move(entry));
    }
}

}

void BobServer::outline(const std::string& path, OutlineHandler handler) {
    request("outline", "{\"path\":" + mcp::jsonQuote(path) + "}", [handler](bool ok, const std::string& answer) {
        std::vector<BobOutlineItem> items;
        std::int64_t version = 0;
        if (ok) {
            mcp::JsonReply doc;
            if (!json5::from_string(answer, doc.doc())) {
                const json5::value result = mcp::jget(doc.doc(), "result");
                const json5::value stamp = mcp::jget(result, "version");
                version = stamp.is_number() ? static_cast<std::int64_t>(stamp.get<double>()) : 0;
                outlineItems(mcp::jget(result, "items"), items);
            }
        }
        handler(ok, version, items);
    });
}

namespace {

std::int64_t versionOf(const json5::value& result) {
    const json5::value stamp = mcp::jget(result, "version");
    return stamp.is_number() ? static_cast<std::int64_t>(stamp.get<double>()) : 0;
}

bool flag(const json5::value& item, const char* key) {
    const json5::value value = mcp::jget(item, key);
    return value.is_boolean() && value.get_bool();
}

BobTypeUse typeUseOf(const json5::value& item) {
    BobTypeUse use;
    use.text = text(item, "text");
    use.resolved = flag(item, "resolved");
    use.optional = flag(item, "optional");
    use.container = text(item, "container");
    use.name = text(item, "name");
    use.kind = text(item, "kind");
    use.module = text(item, "module");
    use.space = text(item, "namespace");
    if (const json5::value key = mcp::jget(item, "key"); key.is_object()) {
        use.key.push_back(typeUseOf(key));
    }
    if (const json5::value value = mcp::jget(item, "value"); value.is_object()) {
        use.value.push_back(typeUseOf(value));
    }
    if (const json5::value attributes = mcp::jget(item, "attributes"); attributes.is_array()) {
        for (const json5::value& attribute : json5::array_view(attributes)) {
            if (attribute.is_string()) {
                use.attributes.push_back(attribute.get_c_str());
            }
        }
    }
    return use;
}

BobMessage messageOf(const json5::value& item) {
    BobMessage message;
    message.selector = text(item, "selector");
    message.access = text(item, "access");
    message.classSide = text(item, "side") == "class";
    message.isAbstract = flag(item, "abstract");
    message.overrides = flag(item, "overrides");
    message.implements = flag(item, "implements");
    message.extension = flag(item, "extension");
    message.range = rangeOf(mcp::jget(item, "range"));
    message.nameRange = rangeOf(mcp::jget(item, "nameRange"));
    if (const json5::value list = mcp::jget(item, "parameters"); list.is_array()) {
        for (const json5::value& p : json5::array_view(list)) {
            message.parameters.push_back(BobParameter{text(p, "keyword"), text(p, "name"), typeUseOf(mcp::jget(p, "type"))});
        }
    }
    if (const json5::value returns = mcp::jget(item, "returnType"); returns.is_object()) {
        message.returnType = typeUseOf(returns);
    }
    return message;
}

BobType typeOf(const json5::value& item) {
    BobType type;
    type.kind = text(item, "kind");
    type.name = text(item, "name");
    type.module = text(item, "module");
    type.space = text(item, "namespace");
    type.range = rangeOf(mcp::jget(item, "range"));
    type.nameRange = rangeOf(mcp::jget(item, "nameRange"));
    if (const json5::value base = mcp::jget(item, "base"); base.is_object()) {
        type.base = typeUseOf(base);
    }
    if (const json5::value list = mcp::jget(item, "protocols"); list.is_array()) {
        for (const json5::value& protocol : json5::array_view(list)) {
            type.protocols.push_back(typeUseOf(protocol));
        }
    }
    if (const json5::value list = mcp::jget(item, "fields"); list.is_array()) {
        for (const json5::value& f : json5::array_view(list)) {
            type.fields.push_back(BobField{text(f, "name"), text(f, "access"), rangeOf(mcp::jget(f, "range")),
                                           rangeOf(mcp::jget(f, "nameRange")), typeUseOf(mcp::jget(f, "type"))});
        }
    }
    if (const json5::value list = mcp::jget(item, "messages"); list.is_array()) {
        for (const json5::value& message : json5::array_view(list)) {
            type.messages.push_back(messageOf(message));
        }
    }
    return type;
}

}

bool BobServer::parseClasses(const std::string& line, std::int64_t& version, std::vector<BobType>& out) {
    out.clear();
    mcp::JsonReply doc;
    if (json5::from_string(line, doc.doc())) {
        return false;
    }
    const json5::value result = mcp::jget(doc.doc(), "result");
    const json5::value list = mcp::jget(result, "types");
    if (!list.is_array()) {
        return false;
    }
    version = versionOf(result);
    for (const json5::value& item : json5::array_view(list)) {
        out.push_back(typeOf(item));
    }
    return true;
}

void BobServer::classes(const std::string& path, ClassesHandler handler) {
    request("classes", "{\"path\":" + mcp::jsonQuote(path) + "}", [handler](bool ok, const std::string& answer) {
        std::vector<BobType> types;
        std::int64_t version = 0;
        const bool read = ok && parseClasses(answer, version, types);
        handler(read, version, types);
    });
}

bool hasSyntaxError(const BobDiagnostics& diagnostics) {
    for (const BobProblem& problem : diagnostics.problems) {
        if (problem.severity == "error" && (problem.code.rfind("parse.", 0) == 0 || problem.code.rfind("lex.", 0) == 0)) {
            return true;
        }
    }
    return false;
}

void BobServer::complete(const std::string& path, std::size_t line, std::size_t column, CompleteHandler handler) {
    request("complete", positionParams(path, line, column), [handler](bool ok, const std::string& answer) {
        std::vector<BobCompletion> items;
        BobRange range;
        std::string receiver;
        std::int64_t version = 0;
        if (ok) {
            mcp::JsonReply doc;
            if (!json5::from_string(answer, doc.doc())) {
                const json5::value result = mcp::jget(doc.doc(), "result");
                const json5::value stamp = mcp::jget(result, "version");
                version = stamp.is_number() ? static_cast<std::int64_t>(stamp.get<double>()) : 0;
                range = rangeOf(mcp::jget(result, "range"));
                receiver = text(result, "receiver");
                const json5::value list = mcp::jget(result, "items");
                if (list.is_array()) {
                    for (const json5::value& item : json5::array_view(list)) {
                        items.push_back(BobCompletion{text(item, "name"), text(item, "kind"), text(item, "detail")});
                    }
                }
            }
        }
        handler(ok, version, range, receiver, items);
    });
}

namespace {

BobDiagnostics diagnosticsOf(const json5::value& object) {
    BobDiagnostics out;
    out.path = text(object, "path");
    out.version = versionOf(object);
    const json5::value list = mcp::jget(object, "diagnostics");
    if (list.is_array()) {
        for (const json5::value& item : json5::array_view(list)) {
            out.problems.push_back(problemOf(item));
        }
    }
    return out;
}

}

void BobServer::diagnostics(const std::string& path, DiagnosticsAnswer handler) {
    request("diagnostics", "{\"path\":" + mcp::jsonQuote(path) + "}", [handler](bool ok, const std::string& answer) {
        mcp::JsonReply doc;
        const bool read = ok && !json5::from_string(answer, doc.doc());
        handler(read, read ? diagnosticsOf(mcp::jget(doc.doc(), "result")) : BobDiagnostics{});
    });
}

bool BobServer::parseDiagnostics(const std::string& line, BobDiagnostics& out) {
    mcp::JsonReply doc;
    if (json5::from_string(line, doc.doc()) || text(doc.doc(), "method") != "diagnostics") {
        return false;
    }
    out = diagnosticsOf(mcp::jget(doc.doc(), "params"));
    return true;
}

bool BobServer::parseProblemLine(const std::string& line, std::string& path, BobProblem& out) {
    if (line.empty() || line[0] != '{') {
        return false;
    }
    mcp::JsonReply doc;
    if (json5::from_string(line, doc.doc()) || !doc.doc().is_object()) {
        return false;
    }
    path = text(doc.doc(), "path");
    if (path.empty() || text(doc.doc(), "severity").empty()) {
        return false;
    }
    out = problemOf(doc.doc());
    return true;
}

std::string textInRange(const std::string& text, const BobRange& range) {
    const std::size_t begin = offsetOf(text, range.line, range.column);
    const std::size_t end = offsetOf(text, range.endLine, range.endColumn);
    if (begin == std::string::npos || end == std::string::npos || end < begin) {
        return std::string();
    }
    return text.substr(begin, end - begin);
}

Diagnostic toDiagnostic(const std::filesystem::path& file, const BobProblem& problem, const std::string& text) {
    Diagnostic d;
    d.severity = problem.severity == "warning" ? Severity::Warning : problem.severity == "note" ? Severity::Note : Severity::Error;
    d.file = file;
    d.line = static_cast<std::uint32_t>(problem.range.line);
    d.column = static_cast<std::uint32_t>(problem.range.column);
    d.code = problem.code;
    d.message = problem.message;
    d.tool = "bobc";
    for (const BobFix& fix : problem.fixes) {
        FixIt fixIt;
        fixIt.replace = textInRange(text, fix.range);
        fixIt.with = fix.text;
        fixIt.line = static_cast<std::uint32_t>(fix.range.line);
        fixIt.column = static_cast<std::uint32_t>(fix.range.column);
        fixIt.endLine = static_cast<std::uint32_t>(fix.range.endLine);
        fixIt.endColumn = static_cast<std::uint32_t>(fix.range.endColumn);
        d.fixes.push_back(std::move(fixIt));
    }
    return d;
}

void BobServer::onLine(const std::string& line) {
    mcp::JsonReply doc;
    if (json5::from_string(line, doc.doc()) || !doc.doc().is_object()) {
        return;
    }
    const json5::value id = mcp::jget(doc.doc(), "id");
    if (id.is_number()) {
        Answer answer;
        {
            std::lock_guard lock(mutex_);
            auto found = pending_.find(static_cast<std::int64_t>(id.get<double>()));
            if (found != pending_.end()) {
                answer = std::move(found->second);
                pending_.erase(found);
            }
        }
        if (answer) {
            answer(mcp::jget(doc.doc(), "error").is_null(), line);
        }
        return;
    }
    BobDiagnostics diagnostics;
    if (parseDiagnostics(line, diagnostics)) {
        DiagnosticsHandler handler;
        {
            std::lock_guard lock(mutex_);
            handler = onDiagnostics_;
        }
        if (handler) {
            handler(diagnostics);
        }
    }
}

void BobServer::onExit(int exitCode) {
    ExitHandler handler;
    {
        std::lock_guard lock(mutex_);
        running_ = false;
        handler = onExit_;
    }
    failPending();
    if (handler) {
        handler(exitCode);
    }
}

void BobServer::failPending() {
    std::map<std::int64_t, Answer> pending;
    {
        std::lock_guard lock(mutex_);
        pending.swap(pending_);
    }
    for (auto& [id, answer] : pending) {
        answer(false, std::string());
    }
}

} // namespace build
