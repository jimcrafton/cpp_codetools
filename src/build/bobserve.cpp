#include "build/bobserve.h"

#include "bobjson.h"

namespace build {

using bobjson::number;
using bobjson::problemOf;
using bobjson::rangeOf;
using bobjson::text;

bool hasSyntaxError(const BobDiagnostics& diagnostics) {
    for (const BobProblem& problem : diagnostics.problems) {
        if (problem.severity == "error" && (problem.code.rfind("parse.", 0) == 0 || problem.code.rfind("lex.", 0) == 0)) {
            return true;
        }
    }
    return false;
}

namespace {

std::string positionParams(const std::string& path, std::size_t line, std::size_t column) {
    return "{\"path\":" + mcp::jsonQuote(path) + ",\"line\":" + std::to_string(line) + ",\"column\":" + std::to_string(column) + "}";
}

std::string documentParams(const std::string& path, const std::string& text, std::int64_t version) {
    return "{\"path\":" + mcp::jsonQuote(path) + ",\"text\":" + mcp::jsonQuote(text) + ",\"version\":" + std::to_string(version) + "}";
}

std::string pathParams(const std::string& path) {
    return "{\"path\":" + mcp::jsonQuote(path) + "}";
}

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
    out.syntaxError = hasSyntaxError(out);
    return out;
}

} // namespace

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

bool BobServer::parseDiagnostics(const std::string& line, BobDiagnostics& out) {
    mcp::JsonReply doc;
    if (json5::from_string(line, doc.doc()) || text(doc.doc(), "method") != "diagnostics") {
        return false;
    }
    out = diagnosticsOf(mcp::jget(doc.doc(), "params"));
    return true;
}

std::unique_ptr<BobFrontEnd> makeBobFrontEnd(bool separateProcess, const std::filesystem::path& bobc) {
    if (separateProcess) {
        return std::make_unique<BobServer>(bobc);
    }
    return std::make_unique<BobAnalysis>();
}

BobServer::~BobServer() {
    stop();
}

bool BobServer::start(const BobOptions& options, DiagnosticsHandler onDiagnostics, BobContainment containment, std::string& error) {
    stop();
    ProcessOptions run;
    run.args = {bobc_.u8string(), "--serve"};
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
        containment_ = std::move(containment);
        sent_.clear();
        outgoing_.clear();
        versions_.clear();
        stopping_ = false;
        tooLong_ = false;
        alive_ = true;
    }
    if (!process_.start(run, [this](const std::string& line) { onLine(line); }, [this](int code) { this->onExit(code); }, error)) {
        std::lock_guard lock(mutex_);
        alive_ = false;
        return false;
    }
    started_ = true;
    watcher_ = std::thread([this]() { watch(); });
    writer_ = std::thread([this]() { writeLoop(); });
    // Unanswered when bobc can't run at all, which is then no document's fault.
    request("shutdown", std::string(), "{}", [](bool, const std::string&) {});
    return true;
}

void BobServer::stop() {
    if (!started_) {
        return;
    }
    started_ = false;
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
        wake_.notify_all();
    }
    watcher_.join();
    process_.kill();   // also ends a write that waits for it
    writer_.join();
    process_.closeInput();
    process_.wait();   // onExit() has answered what waited
}

void BobServer::send(const std::string& lines) {
    std::lock_guard lock(mutex_);
    outgoing_.push_back(lines);
    wake_.notify_all();
}

void BobServer::writeLoop() {
    std::unique_lock lock(mutex_);
    for (;;) {
        wake_.wait(lock, [this]() { return stopping_ || !alive_ || !outgoing_.empty(); });
        if (stopping_ || !alive_) {
            return;
        }
        const std::string lines = std::move(outgoing_.front());
        outgoing_.pop_front();
        lock.unlock();
        process_.write(lines);   // when that fails the process is ending: onExit() answers
        lock.lock();
    }
}

void BobServer::request(const std::string& method, const std::string& path, const std::string& params, Answer answer) {
    std::int64_t id = 0;
    {
        std::lock_guard lock(mutex_);
        if (alive_) {
            id = nextId_++;
            if (sent_.empty()) {
                since_ = std::chrono::steady_clock::now();
            }
            const auto version = versions_.find(path);
            sent_.push_back(Sent{id, method, path, version != versions_.end() ? version->second : 0, std::move(answer)});
        }
    }
    if (id == 0) {
        answer(false, std::string());
        return;
    }
    send("{\"id\":" + std::to_string(id) + ",\"method\":" + mcp::jsonQuote(method) + ",\"params\":" + params + "}\n");
}

void BobServer::notify(const std::string& method, const std::string& path, const std::string& params, std::int64_t version) {
    std::int64_t id = 0;
    {
        std::lock_guard lock(mutex_);
        if (!alive_) {
            return;
        }
        versions_[path] = version;
        id = nextId_++;
        if (sent_.empty()) {
            since_ = std::chrono::steady_clock::now();
        }
        sent_.push_back(Sent{id, method, path, version, nullptr});
    }
    send("{\"method\":" + mcp::jsonQuote(method) + ",\"params\":" + params + "}\n" +
         "{\"id\":" + std::to_string(id) + ",\"method\":\"shutdown\",\"params\":{}}\n");   // does nothing but answer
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
            const std::int64_t wanted = static_cast<std::int64_t>(id.get<double>());
            if (sent_.empty() || sent_.front().id != wanted) {
                return;   // they are answered in order
            }
            answer = std::move(sent_.front().answer);
            sent_.pop_front();
            since_ = std::chrono::steady_clock::now();
        }
        if (answer) {
            answer(mcp::jget(doc.doc(), "error").is_null(), line);
        }
        return;
    }
    BobDiagnostics diagnostics;
    if (onDiagnostics_ && parseDiagnostics(line, diagnostics)) {
        onDiagnostics_(diagnostics);
    }
}

void BobServer::onExit(int exitCode) {
    std::deque<Sent> unanswered;
    BobFault fault;
    bool expected = false;
    {
        std::lock_guard lock(mutex_);
        alive_ = false;
        expected = stopping_;
        unanswered.swap(sent_);
        wake_.notify_all();
        fault.kind = tooLong_ ? BobFault::Kind::TimeLimit : BobFault::Kind::ProcessEnded;
        fault.what = tooLong_ ? "no answer after " + std::to_string(containment_.timeLimit.count() / 1000) + " s"
                              : "bobc --serve ended with exit code " + std::to_string(exitCode);
    }
    if (!unanswered.empty()) {
        fault.request = unanswered.front().request;
        fault.path = unanswered.front().path;
        fault.version = unanswered.front().version;
    }
    for (const Sent& sent : unanswered) {
        if (sent.answer) {
            sent.answer(false, std::string());
        }
    }
    if (!expected && containment_.onFault) {
        containment_.onFault(fault);
    }
}

// Ends the process when one message takes too long; onExit() says so.
void BobServer::watch() {
    std::unique_lock lock(mutex_);
    const auto limit = containment_.timeLimit;
    if (limit.count() <= 0) {
        return;
    }
    while (!stopping_ && alive_) {
        const auto now = std::chrono::steady_clock::now();
        if (!sent_.empty() && now - since_ >= limit) {
            tooLong_ = true;
            lock.unlock();
            process_.kill();
            return;
        }
        // One that is begun meanwhile can't reach its limit before this looks again.
        wake_.wait_until(lock, sent_.empty() ? now + limit : since_ + limit);
    }
}

void BobServer::open(const std::string& path, const std::string& text, std::int64_t version, const BobOptions* options) {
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
    notify("open", path, params, version);
}

void BobServer::change(const std::string& path, const std::string& text, std::int64_t version) {
    notify("change", path, documentParams(path, text, version), version);
}

void BobServer::close(const std::string& path) {
    notify("close", path, pathParams(path), 0);
}

void BobServer::checkFirst(const std::string& path) {
    diagnostics(path, [this](bool ok, const BobDiagnostics& found) {
        if (ok && onDiagnostics_) {
            onDiagnostics_(found);
        }
    });
}

void BobServer::definition(const std::string& path, std::size_t line, std::size_t column, DefinitionHandler handler) {
    request("definition", path, positionParams(path, line, column), [handler](bool ok, const std::string& answer) {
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
    request("hover", path, positionParams(path, line, column), [handler](bool ok, const std::string& answer) {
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

void BobServer::outline(const std::string& path, OutlineHandler handler) {
    request("outline", path, pathParams(path), [handler](bool ok, const std::string& answer) {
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

void BobServer::semanticTokens(const std::string& path, TokensHandler handler) {
    request("semanticTokens", path, pathParams(path), [handler](bool ok, const std::string& answer) {
        std::vector<BobToken> tokens;
        std::int64_t version = 0;
        if (ok) {
            mcp::JsonReply doc;
            if (!json5::from_string(answer, doc.doc())) {
                const json5::value result = mcp::jget(doc.doc(), "result");
                const json5::value stamp = mcp::jget(result, "version");
                version = stamp.is_number() ? static_cast<std::int64_t>(stamp.get<double>()) : 0;
                if (const json5::value list = mcp::jget(result, "tokens"); list.is_array()) {
                    for (const json5::value& item : json5::array_view(list)) {
                        const BobRange range = rangeOf(mcp::jget(item, "range"));
                        BobToken token{range.offset, range.endOffset, text(item, "kind")};
                        if (const json5::value modifiers = mcp::jget(item, "modifiers"); modifiers.is_array()) {
                            for (const json5::value& modifier : json5::array_view(modifiers)) {
                                const std::string name = modifier.is_string() ? modifier.get_c_str() : "";
                                token.isDeclaration = token.isDeclaration || name == "declaration";
                                token.isReadonly = token.isReadonly || name == "readonly";
                                token.isMutating = token.isMutating || name == "mutating";
                                token.isAbstract = token.isAbstract || name == "abstract";
                            }
                        }
                        tokens.push_back(std::move(token));
                    }
                }
            }
        }
        handler(ok, version, tokens);
    });
}

void BobServer::classes(const std::string& path, ClassesHandler handler) {
    request("classes", path, pathParams(path), [handler](bool ok, const std::string& answer) {
        std::vector<BobType> types;
        std::int64_t version = 0;
        const bool read = ok && parseClasses(answer, version, types);
        handler(read, version, types);
    });
}

void BobServer::complete(const std::string& path, std::size_t line, std::size_t column, CompleteHandler handler) {
    request("complete", path, positionParams(path, line, column), [handler](bool ok, const std::string& answer) {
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

void BobServer::diagnostics(const std::string& path, DiagnosticsAnswer handler) {
    request("diagnostics", path, pathParams(path), [handler](bool ok, const std::string& answer) {
        mcp::JsonReply doc;
        const bool read = ok && !json5::from_string(answer, doc.doc());
        handler(read, read ? diagnosticsOf(mcp::jget(doc.doc(), "result")) : BobDiagnostics{});
    });
}

void BobServer::references(const std::string& path, std::size_t line, std::size_t column, ReferencesHandler handler) {
    std::string params = positionParams(path, line, column);
    params.pop_back();
    params += ",\"includeDeclaration\":true}";
    request("references", path, params, [handler](bool ok, const std::string& answer) {
        BobReferences found;
        mcp::JsonReply doc;
        ok = ok && !json5::from_string(answer, doc.doc());
        if (ok) {
            const json5::value result = mcp::jget(doc.doc(), "result");
            const json5::value list = mcp::jget(result, "references");
            if (list.is_array()) {
                for (const json5::value& item : json5::array_view(list)) {
                    BobReference use{text(item, "path"), rangeOf(mcp::jget(item, "range")), text(item, "kind"), {}, mcp::jget(item, "implied").get_bool(false)};
                    const json5::value parts = mcp::jget(item, "parts");
                    if (parts.is_array()) {
                        for (const json5::value& part : json5::array_view(parts)) {
                            use.parts.push_back(rangeOf(part));
                        }
                    }
                    found.references.push_back(std::move(use));
                }
            }
            found.notSearched = bobjson::textsOf(mcp::jget(result, "notSearched"));
            found.notAnalyzed = bobjson::textsOf(mcp::jget(result, "notAnalyzed"));
        }
        handler(ok, found);
    });
}

void BobServer::prepareRename(const std::string& path, std::size_t line, std::size_t column, PrepareRenameHandler handler) {
    request("prepareRename", path, positionParams(path, line, column), [handler](bool ok, const std::string& answer) {
        BobPrepareRename prepared;
        mcp::JsonReply doc;
        ok = ok && !json5::from_string(answer, doc.doc());
        if (ok) {
            const json5::value result = mcp::jget(doc.doc(), "result");
            prepared.range = rangeOf(mcp::jget(result, "range"));
            prepared.placeholder = text(result, "placeholder");
            prepared.refusal = bobjson::refusalOf(result);
        }
        handler(ok, prepared);
    });
}

void BobServer::rename(const std::string& path, std::size_t line, std::size_t column, const std::string& newName, RenameHandler handler) {
    std::string params = positionParams(path, line, column);
    params.pop_back();
    params += ",\"newName\":" + mcp::jsonQuote(newName) + "}";
    request("rename", path, params, [handler](bool ok, const std::string& answer) {
        BobRename renamed;
        mcp::JsonReply doc;
        ok = ok && !json5::from_string(answer, doc.doc());
        if (ok) {
            const json5::value result = mcp::jget(doc.doc(), "result");
            const json5::value files = mcp::jget(result, "files");
            if (files.is_array()) {
                for (const json5::value& item : json5::array_view(files)) {
                    const json5::value stamp = mcp::jget(item, "version");
                    BobFileEdits file{text(item, "path"), stamp.is_number() ? static_cast<std::int64_t>(stamp.get<double>()) : 0, {}};
                    const json5::value edits = mcp::jget(item, "edits");
                    if (edits.is_array()) {
                        for (const json5::value& edit : json5::array_view(edits)) {
                            file.edits.push_back(BobFix{rangeOf(mcp::jget(edit, "range")), text(edit, "newText")});
                        }
                    }
                    renamed.files.push_back(std::move(file));
                }
            }
            renamed.refusal = bobjson::refusalOf(result);
        }
        handler(ok, renamed);
    });
}

} // namespace build
