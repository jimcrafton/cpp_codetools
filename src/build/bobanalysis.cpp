#include "build/bobanalysis.h"

#include <mcp/json.h>

#ifdef CPPCODETOOLS_HAS_BOB
#include <bob/tooling/version.h>
#include <bob/tooling/workspace.h>

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <utility>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <process.h>
#endif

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

}

bool parseBobProblem(const std::string& line, std::string& path, BobProblem& out) {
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

std::string frontEndIdIn(const std::string& versionLine) {
    static const std::string kLabel = "front end ";
    if (versionLine.rfind(kLabel, 0) != 0) {
        return std::string();
    }
    const std::size_t end = versionLine.find_last_not_of(" \t\r\n");
    return end < kLabel.size() ? std::string() : versionLine.substr(kLabel.size(), end + 1 - kLabel.size());
}

BobAnalysis::~BobAnalysis() {
    stop();
}

#ifdef CPPCODETOOLS_HAS_BOB

static_assert(bob::tooling::kApiVersion == 1, "bob::tooling's public headers changed incompatibly: see bob's docs/tooling.md");

namespace {

BobRange toRange(const bob::tooling::Range& r) {
    return BobRange{r.start.line, r.start.column, r.end.line, r.end.column, r.offset, r.endOffset};
}

bob::tooling::Position toPosition(std::size_t line, std::size_t column) {
    return bob::tooling::Position{static_cast<std::uint32_t>(line), static_cast<std::uint32_t>(column)};
}

bob::tooling::Options toOptions(const BobOptions& options) {
    bob::tooling::Options out;
    out.modulePaths = options.modulePaths;
    out.profile = options.profile;
    out.entry = options.entry;
    return out;
}

BobProblem toProblem(const bob::tooling::Problem& p) {
    BobProblem out;
    out.range = toRange(p.range);
    out.severity = p.severity == bob::tooling::Severity::error ? "error" : p.severity == bob::tooling::Severity::warning ? "warning" : "note";
    out.code = p.code;
    out.message = p.message;
    for (const bob::tooling::Fix& fix : p.fixes) {
        out.fixes.push_back(BobFix{toRange(fix.range), fix.text});
    }
    return out;
}

std::vector<BobOutlineItem> toOutline(const std::vector<bob::tooling::OutlineItem>& items) {
    std::vector<BobOutlineItem> out;
    out.reserve(items.size());
    for (const bob::tooling::OutlineItem& item : items) {
        out.push_back(BobOutlineItem{item.kind, item.name, item.detail, toRange(item.range), toRange(item.nameRange), toOutline(item.children)});
    }
    return out;
}

BobTypeUse toTypeUse(const bob::tooling::TypeUse& t) {
    BobTypeUse out;
    out.text = t.text;
    out.resolved = t.resolved;
    out.optional = t.optional;
    out.container = t.container;
    if (t.key != nullptr) {
        out.key.push_back(toTypeUse(*t.key));
    }
    if (t.value != nullptr) {
        out.value.push_back(toTypeUse(*t.value));
    }
    out.name = t.name;
    out.kind = t.kind;
    out.module = t.module;
    out.space = t.space;
    out.attributes = t.attributes;
    return out;
}

BobMessage toMessage(const bob::tooling::MessageItem& m) {
    BobMessage out;
    out.selector = m.selector;
    out.access = m.access;
    out.classSide = m.classSide;
    out.isAbstract = m.isAbstract;
    out.overrides = m.overrides;
    out.implements = m.implements;
    out.extension = m.isExtension;
    out.range = toRange(m.range);
    out.nameRange = toRange(m.nameRange);
    for (const bob::tooling::ParameterItem& p : m.parameters) {
        out.parameters.push_back(BobParameter{p.keyword, p.name, toTypeUse(p.type)});
    }
    if (m.returnType) {
        out.returnType = toTypeUse(*m.returnType);
    }
    return out;
}

BobType toType(const bob::tooling::TypeItem& t) {
    BobType out;
    out.kind = t.kind;
    out.name = t.name;
    out.module = t.module;
    out.space = t.space;
    out.range = toRange(t.range);
    out.nameRange = toRange(t.nameRange);
    if (t.base) {
        out.base = toTypeUse(*t.base);
    }
    for (const bob::tooling::TypeUse& p : t.protocols) {
        out.protocols.push_back(toTypeUse(p));
    }
    for (const bob::tooling::FieldItem& f : t.fields) {
        out.fields.push_back(BobField{f.name, f.access, toRange(f.range), toRange(f.nameRange), toTypeUse(f.type)});
    }
    for (const bob::tooling::MessageItem& m : t.messages) {
        out.messages.push_back(toMessage(m));
    }
    return out;
}

}

struct BobAnalysis::Worker {
    using Workspace = bob::tooling::Workspace;
    // Runs with the workspace; with null when it won't run (stopped), to answer ok == false.
    using Job = std::function<void(Workspace* workspace)>;

    std::mutex mutex;   // jobs, unchecked, stopping
    std::condition_variable wake;
    std::deque<Job> jobs;
    std::deque<std::string> unchecked;   // documents whose diagnostics are to be sent, next first
    bool stopping = false;

    std::mutex handing;   // held while a handler runs
    bool abandoned = false;

    BobOptions options;
    DiagnosticsHandler onDiagnostics;
    FailureHandler onFailure;

    void add(Job job) {
        {
            std::lock_guard lock(mutex);
            if (!stopping) {
                jobs.push_back(std::move(job));
                wake.notify_all();
                return;
            }
        }
        job(nullptr);
    }

    void hand(const std::function<void()>& call) {
        std::lock_guard lock(handing);
        if (!abandoned) {
            call();
        }
    }

    void failed(const std::string& what) {
        if (onFailure) {
            hand([&]() { onFailure(what); });
        }
    }

    // False when `work` threw: a document that isn't open says nothing, the rest goes to onFailure.
    bool guarded(const std::function<void()>& work) {
        try {
            work();
            return true;
        }
        catch (const std::out_of_range&) {
        }
        catch (const std::bad_alloc&) {
            failed("out of memory");
        }
        catch (const std::exception& e) {   // bob::tooling::InternalError: a bug in bob it noticed
            failed(e.what());
        }
        return false;
    }

    void checkLater(const std::string& path, bool first) {
        if (!onDiagnostics) {
            return;
        }
        const std::string key = Workspace::keyOf(path);
        std::lock_guard lock(mutex);
        const auto found = std::find_if(unchecked.begin(), unchecked.end(), [&key](const std::string& p) { return Workspace::keyOf(p) == key; });
        if (found != unchecked.end()) {
            if (!first) {
                return;
            }
            unchecked.erase(found);
        }
        if (first) {
            unchecked.push_front(path);
        } else {
            unchecked.push_back(path);
        }
    }

    static BobDiagnostics check(Workspace& workspace, const std::string& path) {
        BobDiagnostics out;
        out.path = path;
        for (const bob::tooling::Problem& problem : workspace.diagnostics(path)) {
            out.problems.push_back(toProblem(problem));
        }
        out.version = workspace.version(path);
        out.syntaxError = workspace.hasSyntaxError(path);
        return out;
    }

    void run() {
        Workspace workspace;
        workspace.setDefaults(toOptions(options));
        for (;;) {
            Job job;
            std::string path;
            {
                std::unique_lock lock(mutex);
                wake.wait(lock, [this]() { return stopping || !jobs.empty() || !unchecked.empty(); });
                if (stopping) {
                    return;
                }
                if (!jobs.empty()) {
                    job = std::move(jobs.front());
                    jobs.pop_front();
                } else {
                    path = std::move(unchecked.front());
                    unchecked.pop_front();
                }
            }
            if (job) {
                job(&workspace);
                continue;
            }
            BobDiagnostics found;
            if (guarded([&]() { found = check(workspace, path); })) {
                hand([&]() { onDiagnostics(found); });
            }
        }
    }

    static unsigned __stdcall entry(void* argument) {
        const std::unique_ptr<std::shared_ptr<Worker>> self(static_cast<std::shared_ptr<Worker>*>(argument));
        (*self)->guarded([&self]() { (*self)->run(); });
        return 0;
    }

    // A request: `work` fills an Answer from the workspace, `answer` hands it over.
    template <typename Answer>
    void ask(std::function<void(Workspace&, Answer&)> work, std::function<void(bool ok, const Answer&)> answer) {
        add([this, work = std::move(work), answer = std::move(answer)](Workspace* workspace) {
            Answer found{};
            if (workspace == nullptr) {
                answer(false, found);
                return;
            }
            const bool ok = guarded([&]() { work(*workspace, found); });
            if (!ok) {
                found = Answer{};
            }
            hand([&]() { answer(ok, found); });
        });
    }
};

bool BobAnalysis::available() {
    return true;
}

std::string BobAnalysis::frontEndId() {
    return bob::tooling::frontEndId();
}

bool BobAnalysis::start(const BobOptions& options, DiagnosticsHandler onDiagnostics, FailureHandler onFailure) {
    stop();
    auto worker = std::make_shared<Worker>();
    worker->options = options;
    worker->onDiagnostics = std::move(onDiagnostics);
    worker->onFailure = std::move(onFailure);
    auto argument = std::make_unique<std::shared_ptr<Worker>>(worker);
    const std::uintptr_t thread = ::_beginthreadex(nullptr, kStackBytes, &Worker::entry, argument.get(), STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (thread == 0) {
        return false;
    }
    argument.release();   // the thread's
    thread_ = reinterpret_cast<void*>(thread);
    worker_ = std::move(worker);
    return true;
}

bool BobAnalysis::running() const {
    return worker_ != nullptr;
}

void BobAnalysis::stop() {
    if (worker_ == nullptr) {
        return;
    }
    const std::shared_ptr<Worker> worker = std::move(worker_);
    worker_ = nullptr;
    std::deque<Worker::Job> dropped;
    {
        std::lock_guard lock(worker->mutex);
        worker->stopping = true;
        dropped.swap(worker->jobs);
        worker->unchecked.clear();
        worker->wake.notify_all();
    }
    const HANDLE thread = static_cast<HANDLE>(thread_);
    thread_ = nullptr;
    if (::WaitForSingleObject(thread, kStopWaitMs) != WAIT_OBJECT_0) {
        std::lock_guard lock(worker->handing);
        worker->abandoned = true;
    }
    ::CloseHandle(thread);
    for (const Worker::Job& job : dropped) {
        job(nullptr);
    }
}

void BobAnalysis::open(const std::string& path, const std::string& text, std::int64_t version, const BobOptions* options) {
    if (worker_ == nullptr) {
        return;
    }
    std::optional<bob::tooling::Options> own;
    if (options != nullptr) {
        own = toOptions(*options);
    }
    worker_->add([worker = worker_.get(), path, text, version, own](Worker::Workspace* workspace) {
        if (workspace == nullptr) {
            return;
        }
        worker->guarded([&]() {
            const std::vector<std::string> importers = workspace->open(path, text, version, own);
            worker->checkLater(path, false);
            for (const std::string& importer : importers) {
                worker->checkLater(importer, false);
            }
        });
    });
}

void BobAnalysis::change(const std::string& path, const std::string& text, std::int64_t version) {
    if (worker_ == nullptr) {
        return;
    }
    worker_->add([worker = worker_.get(), path, text, version](Worker::Workspace* workspace) {
        if (workspace == nullptr) {
            return;
        }
        worker->guarded([&]() {
            const std::vector<std::string> importers = workspace->change(path, text, version);
            for (std::size_t i = importers.size(); i-- > 0;) {
                worker->checkLater(importers[i], true);
            }
            worker->checkLater(path, true);
        });
    });
}

void BobAnalysis::close(const std::string& path) {
    if (worker_ == nullptr) {
        return;
    }
    worker_->add([worker = worker_.get(), path](Worker::Workspace* workspace) {
        if (workspace == nullptr) {
            return;
        }
        worker->guarded([&]() {
            for (const std::string& importer : workspace->close(path)) {
                worker->checkLater(importer, false);
            }
        });
    });
}

void BobAnalysis::checkFirst(const std::string& path) {
    if (worker_ == nullptr) {
        return;
    }
    worker_->add([worker = worker_.get(), path](Worker::Workspace* workspace) {
        if (workspace != nullptr) {
            worker->checkLater(path, true);
        }
    });
}

void BobAnalysis::definition(const std::string& path, std::size_t line, std::size_t column, DefinitionHandler handler) {
    using Found = std::vector<BobLocation>;
    if (worker_ == nullptr) {
        handler(false, Found{});
        return;
    }
    worker_->ask<Found>(
        [path, line, column](Worker::Workspace& workspace, Found& out) {
            for (const bob::tooling::Location& l : workspace.definition(path, toPosition(line, column))) {
                out.push_back(BobLocation{l.path, toRange(l.range)});
            }
        },
        std::move(handler));
}

void BobAnalysis::hover(const std::string& path, std::size_t line, std::size_t column, HoverHandler handler) {
    using Found = std::optional<BobHover>;
    if (worker_ == nullptr) {
        handler(false, Found{});
        return;
    }
    worker_->ask<Found>(
        [path, line, column](Worker::Workspace& workspace, Found& out) {
            if (const std::optional<bob::tooling::Hover> hover = workspace.hover(path, toPosition(line, column))) {
                out = BobHover{toRange(hover->range), hover->text};
            }
        },
        std::move(handler));
}

void BobAnalysis::outline(const std::string& path, OutlineHandler handler) {
    using Found = std::pair<std::int64_t, std::vector<BobOutlineItem>>;
    if (worker_ == nullptr) {
        handler(false, 0, {});
        return;
    }
    worker_->ask<Found>(
        [path](Worker::Workspace& workspace, Found& out) { out = {workspace.version(path), toOutline(workspace.outline(path))}; },
        [handler = std::move(handler)](bool ok, const Found& found) { handler(ok, found.first, found.second); });
}

void BobAnalysis::diagnostics(const std::string& path, DiagnosticsAnswer handler) {
    if (worker_ == nullptr) {
        handler(false, BobDiagnostics{});
        return;
    }
    worker_->ask<BobDiagnostics>(
        [path](Worker::Workspace& workspace, BobDiagnostics& out) { out = Worker::check(workspace, path); }, std::move(handler));
}

void BobAnalysis::classes(const std::string& path, ClassesHandler handler) {
    using Found = std::pair<std::int64_t, std::vector<BobType>>;
    if (worker_ == nullptr) {
        handler(false, 0, {});
        return;
    }
    worker_->ask<Found>(
        [path](Worker::Workspace& workspace, Found& out) {
            out.first = workspace.version(path);
            for (const bob::tooling::TypeItem& type : workspace.classes(path)) {
                out.second.push_back(toType(type));
            }
        },
        [handler = std::move(handler)](bool ok, const Found& found) { handler(ok, found.first, found.second); });
}

void BobAnalysis::complete(const std::string& path, std::size_t line, std::size_t column, CompleteHandler handler) {
    struct Found {
        std::int64_t version = 0;
        BobRange range;
        std::string receiver;
        std::vector<BobCompletion> items;
    };
    if (worker_ == nullptr) {
        handler(false, 0, BobRange{}, std::string(), {});
        return;
    }
    worker_->ask<Found>(
        [path, line, column](Worker::Workspace& workspace, Found& out) {
            const bob::tooling::Completions found = workspace.complete(path, toPosition(line, column));
            out.version = workspace.version(path);
            out.range = toRange(found.range);
            out.receiver = found.receiver;
            for (const bob::tooling::Completion& item : found.items) {
                out.items.push_back(BobCompletion{item.name, item.kind, item.detail});
            }
        },
        [handler = std::move(handler)](bool ok, const Found& found) { handler(ok, found.version, found.range, found.receiver, found.items); });
}

#else   // no bob checkout to build from: never runs

struct BobAnalysis::Worker {};

bool BobAnalysis::available() {
    return false;
}

std::string BobAnalysis::frontEndId() {
    return std::string();
}

bool BobAnalysis::start(const BobOptions&, DiagnosticsHandler, FailureHandler) {
    return false;
}

bool BobAnalysis::running() const {
    return false;
}

void BobAnalysis::stop() {}
void BobAnalysis::open(const std::string&, const std::string&, std::int64_t, const BobOptions*) {}
void BobAnalysis::change(const std::string&, const std::string&, std::int64_t) {}
void BobAnalysis::close(const std::string&) {}
void BobAnalysis::checkFirst(const std::string&) {}

void BobAnalysis::definition(const std::string&, std::size_t, std::size_t, DefinitionHandler handler) {
    handler(false, {});
}

void BobAnalysis::hover(const std::string&, std::size_t, std::size_t, HoverHandler handler) {
    handler(false, std::nullopt);
}

void BobAnalysis::outline(const std::string&, OutlineHandler handler) {
    handler(false, 0, {});
}

void BobAnalysis::diagnostics(const std::string&, DiagnosticsAnswer handler) {
    handler(false, BobDiagnostics{});
}

void BobAnalysis::classes(const std::string&, ClassesHandler handler) {
    handler(false, 0, {});
}

void BobAnalysis::complete(const std::string&, std::size_t, std::size_t, CompleteHandler handler) {
    handler(false, 0, BobRange{}, std::string(), {});
}

#endif

} // namespace build
