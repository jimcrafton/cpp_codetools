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
    return BobRange{number(v, "line"), number(v, "column"), number(v, "endLine"), number(v, "endColumn")};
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

bool BobServer::parseDiagnostics(const std::string& line, BobDiagnostics& out) {
    mcp::JsonReply doc;
    if (json5::from_string(line, doc.doc()) || text(doc.doc(), "method") != "diagnostics") {
        return false;
    }
    const json5::value params = mcp::jget(doc.doc(), "params");
    out = BobDiagnostics{};
    out.path = text(params, "path");
    const json5::value version = mcp::jget(params, "version");
    out.version = version.is_number() ? static_cast<std::int64_t>(version.get<double>()) : 0;
    const json5::value list = mcp::jget(params, "diagnostics");
    if (list.is_array()) {
        for (const json5::value& item : json5::array_view(list)) {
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
            out.problems.push_back(std::move(problem));
        }
    }
    return true;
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
