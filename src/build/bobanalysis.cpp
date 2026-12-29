#include "build/bobanalysis.h"

#include "bobjson.h"

#ifdef CPPCODETOOLS_HAS_BOB
#include <bob/tooling/internalError.h>
#include <bob/tooling/version.h>
#include <bob/tooling/workspace.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <fstream>
#include <map>
#include <mutex>
#include <utility>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbghelp.h>
#include <process.h>
#endif

namespace build {

namespace {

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
    path = bobjson::text(doc.doc(), "path");
    if (path.empty() || bobjson::text(doc.doc(), "severity").empty()) {
        return false;
    }
    out = bobjson::problemOf(doc.doc());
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

// bob counts code points, a FixIt UTF-16 units: the same but for characters outside the BMP before it on the line.
static std::uint32_t utf16Column(const std::string& text, std::size_t line, std::size_t column) {
    const std::size_t end = offsetOf(text, line, column);
    std::size_t units = column;
    for (std::size_t at = end == std::string::npos ? 0 : end; at > 0 && text[at - 1] != '\n'; --at) {
        units += static_cast<unsigned char>(text[at - 1]) >= 0xF0 ? 1 : 0;
    }
    return static_cast<std::uint32_t>(units);
}

// The lines a range is on, without the last one's break.
static std::string linesOf(const std::string& text, const BobRange& range) {
    const std::size_t begin = offsetOf(text, range.line, 1);
    const std::size_t end = offsetOf(text, range.endLine, range.endColumn);
    if (begin == std::string::npos || end == std::string::npos || end < begin) {
        return std::string();
    }
    const std::size_t lineEnd = text.find_first_of("\r\n", end);
    return text.substr(begin, lineEnd == std::string::npos ? std::string::npos : lineEnd - begin);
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
        fixIt.column = utf16Column(text, fix.range.line, fix.range.column);
        fixIt.context = linesOf(text, fix.range);
        fixIt.endLine = static_cast<std::uint32_t>(fix.range.endLine);
        fixIt.endColumn = utf16Column(text, fix.range.endLine, fix.range.endColumn);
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

bool BobAnalysis::start(const BobOptions& options, DiagnosticsHandler onDiagnostics) {
    std::string error;
    return start(options, std::move(onDiagnostics), BobContainment{}, error);
}

#ifdef CPPCODETOOLS_HAS_BOB

static_assert(bob::tooling::kApiVersion == 1, "bob::tooling's public headers changed incompatibly: see bob's docs/tooling.md");

namespace {

// As `bobc --serve` writes them.
const char* kindName(bob::tooling::SemanticKind kind) {
    using Kind = bob::tooling::SemanticKind;
    switch (kind) {
    case Kind::classType: return "class";
    case Kind::protocol: return "protocol";
    case Kind::record: return "record";
    case Kind::enumType: return "enum";
    case Kind::enumCase: return "enumCase";
    case Kind::alias: return "alias";
    case Kind::distinctType: return "distinctType";
    case Kind::message: return "message";
    case Kind::classMessage: return "classMessage";
    case Kind::field: return "field";
    case Kind::local: return "local";
    case Kind::parameter: return "parameter";
    case Kind::blockParameter: return "blockParameter";
    case Kind::constant: return "constant";
    case Kind::module: return "module";
    case Kind::nameSpace: return "namespace";
    }
    return "";
}

BobRange toRange(const bob::tooling::Range& r) {
    return BobRange{r.start.line, r.start.column, r.end.line, r.end.column, r.offset, r.endOffset};
}

const char* referenceKind(bob::tooling::ReferenceKind kind) {
    using Kind = bob::tooling::ReferenceKind;
    switch (kind) {
    case Kind::declaration: return "declaration";
    case Kind::read: return "read";
    case Kind::write: return "write";
    case Kind::send: return "send";
    case Kind::override: return "override";
    case Kind::implements: return "implements";
    case Kind::typeUse: return "typeUse";
    case Kind::import: return "import";
    }
    return "";
}

std::optional<BobRefusal> toRefusal(const std::optional<bob::tooling::RenameRefusal>& refusal) {
    if (!refusal) {
        return std::nullopt;
    }
    BobRefusal out{refusal->code, refusal->message, std::nullopt};
    if (refusal->location) {
        out.location = BobLocation{refusal->location->path, toRange(refusal->location->range)};
    }
    return out;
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
    using BobWorkspace = bob::tooling::Workspace;

    // Something for the worker to do: a request, a change, or a check nobody asked for.
    struct Job {
        std::string request;        // as BobFault names it
        std::string path;
        std::int64_t version = 0;   // the text's, when this changes it
        // With the workspace; with null, on any thread, when it won't run or didn't finish: to answer ok == false.
        std::function<void(BobWorkspace* workspace)> run;
    };
    struct Check {
        std::string path;
        std::string key;
    };

    // bob's code runs with none of these held. A crash there skips the destructors that would release them (/EHsc), and
    // the other threads would wait for the crashed one forever.
    std::mutex mutex;   // jobs, unchecked, stopping, over, active, started, working's change
    std::condition_variable wake;
    std::deque<Job> jobs;
    std::deque<Check> unchecked;   // documents whose diagnostics are to be sent, next first
    bool stopping = false;
    bool over = false;             // a fault ended it
    bool active = false;           // working runs, since started
    std::chrono::steady_clock::time_point started;
    Job working;                   // the worker's; anyone's once it is over

    std::mutex handing;   // held while a handler runs; answered
    bool answered = true;
    std::atomic<bool> abandoned{false};   // no handler is called any more

    std::atomic<bool> inBob{false};   // bob's code runs: only its faults are caught
    std::map<std::string, std::int64_t> versions;   // the documents', by key; the worker's
#ifdef CPPCODETOOLS_BOB_FAULT_HOOKS
    std::map<std::string, std::string> testFaults;   // likewise
#endif

    BobOptions options;
    DiagnosticsHandler onDiagnostics;
    BobContainment containment;

    // The fault filter fills these and waits for the watcher.
    EXCEPTION_RECORD record{};
    CONTEXT context{};
    DWORD threadId = 0;
    const HANDLE faulted = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const HANDLE dumped = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const HANDLE stopped = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);

    Worker() = default;
    Worker(const Worker&) = delete;
    Worker& operator=(const Worker&) = delete;
    ~Worker() {
        for (const HANDLE event : {faulted, dumped, stopped}) {
            if (event != nullptr) {
                ::CloseHandle(event);
            }
        }
    }

    // While it lives, this is our code again, called from the middle of a job.
    class Ours {
    public:
        explicit Ours(Worker& worker) : worker_(worker), was_(worker.inBob.exchange(false)) {}
        ~Ours() { worker_.inBob = was_; }
        Ours(const Ours&) = delete;
        Ours& operator=(const Ours&) = delete;

    private:
        Worker& worker_;
        const bool was_;
    };

    // Workspace::keyOf's rule (bob's docs/tooling.md): paths that differ in ASCII case or slashes are one document.
    static std::string keyOf(const std::string& path) {
        std::string key = path;
        for (char& c : key) {
            c = c == '\\' ? '/' : c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
        }
        return key;
    }

    void add(Job job) {
        {
            std::lock_guard lock(mutex);
            if (!stopping) {
                jobs.push_back(std::move(job));
                wake.notify_all();
                return;
            }
        }
        job.run(nullptr);
    }

    // For the worker: a job's result, or something it noticed.
    void hand(bool answers, const std::function<void()>& call) {
        const Ours ours(*this);
        std::lock_guard lock(handing);
        if (!abandoned) {
            answered = answered || answers;
            call();
        }
    }

    void failed(BobFault::Kind kind, const std::string& what) {
        const Ours ours(*this);
        if (containment.onFault) {
            BobFault fault;
            fault.kind = kind;
            fault.what = what;
            describeWork(fault);
            hand(false, [&]() { containment.onFault(fault); });
        }
    }

    void describeWork(BobFault& fault) const {
        fault.request = working.request;
        fault.path = working.path;
        const auto version = versions.find(keyOf(working.path));
        fault.version = version != versions.end() ? version->second : 0;
    }

    // False when `work` threw: a document that isn't open says nothing, the rest goes to onFault.
    bool guarded(const std::function<void()>& work) {
        try {
            work();
            return true;
        }
        catch (const std::out_of_range&) {
        }
        catch (const std::bad_alloc&) {
            failed(BobFault::Kind::OutOfMemory, "out of memory");
        }
        catch (const std::exception& e) {   // bob::tooling::InternalError: a bug in bob it noticed
            failed(BobFault::Kind::InternalError, e.what());
        }
        return false;
    }

    void checkLater(const std::string& path, bool first) {
        if (!onDiagnostics) {
            return;
        }
        const Ours ours(*this);
        Check check{path, keyOf(path)};
        std::lock_guard lock(mutex);
        const auto found = std::find_if(unchecked.begin(), unchecked.end(), [&check](const Check& c) { return c.key == check.key; });
        if (found != unchecked.end()) {
            if (!first) {
                return;
            }
            unchecked.erase(found);
        }
        if (first) {
            unchecked.push_front(std::move(check));
        } else {
            unchecked.push_back(std::move(check));
        }
    }

    BobDiagnostics check(BobWorkspace& workspace, const std::string& path) {
        testFault(path);
        BobDiagnostics out;
        out.path = path;
        for (const bob::tooling::Problem& problem : workspace.diagnostics(path)) {
            out.problems.push_back(toProblem(problem));
        }
        out.version = workspace.version(path);
        out.syntaxError = workspace.hasSyntaxError(path);
        return out;
    }

    // Takes the next thing to do as `working`; false when it is to end.
    bool next() {
        std::unique_lock lock(mutex);
        wake.wait(lock, [this]() { return stopping || !jobs.empty() || !unchecked.empty(); });
        if (stopping) {
            return false;
        }
        if (!jobs.empty()) {
            working = std::move(jobs.front());
            jobs.pop_front();
        } else {
            const std::string path = unchecked.front().path;
            unchecked.pop_front();
            working = Job{"diagnostics", path, 0, [this, path](BobWorkspace* workspace) {
                BobDiagnostics found;
                if (workspace != nullptr && guarded([&]() { found = check(*workspace, path); })) {
                    hand(true, [&]() { onDiagnostics(found); });
                }
            }};
        }
        if (working.version != 0) {
            versions[keyOf(working.path)] = working.version;
        }
        answered = false;   // nobody else looks at it while nothing is active
        active = true;
        started = std::chrono::steady_clock::now();
        return true;
    }

    void run() {
        inBob = true;
        const auto workspace = std::make_unique<BobWorkspace>();   // a fault leaves it behind: under /EHsc no destructor runs
        workspace->setDefaults(toOptions(options));
        inBob = false;
        while (next()) {
            inBob = true;
            working.run(workspace.get());
            inBob = false;
            Job done;   // let go of outside the lock
            std::lock_guard lock(mutex);
            active = false;
            if (over) {
                break;
            }
            done = std::move(working);
            working = Job{};
        }
        inBob = true;   // the workspace goes: bob's code
    }

    static unsigned __stdcall entry(void* argument) {
        std::unique_ptr<std::shared_ptr<Worker>> self(static_cast<std::shared_ptr<Worker>*>(argument));
        ULONG kept = kFilterStackBytes;
        ::SetThreadStackGuarantee(&kept);
        if (!contained(self->get())) {
            static_cast<void>(self.release());   // the workspace left behind may refer to the worker
        }
        return 0;   // at once after a fault: a stack overflow leaves no guard page
    }

    // False when a fault ended it. Apart from entry(): __try can't be in a function whose objects need unwinding.
    static bool contained(Worker* worker) {
        __try {
            worker->guardedRun();
            return true;
        }
        __except (worker->filter(GetExceptionInformation())) {
            return false;
        }
    }

    void guardedRun() {
        guarded([this]() { run(); });
        inBob = false;
    }

    // On the faulting thread, which may have only kFilterStackBytes of stack left: the watcher does the work.
    int filter(const EXCEPTION_POINTERS* info) {
        switch (info->ExceptionRecord->ExceptionCode) {
        case EXCEPTION_ACCESS_VIOLATION:
        case EXCEPTION_STACK_OVERFLOW:
        case EXCEPTION_ILLEGAL_INSTRUCTION:
        case EXCEPTION_INT_DIVIDE_BY_ZERO:
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
            break;
        default:
            return EXCEPTION_CONTINUE_SEARCH;
        }
        if (!inBob) {
            return EXCEPTION_CONTINUE_SEARCH;   // a handler's or our own: a crash as anywhere else
        }
        if (!abandoned) {
            record = *info->ExceptionRecord;
            context = *info->ContextRecord;
            threadId = ::GetCurrentThreadId();
            ::SetEvent(faulted);
            ::WaitForSingleObject(dumped, kDumpWaitMs);
        }
        return EXCEPTION_EXECUTE_HANDLER;
    }

    // ---- the watcher's thread ----

    void watch() {
        const HANDLE events[] = {faulted, stopped};
        for (;;) {
            const DWORD found = ::WaitForMultipleObjects(2, events, FALSE, untilLimit());
            if (found == WAIT_OBJECT_0) {
                crashed();
                break;
            }
            if (found != WAIT_TIMEOUT) {
                return;
            }
            if (tookTooLong()) {
                break;
            }
        }
        ::WaitForSingleObject(stopped, INFINITE);
    }

    // Milliseconds to sleep. A job that starts meanwhile can't reach its limit before the watcher looks again.
    DWORD untilLimit() {
        const std::lock_guard lock(mutex);
        const auto limit = containment.timeLimit;
        if (limit.count() <= 0) {
            return INFINITE;
        }
        const auto ran = active ? std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started)
                                : std::chrono::milliseconds(0);
        return ran >= limit ? 0 : static_cast<DWORD>((limit - ran).count()) + 1;
    }

    bool tookTooLong() {
        BobFault fault;
        {
            const std::lock_guard lock(mutex);
            if (!active || std::chrono::steady_clock::now() - started < containment.timeLimit) {
                return false;
            }
            over = true;
            fault.kind = BobFault::Kind::TimeLimit;
            fault.what = "no answer after " + std::to_string(containment.timeLimit.count() / 1000) + " s";
            describeWork(fault);
        }
        finish(fault);
        return true;
    }

    void crashed() {
        BobFault fault;
        fault.kind = BobFault::Kind::Crash;
        fault.what = describe(record);
        {
            const std::lock_guard lock(mutex);
            over = true;
            describeWork(fault);
        }
        writeDump(fault);
        ::SetEvent(dumped);
        finish(fault);
    }

    // Answers what waits, and says so. The worker may still be running (an endless loop); what it says is not heard.
    void finish(const BobFault& fault) {
        std::deque<Job> dropped;
        {
            const std::lock_guard lock(mutex);
            stopping = true;
            dropped.swap(jobs);
            unchecked.clear();
        }
        abandon();
        for (const Job& job : dropped) {
            job.run(nullptr);
        }
        if (containment.onFault) {
            containment.onFault(fault);
        }
    }

    // No handler is called from the worker any more; the request it is in is answered with ok == false.
    void abandon() {
        bool unanswered = false;
        {
            const std::lock_guard lock(mutex);
            over = true;   // the worker leaves `working` alone from here on
            unanswered = active;
        }
        {
            const std::lock_guard lock(handing);   // not inside the other: a handler may ask something, which takes that one
            abandoned = true;
            unanswered = unanswered && !answered;
            answered = true;
        }
        if (unanswered) {
            const std::function<void(BobWorkspace*)> run = working.run;
            run(nullptr);
        }
    }

    static std::string describe(const EXCEPTION_RECORD& record) {
        char text[160] = {};
        const char* name = "a crash";
        switch (record.ExceptionCode) {
        case EXCEPTION_ACCESS_VIOLATION:
            name = record.ExceptionInformation[0] == 0 ? "access violation reading" : record.ExceptionInformation[0] == 1 ? "access violation writing" : "access violation executing";
            break;
        case EXCEPTION_STACK_OVERFLOW:
            name = "stack overflow";
            break;
        case EXCEPTION_ILLEGAL_INSTRUCTION:
            name = "illegal instruction";
            break;
        case EXCEPTION_INT_DIVIDE_BY_ZERO:
            name = "division by zero";
            break;
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
            name = "array bounds exceeded";
            break;
        }
        std::string out = name;
        if (record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
            std::snprintf(text, sizeof(text), " 0x%llx", static_cast<unsigned long long>(record.ExceptionInformation[1]));
            out += text;
        }
        HMODULE module = nullptr;
        wchar_t file[MAX_PATH] = {};
        if (::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                 static_cast<LPCWSTR>(record.ExceptionAddress), &module) &&
            ::GetModuleFileNameW(module, file, MAX_PATH) != 0) {
            std::snprintf(text, sizeof(text), "+0x%llx", static_cast<unsigned long long>(static_cast<const char*>(record.ExceptionAddress) - reinterpret_cast<const char*>(module)));
            out += " at " + std::filesystem::path(file).filename().u8string() + text;
        }
        return out;
    }

    // <folder>/bob-crash-<time>-<process>.dmp, and a .txt beside it.
    void writeDump(BobFault& fault) {
        if (containment.dumpFolder.empty()) {
            return;
        }
        std::error_code ec;
        std::filesystem::create_directories(containment.dumpFolder, ec);
        SYSTEMTIME now{};
        ::GetLocalTime(&now);
        char name[96] = {};
        std::snprintf(name, sizeof(name), "bob-crash-%04u%02u%02u-%02u%02u%02u-%03u-%lu", now.wYear, now.wMonth, now.wDay, now.wHour,
                      now.wMinute, now.wSecond, now.wMilliseconds, ::GetCurrentProcessId());
        const std::filesystem::path dump = containment.dumpFolder / (std::string(name) + ".dmp");
        const HANDLE file = ::CreateFileW(dump.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            return;
        }
        EXCEPTION_POINTERS pointers{&record, &context};
        MINIDUMP_EXCEPTION_INFORMATION exception{threadId, &pointers, FALSE};
        const BOOL written = ::MiniDumpWriteDump(::GetCurrentProcess(), ::GetCurrentProcessId(), file, MiniDumpWithIndirectlyReferencedMemory,
                                                 &exception, nullptr, nullptr);
        ::CloseHandle(file);
        if (!written) {
            std::filesystem::remove(dump, ec);
            return;
        }
        fault.dump = dump;
        std::ofstream(containment.dumpFolder / (std::string(name) + ".txt"), std::ios::binary)
            << "bob's front end crashed in the IDE\n"
            << "what:      " << fault.what << "\n"
            << "request:   " << fault.request << "\n"
            << "document:  " << fault.path << " (version " << fault.version << ")\n"
            << "front end: " << bob::tooling::frontEndId() << "\n"
            << "dump:      " << name << ".dmp\n";
    }

    // ---- requests ----

    // `work` fills an Answer from the workspace, `answer` hands it over.
    template <typename Answer>
    void ask(const char* request, const std::string& path, std::function<void(BobWorkspace&, Answer&)> work,
             std::function<void(bool ok, const Answer&)> answer) {
        add(Job{request, path, 0, [this, path, work = std::move(work), answer = std::move(answer)](BobWorkspace* workspace) {
            Answer found{};
            if (workspace == nullptr) {
                answer(false, found);
                return;
            }
            const bool ok = guarded([&]() {
                testFault(path);
                work(*workspace, found);
            });
            if (!ok) {
                found = Answer{};
            }
            hand(true, [&]() { answer(ok, found); });
        }});
    }

#ifdef CPPCODETOOLS_BOB_FAULT_HOOKS
    static std::atomic<bool>& testing() {
        static std::atomic<bool> on{false};
        return on;
    }

    void noteTestFault(const std::string& path, const std::string& text) {
        static const std::string kMark = "# bob-test-fault: ";
        const std::size_t at = testing() ? text.find(kMark) : std::string::npos;
        const std::size_t start = at + kMark.size();
        testFaults[keyOf(path)] = at == std::string::npos ? std::string() : text.substr(start, text.find_first_of("\r\n", start) - start);
    }

#pragma warning(push)
#pragma warning(disable : 4717)   // recursive on all control paths: that is the point
    static int overflow(int depth) {
        volatile char used[4096];
        used[depth % 4096] = static_cast<char>(depth);
        return overflow(depth + 1) + used[depth % 4096];
    }
#pragma warning(pop)

    void testFault(const std::string& path) {
        const std::string kind = testFaults[keyOf(path)];
        if (kind == "internal") {
            BOB_INVARIANT(false, "a test's fault");
        } else if (kind == "null") {
            volatile int* volatile nowhere = nullptr;
            *nowhere = 1;
        } else if (kind == "stack") {
            volatile int depth = 0;
            depth = overflow(depth);
        } else if (kind == "loop") {
            for (volatile unsigned turns = 0;;) {
                turns = turns + 1;
            }
        }
    }
#else
    void noteTestFault(const std::string&, const std::string&) {}
    void testFault(const std::string&) {}
#endif
};

#ifdef CPPCODETOOLS_BOB_FAULT_HOOKS
void BobAnalysis::setTestFaults(bool on) {
    Worker::testing() = on;
}
#endif

bool BobAnalysis::available() {
    return true;
}

std::string BobAnalysis::frontEndId() {
    return bob::tooling::frontEndId();
}

bool BobAnalysis::start(const BobOptions& options, DiagnosticsHandler onDiagnostics, BobContainment containment, std::string& error) {
    stop();
    auto worker = std::make_shared<Worker>();
    worker->options = options;
    worker->onDiagnostics = std::move(onDiagnostics);
    worker->containment = std::move(containment);
    if (worker->faulted == nullptr || worker->dumped == nullptr || worker->stopped == nullptr) {
        error = "no event for bob's analysis thread";
        return false;
    }
    auto argument = std::make_unique<std::shared_ptr<Worker>>(worker);
    const std::uintptr_t thread = ::_beginthreadex(nullptr, kStackBytes, &Worker::entry, argument.get(), STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (thread == 0) {
        error = "bob's analysis thread can't start";
        return false;
    }
    argument.release();   // the thread's
    thread_ = reinterpret_cast<void*>(thread);
    worker_ = worker;
    watcher_ = std::thread([worker]() { worker->watch(); });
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
    bool over = false;
    {
        std::lock_guard lock(worker->mutex);
        over = worker->over;
        worker->stopping = true;
        dropped.swap(worker->jobs);
        worker->unchecked.clear();
        worker->wake.notify_all();
    }
    const HANDLE thread = static_cast<HANDLE>(thread_);
    thread_ = nullptr;
    if (::WaitForSingleObject(thread, over ? 0 : kStopWaitMs) != WAIT_OBJECT_0) {
        worker->abandon();
    }
    ::CloseHandle(thread);
    ::SetEvent(worker->stopped);
    watcher_.join();
    for (const Worker::Job& job : dropped) {
        job.run(nullptr);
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
    worker_->add({"open", path, version, [worker = worker_.get(), path, text, version, own](Worker::BobWorkspace* workspace) {
        if (workspace == nullptr) {
            return;
        }
        worker->noteTestFault(path, text);
        worker->guarded([&]() {
            const std::vector<std::string> importers = workspace->open(path, text, version, own);
            worker->checkLater(path, false);
            for (const std::string& importer : importers) {
                worker->checkLater(importer, false);
            }
        });
    }});
}

void BobAnalysis::change(const std::string& path, const std::string& text, std::int64_t version) {
    if (worker_ == nullptr) {
        return;
    }
    worker_->add({"change", path, version, [worker = worker_.get(), path, text, version](Worker::BobWorkspace* workspace) {
        if (workspace == nullptr) {
            return;
        }
        worker->noteTestFault(path, text);
        worker->guarded([&]() {
            const std::vector<std::string> importers = workspace->change(path, text, version);
            for (std::size_t i = importers.size(); i-- > 0;) {
                worker->checkLater(importers[i], true);
            }
            worker->checkLater(path, true);
        });
    }});
}

void BobAnalysis::close(const std::string& path) {
    if (worker_ == nullptr) {
        return;
    }
    worker_->add({"close", path, 0, [worker = worker_.get(), path](Worker::BobWorkspace* workspace) {
        if (workspace == nullptr) {
            return;
        }
        worker->guarded([&]() {
            for (const std::string& importer : workspace->close(path)) {
                worker->checkLater(importer, false);
            }
        });
    }});
}

void BobAnalysis::checkFirst(const std::string& path) {
    if (worker_ == nullptr) {
        return;
    }
    worker_->add({"diagnostics", path, 0, [worker = worker_.get(), path](Worker::BobWorkspace* workspace) {
        if (workspace != nullptr) {
            worker->checkLater(path, true);
        }
    }});
}

void BobAnalysis::definition(const std::string& path, std::size_t line, std::size_t column, DefinitionHandler handler) {
    using Found = std::vector<BobLocation>;
    if (worker_ == nullptr) {
        handler(false, Found{});
        return;
    }
    worker_->ask<Found>(
        "definition", path,
        [path, line, column](Worker::BobWorkspace& workspace, Found& out) {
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
        "hover", path,
        [path, line, column](Worker::BobWorkspace& workspace, Found& out) {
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
        "outline", path,
        [path](Worker::BobWorkspace& workspace, Found& out) { out = {workspace.version(path), toOutline(workspace.outline(path))}; },
        [handler = std::move(handler)](bool ok, const Found& found) { handler(ok, found.first, found.second); });
}

void BobAnalysis::semanticTokens(const std::string& path, TokensHandler handler) {
    using Found = std::pair<std::int64_t, std::vector<BobToken>>;
    if (worker_ == nullptr) {
        handler(false, 0, {});
        return;
    }
    worker_->ask<Found>(
        "semanticTokens", path,
        [path](Worker::BobWorkspace& workspace, Found& out) {
            out.first = workspace.version(path);
            for (const bob::tooling::SemanticToken& t : workspace.semanticTokens(path)) {
                const BobRange range = toRange(t.range);
                out.second.push_back(BobToken{range.offset, range.endOffset, kindName(t.kind), t.isDeclaration, t.isReadonly, t.isMutating, t.isAbstract});
            }
        },
        [handler = std::move(handler)](bool ok, const Found& found) { handler(ok, found.first, found.second); });
}

void BobAnalysis::diagnostics(const std::string& path, DiagnosticsAnswer handler) {
    if (worker_ == nullptr) {
        handler(false, BobDiagnostics{});
        return;
    }
    worker_->ask<BobDiagnostics>(
        "diagnostics", path,
        [worker = worker_.get(), path](Worker::BobWorkspace& workspace, BobDiagnostics& out) { out = worker->check(workspace, path); }, std::move(handler));
}

void BobAnalysis::classes(const std::string& path, ClassesHandler handler) {
    using Found = std::pair<std::int64_t, std::vector<BobType>>;
    if (worker_ == nullptr) {
        handler(false, 0, {});
        return;
    }
    worker_->ask<Found>(
        "classes", path,
        [path](Worker::BobWorkspace& workspace, Found& out) {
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
        "complete", path,
        [path, line, column](Worker::BobWorkspace& workspace, Found& out) {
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

void BobAnalysis::references(const std::string& path, std::size_t line, std::size_t column, ReferencesHandler handler) {
    if (worker_ == nullptr) {
        handler(false, BobReferences{});
        return;
    }
    worker_->ask<BobReferences>(
        "references", path,
        [path, line, column](Worker::BobWorkspace& workspace, BobReferences& out) {
            const bob::tooling::References found = workspace.references(path, toPosition(line, column), true);
            for (const bob::tooling::Reference& reference : found.references) {
                BobReference use{reference.location.path, toRange(reference.location.range), referenceKind(reference.kind), {}, reference.implied};
                for (const bob::tooling::Range& part : reference.parts) {
                    use.parts.push_back(toRange(part));
                }
                out.references.push_back(std::move(use));
            }
            out.notSearched = found.notSearched;
            out.notAnalyzed = found.notAnalyzed;
        },
        std::move(handler));
}

void BobAnalysis::prepareRename(const std::string& path, std::size_t line, std::size_t column, PrepareRenameHandler handler) {
    if (worker_ == nullptr) {
        handler(false, BobPrepareRename{});
        return;
    }
    worker_->ask<BobPrepareRename>(
        "prepareRename", path,
        [path, line, column](Worker::BobWorkspace& workspace, BobPrepareRename& out) {
            const bob::tooling::PrepareRename prepared = workspace.prepareRename(path, toPosition(line, column));
            if (prepared.target) {
                out.range = toRange(prepared.target->range);
                out.placeholder = prepared.target->placeholder;
            }
            out.refusal = toRefusal(prepared.refusal);
        },
        std::move(handler));
}

void BobAnalysis::rename(const std::string& path, std::size_t line, std::size_t column, const std::string& newName, RenameHandler handler) {
    if (worker_ == nullptr) {
        handler(false, BobRename{});
        return;
    }
    worker_->ask<BobRename>(
        "rename", path,
        [path, line, column, newName](Worker::BobWorkspace& workspace, BobRename& out) {
            const bob::tooling::Rename renamed = workspace.rename(path, toPosition(line, column), newName);
            for (const bob::tooling::FileEdits& file : renamed.files) {
                BobFileEdits edits{file.path, file.version, {}};
                for (const bob::tooling::TextEdit& edit : file.edits) {
                    edits.edits.push_back(BobFix{toRange(edit.range), edit.newText});
                }
                out.files.push_back(std::move(edits));
            }
            out.refusal = toRefusal(renamed.refusal);
        },
        std::move(handler));
}

#else   // no bob checkout to build from: never runs

struct BobAnalysis::Worker {};

bool BobAnalysis::available() {
    return false;
}

std::string BobAnalysis::frontEndId() {
    return std::string();
}

bool BobAnalysis::start(const BobOptions&, DiagnosticsHandler, BobContainment, std::string& error) {
    error = "this codetools was built without bob";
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

void BobAnalysis::semanticTokens(const std::string&, TokensHandler handler) {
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

void BobAnalysis::references(const std::string&, std::size_t, std::size_t, ReferencesHandler handler) {
    handler(false, BobReferences{});
}

void BobAnalysis::prepareRename(const std::string&, std::size_t, std::size_t, PrepareRenameHandler handler) {
    handler(false, BobPrepareRename{});
}

void BobAnalysis::rename(const std::string&, std::size_t, std::size_t, const std::string&, RenameHandler handler) {
    handler(false, BobRename{});
}

#endif

} // namespace build
