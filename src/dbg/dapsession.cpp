#include "dbg/dapsession.h"

#include "dbg/dapreader.h"

#include <mcp/json.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <future>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <thread>
#include <utility>

namespace dbg {

namespace {

using json5::value;

std::string textOf(const value& object, std::string_view key) {
    return mcp::jget(object, key).get_c_str("");
}

// Only for whole numbers that a double holds.
std::optional<std::uint64_t> numberOf(const value& v) {
    const double number = v.is_number() ? v.get<double>() : -1;
    return number >= 0 && number <= 9007199254740991.0 ? std::optional<std::uint64_t>(static_cast<std::uint64_t>(number)) : std::nullopt;
}

std::optional<std::uint64_t> numberOf(const value& object, std::string_view key) {
    return numberOf(mcp::jget(object, key));
}

std::uint32_t smallNumberOf(const value& object, std::string_view key) {
    const std::uint64_t number = numberOf(object, key).value_or(0);
    return number > 0xffffffffu ? 0 : static_cast<std::uint32_t>(number);
}

bool flagOf(const value& object, std::string_view key) {
    return mcp::jget(object, key).get_bool(false);
}

std::vector<value> itemsOf(const value& object, std::string_view key) {
    std::vector<value> out;
    const value list = mcp::jget(object, key);
    if (list.is_array()) {
        for (const auto& item : json5::array_view(list)) {
            out.push_back(item);
        }
    }
    return out;
}

// "0x5555555569AA", "0x5555 <main+4>", "12", "-1".
std::optional<std::uint64_t> addressOf(const std::string& text) {
    if (text.empty() || ((text[0] < '0' || text[0] > '9') && text[0] != '-')) {
        return std::nullopt;
    }
    char* end = nullptr;
    const bool hex = text.rfind("0x", 0) == 0;
    const std::uint64_t number = text[0] == '-' ? static_cast<std::uint64_t>(std::strtoll(text.c_str(), &end, 10)) : std::strtoull(text.c_str(), &end, hex ? 16 : 10);
    if (end == nullptr || end == text.c_str() || (*end != 0 && *end != ' ')) {
        return std::nullopt;
    }
    return number;
}

std::string hexOf(std::uint64_t number, std::size_t digits = 0) {
    std::string out;
    do {
        out.insert(out.begin(), "0123456789abcdef"[number & 15]);
        number >>= 4;
    } while (number != 0);
    return out.size() < digits ? std::string(digits - out.size(), '0') + out : out;
}

std::vector<std::uint8_t> fromBase64(const std::string& text) {
    std::vector<std::uint8_t> out;
    std::uint32_t bits = 0;
    unsigned count = 0;
    for (const char c : text) {
        const int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
        if (v < 0) {
            break;
        }
        bits = (bits << 6) | static_cast<std::uint32_t>(v);
        count += 6;
        if (count >= 8) {
            count -= 8;
            out.push_back(static_cast<std::uint8_t>(bits >> count));
        }
    }
    return out;
}

bool contains(const std::string& text, const char* what) {
    return text.find(what) != std::string::npos;
}

bool isDrivePath(const std::string& path) {
    return path.size() > 2 && ((path[0] >= 'a' && path[0] <= 'z') || (path[0] >= 'A' && path[0] <= 'Z')) && path[1] == ':' && (path[2] == '\\' || path[2] == '/');
}

struct Signal {
    std::uint32_t number;
    const char* name;
    const char* meaning;
};

// Linux on x86-64 and arm64.
const Signal kSignals[] = {{1, "SIGHUP", ""}, {2, "SIGINT", "interrupt"}, {3, "SIGQUIT", ""}, {4, "SIGILL", "illegal instruction"}, {5, "SIGTRAP", "breakpoint instruction"},
    {6, "SIGABRT", "aborted"}, {7, "SIGBUS", "bus error"}, {8, "SIGFPE", "arithmetic exception"}, {9, "SIGKILL", "killed"}, {10, "SIGUSR1", ""},
    {11, "SIGSEGV", "segmentation fault"}, {12, "SIGUSR2", ""}, {13, "SIGPIPE", "broken pipe"}, {14, "SIGALRM", ""}, {15, "SIGTERM", "terminated"},
    {17, "SIGCHLD", ""}, {19, "SIGSTOP", ""}, {31, "SIGSYS", "bad system call"}};

std::string signalText(std::uint32_t number) {
    for (const Signal& signal : kSignals) {
        if (signal.number == number) {
            return std::string("signal ") + signal.name + (*signal.meaning == 0 ? "" : std::string(": ") + signal.meaning);
        }
    }
    return "signal " + std::to_string(number);
}

// "signal SIGSEGV: ..." -> 11; 0: none.
std::uint32_t signalIn(const std::string& text) {
    const std::size_t at = text.find("SIG");
    if (at != std::string::npos) {
        std::size_t end = at;
        while (end < text.size() && ((text[end] >= 'A' && text[end] <= 'Z') || (text[end] >= '0' && text[end] <= '9'))) {
            ++end;
        }
        for (const Signal& signal : kSignals) {
            if (text.compare(at, end - at, signal.name) == 0) {
                return signal.number;
            }
        }
    }
    return 0;
}

// The number after `word` in a debugger's answer ("Catchpoint 3 (throw)").
std::uint32_t numberAfter(const std::string& text, const char* word) {
    const std::size_t at = text.find(word);
    if (at == std::string::npos) {
        return 0;
    }
    const char* const number = text.c_str() + at + std::char_traits<char>::length(word);
    return static_cast<std::uint32_t>(std::strtoul(number, nullptr, number[0] == '0' && number[1] == 'x' ? 16 : 10));   // "tid = 0x3a5f1c" on a Mac
}

std::string jsonText(const std::string& text) {
    return mcp::jsonQuote(text);
}

std::string stringList(const std::vector<std::string>& items) {
    std::string out = "[";
    for (const std::string& item : items) {
        out += (out.size() == 1 ? "" : ",") + jsonText(item);
    }
    return out + "]";
}

} // namespace

struct DapSession::Impl {
    static constexpr std::chrono::milliseconds kAnswer = std::chrono::seconds(10);
    static constexpr std::chrono::milliseconds kGoodbye = std::chrono::seconds(2);
    static constexpr std::size_t kMaxConsole = 1u << 20;
    static constexpr std::size_t kMaxFrames = 200;
    static constexpr std::size_t kMaxLocals = 1000;
    static constexpr std::size_t kMaxModules = 10000;
    static constexpr std::size_t kMaxWaiting = 100000;      // events not looked at yet
    static constexpr std::size_t kMaxPaths = 100000;
    static constexpr std::size_t kMaxNesting = 100;         // of an expression's parents
    static constexpr std::size_t kMaxMemory = 16u << 20;
    static constexpr std::size_t kMemoryPiece = 1u << 20;

    struct Reply {
        bool ok = false;
        std::string error;
        DapReader::Message message;
        value body() const { return message ? mcp::jget(message->doc(), "body") : value(); }
    };
    struct Waiting {
        bool done = false;
        DapReader::Message message;
    };
    struct Event {
        std::string name;             // one of the below, or DAP's
        DapReader::Message message;
        std::string problem;          // kEnded's
        value body() const { return message ? mcp::jget(message->doc(), "body") : value(); }
    };
    static constexpr const char* kStartAnswer = "/answer";    // to `launch` or `attach`
    static constexpr const char* kConfigured = "/configured";   // to gdb's configurationDone
    static constexpr const char* kNotStarted = "/notStarted";
    static constexpr const char* kEnded = "/ended";

    struct Breakpoint {
        BreakpointInfo info;
        BreakpointSpec spec;
        DataBreakpointSpec data;
        std::string host;             // the file, there
        std::uint64_t there = 0;      // the debugger's id; 0: it has none
    };
    struct Path {
        std::string parent;
        std::string name;
    };

    explicit Impl(Options given) : options(std::move(given)) {
        if (!options.connect) {
            throw std::runtime_error("DapSession::DapSession: no way to start a debugger");
        }
        worker = std::thread([this] { run(); });
    }

    ~Impl() {
        cancelled = true;
        answered.notify_all();
        call([this] {
            cancelled = false;   // for the goodbye
            leave(true);
            endTerminal();
            return 0;
        });
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            ending = true;
        }
        queued.notify_all();
        worker.join();
    }

    bool gdb() const { return options.adapter == Adapter::Gdb; }

    // ---- the worker: everything below that isn't said to be another thread's runs on it ----

    void run() {
        for (;;) {
            std::optional<Event> event;
            std::function<void()> task;
            {
                std::unique_lock<std::mutex> lock(queueMutex);
                queued.wait(lock, [this] { return ending || !events.empty() || !tasks.empty(); });
                if (!events.empty()) {
                    event = std::move(events.front());
                    events.pop_front();
                } else if (!tasks.empty()) {
                    task = std::move(tasks.front());
                    tasks.pop_front();
                } else {
                    return;
                }
            }
            if (event) {
                handle(*event);
            } else {
                task();
            }
        }
    }

    void post(std::function<void()> task) {   // any thread
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            tasks.push_back(std::move(task));
        }
        queued.notify_all();
    }

    template <class F>
    auto call(F fn) -> decltype(fn()) {   // any other thread
        const auto task = std::make_shared<std::packaged_task<decltype(fn())()>>(std::move(fn));
        auto result = task->get_future();
        post([task] { (*task)(); });
        return result.get();
    }

    template <class F>
    void publish(F change) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            change(snap);
            ++snap.version;
            if (snap.state == SessionState::Idle || snap.state == SessionState::Exited) {
                snap.processId.reset();
            }
        }
        changed.notify_all();
    }

    SessionState state() const {
        std::lock_guard<std::mutex> lock(mutex);
        return snap.state;
    }

    template <class F>
    Result whenPaused(F fn) {   // any other thread
        if (state() != SessionState::Paused) {
            return Result::fail("target is not paused");
        }
        return call([this, fn]() -> Result {
            if (state() != SessionState::Paused || !pipe) {
                return Result::fail("target is not paused");
            }
            return fn();
        });
    }

    // ---- messages ----

    void receive(const char* data, std::size_t size) {   // the pipe's thread
        std::string problem;
        if (broken || reader->feed(data, size, [this](DapReader::Message message) { incoming(std::move(message)); }, problem)) {
            return;
        }
        broken = true;
        lost(problem);
    }

    void lost(const std::string& problem) {   // the pipe's thread
        {
            std::lock_guard<std::mutex> lock(answerMutex);
            gone = true;
        }
        answered.notify_all();
        push({kEnded, nullptr, problem});
    }

    void push(Event event) {   // any thread
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            if (events.size() >= kMaxWaiting && event.name != kEnded) {
                return;
            }
            events.push_back(std::move(event));
        }
        queued.notify_all();
    }

    void incoming(DapReader::Message message) {   // the pipe's thread
        const std::string type = textOf(message->doc(), "type");
        if (type == "response") {
            const std::uint64_t number = numberOf(message->doc(), "request_seq").value_or(0);
            const char* name = nullptr;
            {
                std::lock_guard<std::mutex> lock(answerMutex);
                const auto event = answerEvents.find(number);
                if (event != answerEvents.end()) {
                    name = event->second;
                    answerEvents.erase(event);
                } else {
                    const auto found = waiting.find(number);
                    if (found != waiting.end()) {
                        found->second.done = true;
                        found->second.message = std::move(message);
                    }
                    answered.notify_all();
                    return;
                }
            }
            push({name, std::move(message), {}});
        } else if (type == "event") {
            const std::string name = textOf(message->doc(), "event");
            if (name == "output") {
                print(mcp::jget(message->doc(), "body"));
            } else if (name == "stopped" || name == "continued" || name == "exited" || name == "terminated" || name == "initialized" || name == "process" ||
                name == "module" || name == "breakpoint" || name == "capabilities") {
                push({name, std::move(message), {}});
            }
        } else if (type == "request") {
            push({type, std::move(message), {}});
        }
    }

    void print(const value& body) {
        if (textOf(body, "category") == "telemetry") {
            return;
        }
        addToConsole(textOf(body, "output"));
    }

    void addToConsole(std::string text) {
        text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
        std::lock_guard<std::mutex> lock(mutex);
        console += text;
        if (console.size() > kMaxConsole) {
            console.erase(0, console.size() - kMaxConsole);
        }
        ++snap.version;
    }

    // 0: the debugger is gone. event: the answer comes as this event.
    std::uint64_t send(const std::string& command, const std::string& arguments, const char* event = nullptr) {
        const std::uint64_t number = ++lastRequest;
        {
            std::lock_guard<std::mutex> lock(answerMutex);
            if (gone || !pipe) {
                return 0;
            }
            if (event != nullptr) {
                answerEvents[number] = event;
            } else {
                waiting[number];
            }
        }
        const std::string json = "{\"seq\":" + std::to_string(number) + ",\"type\":\"request\",\"command\":" + jsonText(command) + ",\"arguments\":" + arguments + "}";
        if (!pipe->write(DapReader::framed(json))) {
            std::lock_guard<std::mutex> lock(answerMutex);
            waiting.erase(number);
            return 0;
        }
        return number;
    }

    Reply request(const std::string& command, const std::string& arguments = "{}", std::chrono::milliseconds timeout = kAnswer) {
        Reply reply;
        const std::uint64_t number = send(command, arguments);
        if (number == 0) {
            reply.error = "the debugger is gone";
            return reply;
        }
        std::unique_lock<std::mutex> lock(answerMutex);
        Waiting& mine = waiting[number];
        answered.wait_for(lock, timeout, [&] { return mine.done || gone || cancelled; });
        if (mine.done) {
            reply.message = std::move(mine.message);
            reply.ok = flagOf(reply.message->doc(), "success");
            if (!reply.ok) {
                reply.error = errorOf(reply);
            }
        } else {
            reply.error = gone ? "the debugger is gone" : cancelled ? "stopped" : "the debugger didn't answer in time";
        }
        waiting.erase(number);
        return reply;
    }

    static std::string errorOf(const Reply& reply) {
        std::string text = textOf(mcp::jget(reply.body(), "error"), "format");
        if (text.empty()) {
            text = textOf(reply.message->doc(), "message");
        }
        return text.empty() ? "the debugger refused" : text;
    }

    // ---- the start ----

    // Another thread's: takes the session for a new program.
    Result claim(bool core = false) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (snap.state != SessionState::Idle && snap.state != SessionState::Exited) {
                return Result::fail("a target is already being debugged");
            }
            snap.state = SessionState::Launching;
            snap.error.clear();
            snap.exitCode.reset();
            snap.processId.reset();
            snap.stop = {};
            ++snap.version;
            ofCore = core;
        }
        changed.notify_all();
        return {};
    }

    // A new debugger that answers. False: finish() was called, or it is gone and that is on its way.
    bool greet(bool attaching) {
        attached = attaching;
        configured = initialStop = quiet = breakAsked = stepping = policySent = false;
        thread = lastSignal = process = catchpoint = 0;
        exitCode.reset();
        moduleNames.clear();
        capabilities.clear();
        forgetValues();
        ways.clear();
        filesToSend.clear();
        for (Breakpoint& breakpoint : breakpoints) {
            unbind(breakpoint);
            filesToSend.insert(breakpoint.host);
        }
        reader = std::make_unique<DapReader>();
        broken = false;
        {
            std::lock_guard<std::mutex> lock(answerMutex);
            gone = false;
            answerEvents.clear();
            waiting.clear();
        }
        lastRequest = 0;
        pipe = options.connect();
        std::string error;
        if (!pipe) {
            finish("no debugger");
            return false;
        }
        DapPipe::Events handlers;
        handlers.data = [this](const char* data, std::size_t size) { receive(data, size); };
        handlers.ended = [this](const std::string& problem) { lost(problem); };
        if (!pipe->start(std::move(handlers), error)) {
            pipe.reset();
            finish("the debugger can't be started: " + error);
            return false;
        }
        const Reply hello = request("initialize", std::string("{\"adapterID\":\"codetools\",\"clientID\":\"codetools\",\"linesStartAt1\":true,\"columnsStartAt1\":true,\"pathFormat\":\"path\","
                                                              "\"supportsVariableType\":true,\"supportsMemoryReferences\":true") +
            (options.terminal && !gdb() ? ",\"supportsRunInTerminalRequest\":true}" : "}"), kStopTimeout);
        if (!hello.ok) {
            // Its own words come with the end of the pipe, when that is what happened.
            if (!pipeGone() && !cancelled) {
                finish("the debugger can't be used: " + hello.error);
            }
            return false;
        }
        learn(hello.body());
        if (gdb()) {
            // Without calls into the program, and without asking a server for symbols.
            ask("set may-call-functions off");
            ask("set debuginfod enabled off");
        }
        return true;
    }

    // program: for gdb, which gets it on the console.
    void begin(bool attaching, const std::string& command, const std::string& arguments, const std::string& program = {}) {
        if (!greet(attaching)) {
            return;
        }
        if (gdb()) {
            // It starts the program with `launch` itself, so all it must know comes first.
            if (!attaching) {
                // Its `launch` says yes to a program that isn't there, and can't have one with a space in its name.
                const Reply loaded = evaluateOnConsole("file " + consoleWord(program), kStopTimeout);
                if (!loaded.ok) {
                    if (!pipeGone() && !cancelled) {
                        finish("the program can't be loaded: " + loaded.error);
                    }
                    return;
                }
            }
            if (!attaching && options.terminal) {
                std::string problem;
                const std::string name = options.terminal->open([this] { return cancelled || pipeGone(); }, problem);
                if (name.empty()) {
                    if (!pipeGone() && !cancelled) {
                        finish("the program has no terminal: " + problem);
                    }
                    return;
                }
                ask("set inferior-tty " + name);
            }
            recordedNames.clear();
            if (!attaching && options.bob) {
                ask("tbreak bobMain");
            }
            sendChanges();
            configured = true;
            send(command, arguments, kStartAnswer);
            send("configurationDone", "{}", kConfigured);   // refused when the program has stopped already
        } else {
            send(command, arguments, kStartAnswer);   // answered after `initialized` and configurationDone
        }
    }

    // ---- a core dump ----

    // program: empty: the one that the core names.
    void openCore(const std::string& core, const std::string& program) {
        if (!greet(true)) {
            return;
        }
        if (!gdb()) {
            send("attach", "{\"coreFile\":" + jsonText(core) + (program.empty() ? "" : ",\"program\":" + jsonText(program)) +
                (options.initCommands.empty() ? "" : ",\"initCommands\":" + stringList(options.initCommands)) + "}", kStartAnswer);   // finds the program itself
            return;
        }
        // gdb's DAP (15.1) has no request for it. Its listeners would take the core's threads for running ones, and a second core for the program's end.
        ask("python gdb.events.new_thread.disconnect(gdb.dap.events._new_thread)");
        ask("python gdb.events.exited.disconnect(gdb.dap.events._on_exit)");
        Reply loaded = loadCore(core);
        const std::string executable = loaded.ok && program.empty() ? programInCore() : program;
        std::string said;
        if (loaded.ok && !executable.empty()) {
            said = ask("file " + consoleWord(executable), kStopTimeout);
            loaded = loadCore(core);   // again: now it finds the libraries
        }
        if (!loaded.ok) {
            if (!pipeGone() && !cancelled) {
                finish(kNoCore + (": " + loaded.error));
            }
            return;
        }
        const std::string text = textOf(loaded.body(), "result");
        addToConsole(said + text);
        const std::uint32_t crashed = static_cast<std::uint32_t>(std::strtoul(ask("output $_gthread").c_str(), nullptr, 10));
        const Reply threads = request("threads");
        if (!threads.ok || itemsOf(threads.body(), "threads").empty()) {
            if (!pipeGone() && !cancelled) {
                finish("this gdb can't show a core dump here" + (threads.ok ? std::string() : ": " + threads.error) + ". lldb-dap can");
            }
            return;
        }
        const std::string ended = "Program terminated with signal ";
        const std::size_t at = text.find(ended);
        const std::size_t from = at == std::string::npos ? at : at + ended.size();
        std::string why = at == std::string::npos ? std::string() : text.substr(from, text.find('\n', from) - from);
        while (!why.empty() && why.back() == '.') {
            why.pop_back();
        }
        stoppedInCore(crashed, why);
    }

    Reply loadCore(const std::string& core) {
        // gdb 15 takes the rest of the line as it is; a later one may want quotes around a space.
        Reply loaded = evaluateOnConsole("core-file " + core, kStopTimeout);
        if (!loaded.ok && core.find(' ') != std::string::npos) {
            const Reply quoted = evaluateOnConsole("core-file " + consoleWord(core), kStopTimeout);
            loaded = quoted.ok ? quoted : loaded;
        }
        return loaded;
    }

    // The file that has the entry point in it. Empty: the core doesn't say.
    std::string programInCore() {
        const std::string table = ask("info auxv");
        const std::size_t entryAt = table.find("AT_ENTRY");
        const std::string line = entryAt == std::string::npos ? std::string() : table.substr(entryAt, table.find('\n', entryAt) - entryAt);
        const std::size_t number = line.find("0x");
        const std::optional<std::uint64_t> entry = number == std::string::npos ? std::nullopt : addressOf(line.substr(number, line.find_first_of(" \r", number) - number));
        if (!entry) {
            return {};
        }
        // "      0x555555554000     0x555555556000     0x2000        0x0 /home/me/a b"
        const std::string mappings = ask("info proc mappings");
        for (std::size_t start = 0; start < mappings.size();) {
            const std::size_t end = std::min(mappings.find('\n', start), mappings.size());
            const std::string row = mappings.substr(start, end - start);
            start = end + 1;
            const std::size_t first = row.find("0x");
            const std::size_t second = first == std::string::npos ? first : row.find("0x", first + 2);
            const std::size_t file = row.find('/');
            if (second == std::string::npos || file == std::string::npos) {
                continue;
            }
            const std::uint64_t low = addressOf(row.substr(first)).value_or(0);
            const std::uint64_t high = addressOf(row.substr(second)).value_or(0);
            if (*entry >= low && *entry < high) {
                return row.substr(file, row.find_last_not_of(" \r") + 1 - file);
            }
        }
        return {};
    }

    void stoppedInCore(std::uint32_t where, const std::string& why) {
        initialStop = true;
        thread = where;
        forgetValues();
        StopInfo stop;
        stop.kind = StopKind::Exception;
        stop.text = why.empty() ? "core dump" : why;
        std::vector<StackFrame> stack = readStack();
        publish([&](Snapshot& s) {
            s.state = SessionState::Paused;
            s.stop = stop;
            ++s.stops;
            show(s, std::move(stack));
            s.breakpoints = infos();
        });
    }

    bool pipeGone() {
        std::lock_guard<std::mutex> lock(answerMutex);
        return gone;
    }

    void sendOnly(const std::string& command, const std::string& arguments = "{}") {
        const std::uint64_t number = send(command, arguments);
        std::lock_guard<std::mutex> lock(answerMutex);
        waiting.erase(number);
    }

    void learn(const value& given) {
        for (const char* name : {"supportsDataBreakpoints", "supportsReadMemoryRequest", "supportsDisassembleRequest", "supportsModulesRequest", "supportsConditionalBreakpoints",
                 "supportsHitConditionalBreakpoints"}) {
            const value flag = mcp::jget(given, name);
            if (flag.is_boolean()) {
                capabilities[name] = flag.get_bool(false);
            }
        }
    }

    bool can(const std::string& name) const {
        const auto found = capabilities.find(name);
        return found != capabilities.end() && found->second;
    }

    // ---- the end ----

    // Tells the debugger to go, and ends its pipe.
    void leave(bool endProgram) {
        if (!pipe) {
            return;
        }
        if (!pipeGone()) {
            request("disconnect", std::string("{\"terminateDebuggee\":") + (endProgram ? "true}" : "false}"), kGoodbye);
        }
        pipe->close();
        pipe.reset();
        std::lock_guard<std::mutex> lock(queueMutex);
        events.clear();
    }

    void endTerminal() {
        if (options.terminal) {
            options.terminal->ended(exitCode ? std::optional<int>(static_cast<int>(*exitCode)) : std::nullopt);
        }
    }

    void finish(const std::string& error) {
        leave(true);
        endTerminal();
        forgetValues();
        for (std::size_t i = breakpoints.size(); i-- > 0;) {
            if (breakpoints[i].info.kind == BreakpointKind::Data) {
                breakpoints.erase(breakpoints.begin() + static_cast<std::ptrdiff_t>(i));   // its address means nothing the next time
            } else {
                unbind(breakpoints[i]);
            }
        }
        publish([&](Snapshot& s) {
            s.state = SessionState::Exited;
            s.exitCode = exitCode;
            s.stop = {};
            if (exitCode) {
                s.stop.kind = StopKind::ProcessExited;
            }
            s.stack.clear();
            s.current = {};
            s.selectedFrame = 0;
            s.error = error;
            s.breakpoints = infos();
        });
    }

    // ---- events ----

    void handle(const Event& event) {
        const value body = event.body();
        if (event.name == kEnded) {
            std::string text = event.problem;
            while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
                text.pop_back();
            }
            finish(exitCode ? std::string() : "the debugger ended" + (text.empty() ? std::string() : ": " + text));
        } else if (event.name == kStartAnswer) {
            started(event);
        } else if (event.name == kConfigured) {
            // gdb says yes to a program it can't start, and nothing more. Its console answers only while nothing runs. What came before that answer
            // is looked at first: the program may have ended already.
            if (!attached && process == 0 && !initialStop && contains(ask("info inferiors"), "<null>")) {
                push({kNotStarted, nullptr, {}});
            }
        } else if (event.name == kNotStarted) {
            if (process == 0 && !initialStop) {
                finish("gdb can't start the program");
            }
        } else if (event.name == "initialized") {
            if (!gdb() && !configured) {
                sendChanges();
                configured = true;
                sendOnly("configurationDone");
            }
        } else if (event.name == "stopped") {
            stopped(body);
        } else if (event.name == "continued") {
            // Ours are known; this is a console command's.
            if (state() == SessionState::Paused && !ofCore) {
                forgetValues();
                publish([](Snapshot& s) { s.state = SessionState::Running; });
            }
        } else if (event.name == "exited") {
            exited(numberOf(body, "exitCode"));
        } else if (event.name == "terminated") {
            finish({});
        } else if (event.name == "process") {
            process = smallNumberOf(body, "systemProcessId");
        } else if (event.name == "module") {
            const value module = mcp::jget(body, "module");
            if (moduleNames.size() < kMaxModules) {
                moduleNames[textOf(module, "id")] = fileName(textOf(module, "name"));
            }
        } else if (event.name == "breakpoint") {
            const value about = mcp::jget(body, "breakpoint");
            const std::uint64_t id = numberOf(about, "id").value_or(0);
            for (Breakpoint& breakpoint : breakpoints) {
                if (id != 0 && breakpoint.there == id && breakpoint.info.kind == BreakpointKind::Source && textOf(body, "reason") != "removed") {
                    bind(breakpoint, about);
                    publishBreakpoints();
                }
            }
        } else if (event.name == "capabilities") {
            learn(mcp::jget(body, "capabilities"));
        } else if (event.name == "request") {   // to start a terminal or another session
            const std::string command = textOf(event.message->doc(), "command");
            std::string problem = "not supported";
            std::uint32_t pid = 0;
            const bool starting = command == "runInTerminal" && options.terminal && !attached && state() == SessionState::Launching;
            if (starting) {
                pid = runInTerminal(mcp::jget(event.message->doc(), "arguments"), problem);
            }
            if (!pipe) {
                return;
            }
            const std::uint64_t number = ++lastRequest;
            pipe->write(DapReader::framed("{\"seq\":" + std::to_string(number) + ",\"type\":\"response\",\"request_seq\":" +
                std::to_string(numberOf(event.message->doc(), "seq").value_or(0)) + ",\"success\":" + (pid != 0 ? "true" : "false") + ",\"command\":" + jsonText(command) +
                (pid != 0 ? ",\"body\":{\"processId\":" + std::to_string(pid) + "}}" : ",\"message\":" + jsonText(problem) + "}")));
            if (starting && pid == 0) {   // lldb-dap would wait long for a helper that never comes
                finish("the program has no terminal: " + problem);
            }
        }
    }

    // lldb-dap: itself, as a helper that becomes the program once the debugger has it.
    std::uint32_t runInTerminal(const value& wanted, std::string& problem) {
        ProgramTerminal::Program program;
        for (const value& word : itemsOf(wanted, "args")) {
            program.args.emplace_back(word.get_c_str(""));
        }
        program.cwd = textOf(wanted, "cwd");
        const value variables = mcp::jget(wanted, "env");
        if (variables.is_object()) {
            for (const auto& [name, text] : json5::object_view(variables)) {
                if (text.is_string()) {
                    program.env.emplace_back(std::string(name), text.get_c_str(""));
                }
            }
        }
        return options.terminal->run(program, [this] { return cancelled || pipeGone(); }, problem);
    }

    void started(const Event& answer) {
        Reply reply;
        reply.message = answer.message;
        if (!flagOf(answer.message->doc(), "success")) {
            finish(ofCore ? kNoCore + (": " + errorOf(reply)) : errorOf(reply));
            return;
        }
        // gdb says yes to an attach the system refused, and why only on its console.
        if (gdb() && attached && !initialStop && itemsOf(request("threads").body(), "threads").empty()) {
            std::string why;
            {
                std::lock_guard<std::mutex> lock(mutex);
                const std::size_t at = console.rfind("ptrace:");
                why = at == std::string::npos ? std::string() : ": " + console.substr(at, console.find('\n', at) - at);
            }
            finish("gdb can't attach to the process" + why + ". A Linux system may only let a program's parent debug it (/proc/sys/kernel/yama/ptrace_scope)");
        }
    }

    void exited(std::optional<std::uint64_t> code) {
        std::uint32_t number = static_cast<std::uint32_t>(code.value_or(0));
        // As a shell and build::Process say it: 128 + the signal that ended it. gdb says 0 then, lldb the signal.
        if (gdb()) {
            const std::string answer = ask("output $_exitsignal", kGoodbye);
            const std::uint32_t signal = static_cast<std::uint32_t>(std::strtoul(answer.c_str(), nullptr, 10));
            number = signal == 0 ? number : 128 + signal;
        } else if (lastSignal != 0 && number == lastSignal) {
            number += 128;
        }
        exitCode = number;
    }

    Breakpoint* byDebuggerId(std::uint64_t id) {
        for (Breakpoint& breakpoint : breakpoints) {
            if (id != 0 && breakpoint.there == id) {
                return &breakpoint;
            }
        }
        return nullptr;
    }

    void stopped(const value& body) {
        const std::string reason = textOf(body, "reason");
        const std::string description = textOf(body, "description");
        const std::uint32_t where = smallNumberOf(body, "threadId");
        if (ofCore) {
            // lldb-dap may say it for each thread; for all but the one that crashed, with the hint not to go there.
            if (!initialStop && !flagOf(body, "preserveFocusHint")) {
                stoppedInCore(where, description);
            }
            return;
        }
        thread = where != 0 ? where : thread;
        forgetValues();

        StopInfo stop;
        Breakpoint* hit = nullptr;
        bool caught = false;
        bool others = false;
        for (const value& item : itemsOf(body, "hitBreakpointIds")) {
            const std::uint64_t id = numberOf(item).value_or(0);
            Breakpoint* mine = byDebuggerId(id);
            hit = hit == nullptr ? mine : hit;
            caught = caught || (id != 0 && id == catchpoint);
            others = others || (mine == nullptr && id != catchpoint);
        }
        if (hit == nullptr && (reason == "data breakpoint" || description.rfind("watchpoint", 0) == 0)) {
            // lldb-dap 20 doesn't say which.
            std::size_t count = 0;
            for (Breakpoint& breakpoint : breakpoints) {
                if (breakpoint.info.kind == BreakpointKind::Data) {
                    hit = &breakpoint;
                    ++count;
                }
            }
            stop.kind = StopKind::Breakpoint;
            hit = count == 1 ? hit : nullptr;
        }
        std::uint32_t signal = 0;
        if (reason == "signal" || reason == "exception") {
            signal = signalIn(description);
            if (gdb() && signal == 0 && !caught) {
                signal = static_cast<std::uint32_t>(std::strtoul(ask("output $_siginfo.si_signo").c_str(), nullptr, 10));
            }
        }
        // lldb-dap 20 on a busy computer: "step", though nothing steps.
        const bool stopSign = signal == 2 || signal == 19 || (reason == "step" && !stepping);
        const bool interrupted = reason == "pause" || (stopSign && (breakAsked || quiet));

        if (quiet) {
            quiet = false;
            sendChanges();
            if (interrupted && !breakAsked && hit == nullptr) {
                sendOnly("continue", threadArgument());
                publishBreakpoints();
                return;
            }
        }
        sendChanges();

        lastSignal = 0;
        // The first stop is the start, unless something of the user's is there. gdb's own breakpoint on main comes after what runs before it.
        const bool first = !initialStop && (!gdb() || attached || (reason == "breakpoint" && others));
        initialStop = initialStop || first;
        if (hit != nullptr) {
            stop.kind = StopKind::Breakpoint;
            stop.breakpointId = hit->info.id;
        } else if (stop.kind != StopKind::None) {
            // a data breakpoint, not known which
        } else if (first) {
            stop.kind = StopKind::InitialBreak;
        } else if (caught || (reason == "exception" && signal == 0)) {
            stop.kind = StopKind::Exception;
            stop.firstChance = true;
            const std::string text = textOf(body, "text").empty() ? description : textOf(body, "text");
            stop.text = caught || contains(text, "C++ Throw") ? "C++ exception thrown" : text;
        } else if (interrupted) {
            stop.kind = StopKind::Break;
        } else if (signal != 0 || reason == "signal") {
            stop.kind = StopKind::Exception;
            stop.firstChance = true;   // the program's handler, or its end, comes when it runs on
            stop.text = description.empty() ? signalText(signal) : description;
            lastSignal = signal;
        } else if (reason == "step") {
            stop.kind = StopKind::Step;
        } else {
            stop.kind = StopKind::Break;
            stop.text = description;
        }
        breakAsked = stepping = false;
        std::vector<StackFrame> stack = readStack();
        publish([&](Snapshot& s) {
            s.state = SessionState::Paused;
            s.stop = stop;
            ++s.stops;
            s.processId = process == 0 ? std::nullopt : std::optional<std::uint32_t>(process);
            show(s, std::move(stack));
            s.breakpoints = infos();
        });
    }

    static void show(Snapshot& s, std::vector<StackFrame> stack) {
        s.selectedFrame = 0;
        s.current = stack.empty() ? SourceLocation{} : stack.front().where;
        s.stack = std::move(stack);
    }

    std::string threadArgument() const { return "{\"threadId\":" + std::to_string(thread) + "}"; }

    static std::string fileName(const std::string& path) {
        const std::size_t slash = path.find_last_of('/');
        return slash == std::string::npos ? path : path.substr(slash + 1);
    }

    std::vector<StackFrame> readStack() {
        frameIds.clear();
        std::vector<StackFrame> out;
        const Reply reply = request("stackTrace", "{\"threadId\":" + std::to_string(thread) + ",\"startFrame\":0,\"levels\":" + std::to_string(kMaxFrames) + "}");
        std::map<std::uint64_t, std::string> bases;   // lldb-dap 20 doesn't say a frame's module
        for (const value& frame : itemsOf(reply.body(), "stackFrames")) {
            if (out.size() == kMaxFrames) {
                break;
            }
            StackFrame f;
            f.index = static_cast<std::uint32_t>(out.size());
            f.ip = addressOf(textOf(frame, "instructionPointerReference")).value_or(0);
            f.function = textOf(frame, "name");
            const std::string module = textOf(frame, "moduleId");
            const auto known = moduleNames.find(module);
            f.module = known != moduleNames.end() ? known->second : module.empty() || module[0] != '/' ? std::string() : fileName(module);
            if (!gdb() && module.empty()) {
                if (bases.empty()) {
                    const Reply all = request("modules");
                    for (const value& item : itemsOf(all.body(), "modules")) {
                        bases[addressOf(textOf(item, "addressRange")).value_or(0)] = fileName(textOf(item, "name"));
                    }
                    bases[0] = {};
                }
                f.module = std::prev(bases.upper_bound(f.ip))->second;
            }
            f.where.address = f.ip;
            const value source = mcp::jget(frame, "source");
            const std::string path = textOf(source, "path");
            const std::string recorded = gdb() && options.bob && !path.empty() ? recordedName(path) : std::string();
            if (isDrivePath(recorded)) {
                f.where.file = localFile(recorded);
            } else if (numberOf(source, "sourceReference").value_or(0) == 0) {
                f.where.file = localFile(path);
            }
            if (!f.where.file.empty()) {
                f.where.line = smallNumberOf(frame, "line");
                const std::string extension = f.where.file.extension().u8string();
                f.language = extension == ".bob" || extension == ".bobi" ? "bob" : "cpp";
            }
            f.external = f.where.line == 0;
            out.push_back(std::move(f));
            frameIds.push_back(numberOf(frame, "id").value_or(0));
        }
        return out;
    }

    // ---- file names ----

    // gdb on Linux takes D:/app/main.bob for a name without a folder: it puts one before it, or finds another main.bob in the current folder.
    // Asked for once for each name it gives: of the stack's files, its name and the recorded one.
    std::string recordedName(const std::string& path) {
        if (recordedNames.find(path) == recordedNames.end()) {
            const std::string all = ask("python exec(\"f = gdb.newest_frame()\\nn = 0\\nseen = set()\\nwhile f is not None and n < " + std::to_string(kMaxFrames) +
                ":\\n  s = f.find_sal().symtab\\n  if s is not None and s.filename not in seen:\\n    seen.add(s.filename)\\n    print(s.fullname() + '\\\\t' + s.filename)\\n  f = f.older()\\n  n += 1\")");
            for (std::size_t start = 0; start < all.size();) {
                const std::size_t end = all.find('\n', start) == std::string::npos ? all.size() : all.find('\n', start);
                const std::size_t tab = all.find('\t', start);
                if (tab < end) {
                    recordedNames[all.substr(start, tab - start)] = all.substr(tab + 1, end - tab - 1);
                }
                start = end + 1;
            }
            recordedNames.emplace(path, std::string());
        }
        return recordedNames[path];
    }

    std::string hostFile(const std::filesystem::path& file) const {   // any thread
        const std::string mapped = options.toHost ? options.toHost(file) : std::string();
        // A program that was built here has Windows' own names in it.
        return !mapped.empty() ? mapped : file.has_root_name() ? std::filesystem::path(file).make_preferred().u8string() : file.generic_u8string();
    }

    // Empty: nothing the IDE may open. A name on a share would send the user's credentials to it (paths.h), and the debugger may be anywhere.
    std::filesystem::path localFile(const std::string& name) const {
        std::filesystem::path mapped = options.toLocal ? options.toLocal(name) : std::filesystem::path();
        if (!mapped.empty()) {
            return mapped;
        }
        if (isDrivePath(name)) {
            const std::filesystem::path file = std::filesystem::u8path(name);
            return paths::CheckedPath::check(file.wstring()).isLocal() ? file : std::filesystem::path();
        }
        const bool plain = name.size() > 1 && name[0] == '/' && name[1] != '/' && name.find_first_of("\\:`") == std::string::npos;
        return plain ? std::filesystem::u8path(name) : std::filesystem::path();
    }

    // ---- breakpoints ----

    static void unbind(Breakpoint& breakpoint) {
        breakpoint.there = 0;
        breakpoint.info.pending = true;
        breakpoint.info.bound = {};
        breakpoint.info.addresses.clear();
        breakpoint.info.note.clear();
    }

    static void bind(Breakpoint& breakpoint, const value& about) {
        BreakpointInfo& info = breakpoint.info;
        info.pending = !flagOf(about, "verified");
        info.note = info.pending ? textOf(about, "message") : std::string();
        info.addresses.clear();
        info.bound = {};
        if (!info.pending) {
            const std::uint32_t line = smallNumberOf(about, "line");
            info.bound.file = info.requested.file;
            info.bound.line = line == 0 ? info.requested.line : line;
            info.bound.address = addressOf(textOf(about, "instructionReference")).value_or(0);
            if (info.bound.address != 0) {
                info.addresses.push_back(info.bound.address);
            }
        }
    }

    std::vector<BreakpointInfo> infos() const {
        std::vector<BreakpointInfo> out;
        for (const Breakpoint& breakpoint : breakpoints) {
            out.push_back(breakpoint.info);
        }
        return out;
    }

    void publishBreakpoints() {
        publish([this](Snapshot& s) { s.breakpoints = infos(); });
    }

    // After a change of the breakpoints or the policy.
    void changedSomething() {
        if (pipe && configured) {
            const SessionState now = state();
            if (now == SessionState::Paused || !gdb()) {
                sendChanges();
            } else if (now == SessionState::Running && !quiet && !stepping && !breakAsked) {
                // gdb takes nothing while the program runs: stop it for a moment. A step isn't disturbed; its end is soon.
                quiet = true;
                if (!request("pause", threadArgument()).ok) {
                    quiet = false;
                }
            }   // else: at the next stop
        }
        publishBreakpoints();
    }

    void sendChanges() {
        if (ofCore) {
            return;   // nothing runs: breakpoints wait for the next program
        }
        const std::set<std::string> files = std::move(filesToSend);
        filesToSend.clear();
        for (const std::string& file : files) {
            sendFile(file);
        }
        if (!policySent || policy.breakOnCpp != sentPolicy.breakOnCpp) {
            policySent = true;
            sentPolicy = policy;
            sendPolicy();
        }
    }

    void sendFile(const std::string& file) {
        std::vector<Breakpoint*> sent;
        std::string list;
        for (Breakpoint& breakpoint : breakpoints) {
            if (breakpoint.info.kind != BreakpointKind::Source || breakpoint.host != file) {
                continue;
            }
            unbind(breakpoint);
            if (!breakpoint.info.enabled) {
                continue;
            }
            list += (list.empty() ? "" : ",") + std::string("{\"line\":") + std::to_string(breakpoint.spec.line);
            if (!breakpoint.spec.condition.empty()) {
                list += ",\"condition\":" + jsonText(breakpoint.spec.condition);
            }
            // gdb: how many hits to pass over; lldb: the one to stop at.
            const std::uint32_t count = breakpoint.spec.hitCount;
            if (count > 1) {
                list += ",\"hitCondition\":\"" + std::to_string(gdb() ? count - 1 : count) + "\"";
            }
            list += "}";
            sent.push_back(&breakpoint);
        }
        const Reply reply = request("setBreakpoints", "{\"source\":{\"name\":" + jsonText(fileName(file)) + ",\"path\":" + jsonText(file) + "},\"breakpoints\":[" + list + "]}");
        const std::vector<value> answers = itemsOf(reply.body(), "breakpoints");
        for (std::size_t i = 0; i < sent.size(); ++i) {
            if (i < answers.size()) {
                sent[i]->there = numberOf(answers[i], "id").value_or(0);
                bind(*sent[i], answers[i]);
            } else {
                sent[i]->info.note = reply.error;
            }
        }
    }

    void sendPolicy() {
        if (!gdb()) {
            request("setExceptionBreakpoints", policy.breakOnCpp ? "{\"filters\":[\"cpp_throw\"]}" : "{\"filters\":[]}");
            return;
        }
        // gdb 15's own setExceptionBreakpoints makes one and says it failed; it can't be taken away then.
        if (catchpoint != 0) {
            ask("delete " + std::to_string(catchpoint));
            catchpoint = 0;
        }
        if (policy.breakOnCpp) {
            catchpoint = numberAfter(ask("catch throw"), "Catchpoint ");
        }
    }

    // lldb takes the whole list each time.
    Result sendDataBreakpoints() {
        std::vector<Breakpoint*> sent;
        std::string list;
        for (Breakpoint& breakpoint : breakpoints) {
            if (breakpoint.info.kind == BreakpointKind::Data) {
                breakpoint.there = 0;
                breakpoint.info.pending = true;
                if (breakpoint.info.enabled) {
                    // The id's form is lldb-dap's own: 20 has no request that gives it for an address, 23 gives this.
                    list += (list.empty() ? "" : ",") + std::string("{\"dataId\":\"") + hexOf(breakpoint.data.address) + "/" + std::to_string(breakpoint.data.size) +
                        "\",\"accessType\":\"" + (breakpoint.data.access == DataAccess::Write ? "write" : "readWrite") + "\"}";
                    sent.push_back(&breakpoint);
                }
            }
        }
        const Reply reply = request("setDataBreakpoints", "{\"breakpoints\":[" + list + "]}");
        const std::vector<value> answers = itemsOf(reply.body(), "breakpoints");
        Result result = reply.ok ? Result{} : Result::fail(reply.error);
        for (std::size_t i = 0; i < sent.size(); ++i) {
            if (i < answers.size() && flagOf(answers[i], "verified")) {
                sent[i]->there = numberOf(answers[i], "id").value_or(0);
                sent[i]->info.pending = false;
            } else if (result.ok) {
                const std::string why = i < answers.size() ? textOf(answers[i], "message") : std::string();
                result = Result::fail(why.empty() ? "the debugger rejected the data breakpoint" : why);
            }
        }
        return result;
    }

    // gdb's DAP has no data breakpoints; its console does.
    Result watch(Breakpoint& breakpoint) {
        const std::uint32_t size = breakpoint.data.size;
        const char* type = size == 1 ? "unsigned char" : size == 2 ? "unsigned short" : size == 4 ? "unsigned int" : "unsigned long long";
        const std::string answer = ask((breakpoint.data.access == DataAccess::Write ? "watch -l *(" : "awatch -l *(") + std::string(type) + "*)0x" + hexOf(breakpoint.data.address));
        const std::uint32_t id = numberAfter(answer, "atchpoint ");
        const std::uint32_t number = id != 0 ? id : numberAfter(answer, "atchpoint (read/write) ");
        if (!contains(answer, "ardware ") || number == 0) {
            if (number != 0) {
                ask("delete " + std::to_string(number));   // one that runs the program step by step
            }
            return Result::fail("the debugger rejected the data breakpoint" + (answer.empty() || number != 0 ? std::string() : ": " + answer));
        }
        breakpoint.there = number;
        breakpoint.info.pending = false;
        return {};
    }

    // A change to one that is there already.
    void changedData(Breakpoint& breakpoint) {
        if (!gdb()) {
            sendDataBreakpoints();
        } else {
            if (breakpoint.there != 0) {
                ask("delete " + std::to_string(breakpoint.there));
                breakpoint.there = 0;
                breakpoint.info.pending = true;
            }
            if (breakpoint.info.enabled) {
                watch(breakpoint);
            }
        }
    }

    // ---- values ----

    // A stop, a run or another frame: what the debugger numbered is gone, or means something else.
    void forgetValues() {
        references.clear();
        objects.clear();
    }

    // bob's script gives gdb an object as "Animal @ 0x7ffe90", with nothing in it. True: `expression` is one, and children() finds its fields.
    bool noteObject(const std::string& expression, const std::string& type, const std::string& shownAs) {
        const std::size_t at = gdb() && options.bob && !type.empty() && type.back() == '*' ? shownAs.rfind(" @ 0x") : std::string::npos;
        if (at == std::string::npos) {
            return false;
        }
        objects[expression] = "*(" + type + ")" + shownAs.substr(at + 3);
        return true;
    }

    // A word of a gdb command.
    static std::string consoleWord(const std::string& text) {
        std::string out = "\"";
        for (const char c : text) {
            out += c == '"' || c == '\\' ? std::string("\\") + c : std::string(1, c);
        }
        return out + "\"";
    }

    Reply evaluateOnConsole(const std::string& command, std::chrono::milliseconds timeout) {
        std::string arguments = "{\"expression\":" + jsonText(gdb() ? command : "`" + command) + ",\"context\":\"repl\"";
        if (const std::optional<std::uint64_t> frame = selectedFrameId()) {
            arguments += ",\"frameId\":" + std::to_string(*frame);
        }
        return request("evaluate", arguments + "}", timeout);
    }

    std::string ask(const std::string& command, std::chrono::milliseconds timeout = kAnswer) {
        const Reply reply = evaluateOnConsole(command, timeout);
        std::string text = reply.ok ? textOf(reply.body(), "result") : reply.error;
        // lldb-dap repeats the command first.
        if (text.rfind("(lldb) ", 0) == 0) {
            const std::size_t end = text.find('\n');
            text.erase(0, end == std::string::npos ? text.size() : end + 1);
        }
        return text;
    }

    std::optional<std::uint64_t> selectedFrameId() const {
        std::lock_guard<std::mutex> lock(mutex);
        return snap.state == SessionState::Paused && snap.selectedFrame < frameIds.size() ? std::optional<std::uint64_t>(frameIds[snap.selectedFrame]) : std::nullopt;
    }

    // What an expression may not have: it isn't execute(). gdb's $_shell("...") runs a program on the host.
    static Result allowed(const std::string& expression) {
        const std::size_t first = expression.find_first_not_of(" \t");
        if (first == std::string::npos) {
            return Result::fail("no expression");
        }
        if (expression[first] == '`' || expression.find_first_of("\r\n") != std::string::npos || contains(expression, "$_shell")) {
            return Result::fail("not an expression");
        }
        return {};
    }

    Reply evaluate(const std::string& expression) {
        const Result fine = allowed(expression);
        Reply reply;
        if (!fine.ok) {
            reply.error = fine.error;
            return reply;
        }
        std::string arguments = "{\"expression\":" + jsonText(expression) + ",\"context\":\"watch\"";
        if (const std::optional<std::uint64_t> frame = selectedFrameId()) {
            arguments += ",\"frameId\":" + std::to_string(*frame);
        }
        reply = request("evaluate", arguments + "}");
        if (reply.ok) {
            references[expression] = numberOf(reply.body(), "variablesReference").value_or(0);
            noteObject(expression, textOf(reply.body(), "type"), textOf(reply.body(), "result"));
        }
        return reply;
    }

    std::string shown(std::string text, const std::string& type, std::uint64_t reference) const {
        // gdb's DAP leaves out the quotes that bob's script asks for.
        const std::string plain = type.rfind("const ", 0) == 0 ? type.substr(6) : type;
        if (gdb() && options.bob && reference == 0 && (plain == "string" || plain == "string &") && text != "<not readable>") {
            return jsonText(text);
        }
        return text.empty() && reference != 0 ? "{...}" : text;   // gdb has nothing for a struct
    }

    // For a debugger that doesn't say it (gdb): C++ where it can be, and always one name for one thing.
    static std::string composed(const std::string& parent, const std::string& parentType, const std::string& name) {
        const bool simple = std::all_of(parent.begin(), parent.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '[' || c == ']' || c == '$';
        });
        const std::string base = simple ? parent : "(" + parent + ")";
        if (name == "value" && !parentType.empty() && parentType.back() == '*') {
            return "*" + base;
        }
        return name.empty() || name[0] == '[' ? base + name : base + "." + name;
    }

    // The things in `reference`. parent: whose they are; empty: the frame's own.
    Result list(std::uint64_t reference, const std::string& parent, std::vector<Variable>& out, std::size_t most) {
        std::string arguments = "{\"variablesReference\":" + std::to_string(reference);
        if (!parent.empty()) {
            arguments += ",\"start\":0,\"count\":" + std::to_string(most);
        }
        const Reply reply = request("variables", arguments + "}");
        if (!reply.ok) {
            return Result::fail(reply.error);
        }
        const auto type = types.find(parent);
        const std::string parentType = type == types.end() ? std::string() : type->second;
        std::size_t count = 0;
        for (const value& item : itemsOf(reply.body(), "variables")) {
            if (count++ == most) {
                break;
            }
            Variable v;
            const std::uint64_t inside = numberOf(item, "variablesReference").value_or(0);
            v.name = textOf(item, "name");
            v.type = textOf(item, "type");
            v.value = shown(textOf(item, "value"), v.type, inside);
            v.hasChildren = inside != 0;
            v.expression = textOf(item, "evaluateName");
            if (v.expression.empty()) {
                v.expression = parent.empty() ? v.name : composed(parent, parentType, v.name);
            }
            references[v.expression] = inside;
            if (ways.size() >= kMaxPaths) {
                ways.clear();
                types.clear();
            }
            if (!parent.empty()) {
                ways[v.expression] = {parent, v.name};
            }
            types[v.expression] = v.type;
            v.hasChildren = v.hasChildren || noteObject(v.expression, v.type, v.value);
            out.push_back(std::move(v));
        }
        return {};
    }

    // The debugger's number for an expression's inside: as listed at this stop, by its way there at an earlier one, or evaluated.
    Result referenceOf(const std::string& expression, std::uint64_t& out, std::size_t nesting = 0) {
        auto found = references.find(expression);
        const auto path = ways.find(expression);
        if (found == references.end() && path != ways.end() && nesting < kMaxNesting) {
            const Path way = path->second;
            std::uint64_t parent = 0;
            std::vector<Variable> siblings;
            if (referenceOf(way.parent, parent, nesting + 1).ok && parent != 0) {
                list(parent, way.parent, siblings, kMaxLocals);
            }
            found = references.find(expression);
        }
        if (found == references.end()) {
            const Reply reply = evaluate(expression);
            if (!reply.ok) {
                return Result::fail(reply.error);
            }
            types[expression] = textOf(reply.body(), "type");
            found = references.find(expression);
        }
        out = found->second;
        return {};
    }

    // The debugger's number and the system's.
    Result listThreads(std::map<std::uint32_t, std::uint32_t>& out) {
        const Reply reply = request("threads");
        for (const value& item : itemsOf(reply.body(), "threads")) {
            if (const std::uint32_t id = smallNumberOf(item, "id")) {
                out[id] = gdb() ? 0 : id;
            }
        }
        // gdb counts them, and says the system's number on its console: "* 1    Thread 0x7ffff7e94740 (LWP 4130387) ...". lldb-dap 23 may miss a
        // new thread the first time; its console doesn't: "* thread #1: tid = 4134282, ...".
        const std::string text = ask(gdb() ? "info threads" : "thread list");
        for (std::size_t at = 0; at < text.size();) {
            const std::size_t end = text.find('\n', at) == std::string::npos ? text.size() : text.find('\n', at);
            const std::string line = text.substr(at, end - at);
            at = end + 1;
            if (gdb()) {
                const std::size_t digit = line.find_first_not_of("* ");
                const auto known = out.find(digit == std::string::npos ? 0 : static_cast<std::uint32_t>(std::strtoul(line.c_str() + digit, nullptr, 10)));
                if (known != out.end()) {
                    known->second = numberAfter(line, "(LWP ");
                }
            } else if (const std::uint32_t id = line.find("thread #") > 2 ? 0 : numberAfter(line, ": tid = ")) {
                out[id] = id;
            }
        }
        return reply.ok ? Result{} : Result::fail(reply.error);
    }

    std::vector<value> scopes(Reply& reply) {
        reply = request("scopes", "{\"frameId\":" + std::to_string(selectedFrameId().value_or(0)) + "}");
        return itemsOf(reply.body(), "scopes");
    }

    // ---- running ----

    Result runControl(const std::string& command) {   // any other thread
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (snap.state != SessionState::Paused) {
                return Result::fail("target is not paused");
            }
            if (ofCore) {
                return Result::fail(kNotFromCore);   // some debuggers say yes, and nothing happens
            }
            snap.state = SessionState::Running;
            snap.error.clear();
            ++snap.version;
        }
        changed.notify_all();
        post([this, command] {
            if (state() != SessionState::Running) {
                return;   // it has ended meanwhile
            }
            forgetValues();
            stepping = command != "continue";
            const Reply reply = request(command, threadArgument());
            if (!reply.ok && !pipeGone() && !cancelled) {
                stepping = false;
                publish([&](Snapshot& s) {
                    s.state = SessionState::Paused;
                    s.error = reply.error;
                });
            }
        });
        return {};
    }

    static constexpr const char* kNotFromCore = "a core dump can't run";
    static constexpr const char* kNoCore = "the core dump can't be opened (is it one, whole, and may you read it there?)";

    const Options options;

    mutable std::mutex mutex;
    std::atomic<bool> ofCore{false};   // the target is a core dump
    std::condition_variable changed;
    Snapshot snap;
    std::string console;

    std::mutex queueMutex;
    std::condition_variable queued;
    std::deque<Event> events;   // before the tasks: they say what the tasks find
    std::deque<std::function<void()>> tasks;
    bool ending = false;

    std::mutex answerMutex;
    std::condition_variable answered;
    std::map<std::uint64_t, Waiting> waiting;
    std::map<std::uint64_t, const char*> answerEvents;
    bool gone = false;
    std::atomic<bool> cancelled{false};   // no more waiting for answers: the user ends it

    std::unique_ptr<DapReader> reader;    // the pipe's thread, once it is started
    bool broken = false;                  // the same

    std::atomic<std::uint32_t> lastBreakpoint{0};

    // The worker's.
    std::unique_ptr<DapPipe> pipe;
    std::uint64_t lastRequest = 0;
    std::map<std::string, bool> capabilities;
    std::map<std::string, std::string> moduleNames;   // by the debugger's id
    std::vector<Breakpoint> breakpoints;
    std::set<std::string> filesToSend;
    ExceptionPolicy policy;
    ExceptionPolicy sentPolicy;
    bool policySent = false;
    std::uint32_t catchpoint = 0;   // gdb's, for a throw
    bool attached = false;
    bool configured = false;
    bool initialStop = false;   // was there
    bool quiet = false;         // stopping it only to change something
    bool breakAsked = false;
    bool stepping = false;
    std::uint32_t thread = 0;
    std::uint32_t process = 0;
    std::uint32_t lastSignal = 0;
    std::optional<std::uint32_t> exitCode;
    std::vector<std::uint64_t> frameIds;                 // the stack's; written under mutex too
    std::map<std::string, std::string> recordedNames;   // gdb's name for a file, and the one in the program
    std::map<std::string, std::uint64_t> references;     // by expression, at this stop
    std::map<std::string, Path> ways;                    // the way to an expression, for the next stop
    std::map<std::string, std::string> types;
    std::map<std::string, std::string> objects;      // bob's, for gdb: the object at its address

    std::thread worker;   // last
};

DapSession::DapSession(Options options) : impl_(std::make_unique<Impl>(std::move(options))) {}

DapSession::~DapSession() = default;

bool DapSession::splitArguments(const std::string& line, std::vector<std::string>& out) {
    std::string word;
    bool inWord = false;
    char quote = 0;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (quote == '\'') {
            if (c == quote) {
                quote = 0;
            } else {
                word += c;
            }
        } else if (c == '\\' && i + 1 < line.size() && (quote == 0 || line[i + 1] == '"' || line[i + 1] == '\\')) {
            word += line[++i];
            inWord = true;
        } else if (quote != 0) {
            if (c == quote) {
                quote = 0;
            } else {
                word += c;
            }
        } else if (c == '"' || c == '\'') {
            quote = c;
            inWord = true;
        } else if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            if (inWord) {
                out.push_back(word);
            }
            word.clear();
            inWord = false;
        } else {
            word += c;
            inWord = true;
        }
    }
    if (inWord) {
        out.push_back(word);
    }
    return quote == 0;
}

Result DapSession::launch(const LaunchOptions& options) {
    if (!options.core.empty()) {
        const std::string program = options.exe.empty() ? std::string() : impl_->hostFile(options.exe);
        if (options.core[0] != '/' || (options.core + program).find_first_of("\r\n") != std::string::npos) {
            return Result::fail("a core dump needs its full path on the host, without a line end");   // gdb's console: as below
        }
        const Result claimed = impl_->claim(true);
        if (claimed.ok) {
            impl_->post([impl = impl_.get(), core = options.core, program] { impl->openCore(core, program); });
        }
        return claimed;
    }
    std::vector<std::string> words;
    if (!splitArguments(options.args, words)) {
        return Result::fail("a quote in the arguments isn't closed");
    }
    const std::string program = impl_->hostFile(options.exe);
    if (program.find_first_of("\r\n") != std::string::npos) {
        return Result::fail("a program's name has no line end");   // gdb's console would take what follows for a command
    }
    std::string arguments = (impl_->gdb() ? std::string("{") : "{\"program\":" + jsonText(program) + ",") + "\"args\":" + stringList(words);
    if (!options.cwd.empty()) {
        arguments += ",\"cwd\":" + jsonText(impl_->hostFile(options.cwd));
    }
    if (!options.environment.empty()) {
        std::string list;
        for (const std::string& variable : options.environment) {
            const std::size_t equals = variable.find('=');
            if (equals != std::string::npos && equals > 0) {
                list += (list.empty() ? "" : ",") + jsonText(variable.substr(0, equals)) + ":" + jsonText(variable.substr(equals + 1));
            }
        }
        arguments += ",\"env\":{" + list + "}";
    }
    if (impl_->gdb()) {
        arguments += ",\"stopAtBeginningOfMainSubprogram\":true}";
    } else {
        // lldb would add the variables to its own; gdb starts without any, as LaunchOptions says it.
        std::vector<std::string> commands = impl_->options.initCommands;
        if (!options.environment.empty()) {
            commands.push_back("settings set target.inherit-env false");
        }
        arguments += std::string(impl_->options.terminal ? ",\"runInTerminal\":true" : "") + ",\"stopOnEntry\":true,\"initCommands\":" + stringList(commands) + "}";
    }
    const Result claimed = impl_->claim();
    if (claimed.ok) {
        impl_->post([impl = impl_.get(), arguments, program] { impl->begin(false, "launch", arguments, program); });
    }
    return claimed;
}

Result DapSession::attach(std::uint32_t pid, const paths::SymbolPath&) {
    const Result claimed = impl_->claim();
    if (claimed.ok) {
        const std::string arguments = "{\"pid\":" + std::to_string(pid) + (impl_->gdb() ? "}" : ",\"stopOnEntry\":true}");
        impl_->post([impl = impl_.get(), arguments] { impl->begin(true, "attach", arguments); });
    }
    return claimed;
}

Result DapSession::openDump(const paths::CheckedPath&, const paths::SymbolPath&) {
    return Result::fail("this debugger opens no Windows crash dumps");
}

void DapSession::terminate() {
    Impl* impl = impl_.get();
    // What waits for an answer now stops waiting.
    impl->cancelled = true;
    impl->answered.notify_all();
    impl->call([impl] {
        impl->cancelled = false;
        if (impl->state() != SessionState::Idle && impl->state() != SessionState::Exited) {
            impl->finish({});
        }
        return 0;
    });
}

Result DapSession::detach() {
    Impl* impl = impl_.get();
    return impl->call([impl]() -> Result {
        if (!impl->pipe) {
            return Result::fail("no target");
        }
        if (!impl->attached) {
            return Result::fail("a program that this debugger started ends with it");
        }
        impl->leave(false);
        impl->finish({});
        return {};
    });
}

Result DapSession::breakNow() {
    Impl* impl = impl_.get();
    return impl->call([impl]() -> Result {
        if (impl->state() != SessionState::Running) {
            return Result::fail("target is not running");
        }
        impl->breakAsked = true;
        if (impl->quiet) {
            return {};   // it is stopping
        }
        const Impl::Reply reply = impl->request("pause", impl->threadArgument());
        impl->breakAsked = reply.ok;
        return reply.ok ? Result{} : Result::fail(reply.error);
    });
}

void DapSession::setExceptionPolicy(const ExceptionPolicy& policy) {
    Impl* impl = impl_.get();
    impl->call([impl, policy] {
        impl->policy = policy;
        impl->changedSomething();
        return 0;
    });
}

Result DapSession::resume() {
    return impl_->runControl("continue");
}

Result DapSession::stepOver() {
    return impl_->runControl("next");
}

Result DapSession::stepInto() {
    return impl_->runControl("stepIn");
}

Result DapSession::stepOut() {
    return impl_->runControl("stepOut");
}

Result DapSession::addBreakpoint(const BreakpointSpec& spec, std::uint32_t* id) {
    if (!spec.condition.empty()) {
        const Result fine = Impl::allowed(spec.condition);
        if (!fine.ok) {
            return Result::fail("the condition is " + fine.error);
        }
    }
    Impl* impl = impl_.get();
    const std::uint32_t number = ++impl->lastBreakpoint;
    impl->call([impl, spec, number] {
        Impl::Breakpoint breakpoint;
        breakpoint.spec = spec;
        breakpoint.host = impl->hostFile(spec.file);
        breakpoint.info.id = number;
        breakpoint.info.requested.file = spec.file;
        breakpoint.info.requested.line = spec.line;
        breakpoint.info.condition = spec.condition;
        breakpoint.info.hitCount = spec.hitCount;
        impl->filesToSend.insert(breakpoint.host);
        impl->breakpoints.push_back(std::move(breakpoint));
        impl->changedSomething();
        return 0;
    });
    if (id != nullptr) {
        *id = number;
    }
    return {};
}

Result DapSession::addDataBreakpoint(const DataBreakpointSpec& spec, std::uint32_t* id) {
    if (spec.access == DataAccess::Execute) {
        return Result::fail("this debugger has no execute data breakpoints");
    }
    if (spec.size != 1 && spec.size != 2 && spec.size != 4 && spec.size != 8) {
        return Result::fail("a data breakpoint has 1, 2, 4 or 8 bytes");
    }
    Impl* impl = impl_.get();
    const std::uint32_t number = ++impl->lastBreakpoint;
    const Result result = impl->whenPaused([impl, spec, number] {
        if (impl->ofCore) {
            return Result::fail(Impl::kNotFromCore);
        }
        if (!impl->gdb() && !impl->can("supportsDataBreakpoints")) {
            return Result::fail("this debugger has no data breakpoints");
        }
        Impl::Breakpoint breakpoint;
        breakpoint.data = spec;
        breakpoint.info.id = number;
        breakpoint.info.kind = BreakpointKind::Data;
        breakpoint.info.requested.address = spec.address;
        breakpoint.info.bound.address = spec.address;
        breakpoint.info.addresses = {spec.address};
        breakpoint.info.size = spec.size;
        impl->breakpoints.push_back(std::move(breakpoint));
        const Result set = impl->gdb() ? impl->watch(impl->breakpoints.back()) : impl->sendDataBreakpoints();
        if (!set.ok) {
            impl->breakpoints.pop_back();
            if (!impl->gdb()) {
                impl->sendDataBreakpoints();
            }
        }
        impl->publishBreakpoints();
        return set;
    });
    if (result.ok && id != nullptr) {
        *id = number;
    }
    return result;
}

Result DapSession::removeBreakpoint(std::uint32_t id) {
    Impl* impl = impl_.get();
    return impl->call([impl, id]() -> Result {
        for (std::size_t i = 0; i < impl->breakpoints.size(); ++i) {
            Impl::Breakpoint& breakpoint = impl->breakpoints[i];
            if (breakpoint.info.id != id) {
                continue;
            }
            const bool data = breakpoint.info.kind == BreakpointKind::Data;
            if (data && impl->state() != SessionState::Paused) {
                return Result::fail("target is not paused");
            }
            if (data) {
                breakpoint.info.enabled = false;
                impl->changedData(breakpoint);
            } else {
                impl->filesToSend.insert(breakpoint.host);
            }
            impl->breakpoints.erase(impl->breakpoints.begin() + static_cast<std::ptrdiff_t>(i));
            impl->changedSomething();
            return {};
        }
        return Result::fail("no such breakpoint");
    });
}

Result DapSession::setBreakpointEnabled(std::uint32_t id, bool enabled) {
    Impl* impl = impl_.get();
    return impl->call([impl, id, enabled]() -> Result {
        for (Impl::Breakpoint& breakpoint : impl->breakpoints) {
            if (breakpoint.info.id != id) {
                continue;
            }
            const bool data = breakpoint.info.kind == BreakpointKind::Data;
            if (data && impl->state() != SessionState::Paused) {
                return Result::fail("target is not paused");
            }
            breakpoint.info.enabled = enabled;
            if (data) {
                impl->changedData(breakpoint);
            } else {
                impl->filesToSend.insert(breakpoint.host);
            }
            impl->changedSomething();
            return {};
        }
        return Result::fail("no such breakpoint");
    });
}

Snapshot DapSession::snapshot() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->snap;
}

Snapshot DapSession::waitForStop(std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(impl_->mutex);
    impl_->changed.wait_for(lock, timeout, [this] {
        const SessionState s = impl_->snap.state;
        return s == SessionState::Paused || s == SessionState::Exited || s == SessionState::Idle;
    });
    return impl_->snap;
}

std::string DapSession::console() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->console;
}

Result DapSession::selectThread(std::uint32_t engineId) {
    Impl* impl = impl_.get();
    return impl->whenPaused([impl, engineId] {
        std::map<std::uint32_t, std::uint32_t> known;
        impl->listThreads(known);
        if (known.count(engineId) == 0) {
            return Result::fail("no such thread");
        }
        impl->thread = engineId;
        impl->forgetValues();
        std::vector<StackFrame> stack = impl->readStack();
        impl->publish([&](Snapshot& s) { Impl::show(s, std::move(stack)); });
        return Result{};
    });
}

Result DapSession::selectFrame(std::uint32_t index) {
    Impl* impl = impl_.get();
    return impl->whenPaused([impl, index] {
        if (index >= impl->frameIds.size()) {
            return Result::fail("no such frame");
        }
        impl->forgetValues();
        std::lock_guard<std::mutex> lock(impl->mutex);
        impl->snap.selectedFrame = index;   // the target did not move: the version stays
        return Result{};
    });
}

Result DapSession::locals(std::vector<Variable>& out) {
    Impl* impl = impl_.get();
    return impl->whenPaused([impl, &out] {
        out.clear();
        Impl::Reply reply;
        for (const value& scope : impl->scopes(reply)) {
            const std::string name = textOf(scope, "name");
            if (name == "Arguments" || name == "Locals") {
                const Result listed = impl->list(numberOf(scope, "variablesReference").value_or(0), {}, out, Impl::kMaxLocals);
                if (!listed.ok) {
                    return listed;
                }
            }
        }
        return reply.ok ? Result{} : Result::fail(reply.error);
    });
}

Result DapSession::children(const std::string& expression, std::vector<Variable>& out, std::size_t maxChildren) {
    Impl* impl = impl_.get();
    return impl->whenPaused([impl, &expression, &out, maxChildren] {
        out.clear();
        std::uint64_t reference = 0;
        const Result found = impl->referenceOf(expression, reference);
        if (const auto object = impl->objects.find(expression); found.ok && reference == 0 && object != impl->objects.end()) {
            const std::string atAddress = object->second;
            // Where the address is all there is, as for an object in an array.
            for (const std::string& itself : {Impl::composed(expression, "*", "value"), atAddress}) {
                if (impl->referenceOf(itself, reference).ok && reference != 0) {
                    return impl->list(reference, itself, out, maxChildren);
                }
            }
        }
        return !found.ok || reference == 0 ? found : impl->list(reference, expression, out, maxChildren);
    });
}

EvalResult DapSession::evaluate(const std::string& expression) {
    Impl* impl = impl_.get();
    EvalResult result;
    const Result done = impl->whenPaused([impl, &expression, &result] {
        const Impl::Reply reply = impl->evaluate(expression);
        result.ok = reply.ok;
        result.error = reply.error;
        if (reply.ok) {
            const value body = reply.body();
            result.type = textOf(body, "type");
            result.value = impl->shown(textOf(body, "result"), result.type, numberOf(body, "variablesReference").value_or(0));
        }
        return Result{};
    });
    if (!done.ok) {
        result.error = done.error;
    }
    return result;
}

bool DapSession::expressionsRunCode() const {
    return !impl_->gdb();
}

Result DapSession::readMemory(std::uint64_t address, std::size_t length, std::vector<std::uint8_t>& out) {
    Impl* impl = impl_.get();
    return impl->whenPaused([impl, address, length, &out] {
        out.clear();
        if (!impl->can("supportsReadMemoryRequest")) {
            return Result::fail("this debugger doesn't read memory");
        }
        if (length > Impl::kMaxMemory) {
            return Result::fail("too much memory at once");
        }
        while (out.size() < length) {
            const std::size_t left = length - out.size();
            const std::size_t want = left < Impl::kMemoryPiece ? left : Impl::kMemoryPiece;
            const Impl::Reply reply = impl->request("readMemory", "{\"memoryReference\":\"0x" + hexOf(address + out.size()) + "\",\"count\":" + std::to_string(want) + "}");
            std::vector<std::uint8_t> piece = fromBase64(textOf(reply.body(), "data"));
            piece.resize(piece.size() < want ? piece.size() : want);
            out.insert(out.end(), piece.begin(), piece.end());
            if (piece.size() < want) {
                return !out.empty() ? Result{} : Result::fail("memory not readable" + (reply.error.empty() ? std::string() : ": " + reply.error));
            }
        }
        return Result{};
    });
}

Result DapSession::registers(std::vector<RegisterValue>& out) {
    Impl* impl = impl_.get();
    return impl->whenPaused([impl, &out] {
        out.clear();
        Impl::Reply reply;
        for (const value& scope : impl->scopes(reply)) {
            if (textOf(scope, "name") != "Registers") {
                continue;
            }
            Impl::Reply list = impl->request("variables", "{\"variablesReference\":" + std::to_string(numberOf(scope, "variablesReference").value_or(0)) + "}");
            std::vector<value> items = itemsOf(list.body(), "variables");
            Impl::Reply group;
            if (!impl->gdb() && !items.empty()) {   // lldb's first group is the general ones
                group = impl->request("variables", "{\"variablesReference\":" + std::to_string(numberOf(items.front(), "variablesReference").value_or(0)) + "}");
                items = itemsOf(group.body(), "variables");
            }
            for (const value& item : items) {
                const std::optional<std::uint64_t> number = addressOf(textOf(item, "value"));
                if (number && textOf(item, "type") != "i387_ext") {
                    out.push_back({textOf(item, "name"), *number});
                }
            }
        }
        return out.empty() ? Result::fail("registers unavailable") : Result{};
    });
}

Result DapSession::modules(std::vector<ModuleInfo>& out) {
    Impl* impl = impl_.get();
    return impl->whenPaused([impl, &out] {
        out.clear();
        if (!impl->can("supportsModulesRequest")) {
            return Result::fail("this debugger doesn't list the modules");
        }
        const Impl::Reply reply = impl->request("modules", "{\"startModule\":0,\"moduleCount\":" + std::to_string(Impl::kMaxModules) + "}");
        for (const value& item : itemsOf(reply.body(), "modules")) {
            ModuleInfo m;
            m.name = Impl::fileName(textOf(item, "name"));
            const std::string image = textOf(item, "path");
            // Only a host's own form: nothing here may open what the debugger names.
            if (!image.empty() && image[0] == '/' && image.rfind("//", 0) != 0 && image.find('\\') == std::string::npos) {
                m.image = std::filesystem::u8path(image);
            }
            m.base = addressOf(textOf(item, "addressRange")).value_or(0);   // gdb doesn't say
            const std::string symbols = textOf(item, "symbolStatus");
            m.symbols = symbols.empty() ? "" : contains(symbols, "not found") ? "none" : "dwarf";
            out.push_back(std::move(m));
        }
        return reply.ok ? Result{} : Result::fail(reply.error);
    });
}

Result DapSession::threads(std::vector<ThreadInfo>& out) {
    Impl* impl = impl_.get();
    return impl->whenPaused([impl, &out] {
        out.clear();
        std::map<std::uint32_t, std::uint32_t> all;
        const Result listed = impl->listThreads(all);
        for (const auto& [id, system] : all) {
            out.push_back({id, system, id == impl->thread});
        }
        return listed;
    });
}

Result DapSession::disassemble(std::uint64_t address, std::uint32_t count, std::vector<std::string>& out) {
    Impl* impl = impl_.get();
    return impl->whenPaused([impl, address, count, &out] {
        out.clear();
        if (!impl->can("supportsDisassembleRequest")) {
            return Result::fail("this debugger doesn't disassemble");
        }
        const Impl::Reply reply =
            impl->request("disassemble", "{\"memoryReference\":\"0x" + hexOf(address) + "\",\"instructionCount\":" + std::to_string(count) + ",\"resolveSymbols\":true}");
        for (const value& item : itemsOf(reply.body(), "instructions")) {
            if (out.size() < count) {
                out.push_back(hexOf(addressOf(textOf(item, "address")).value_or(0), 16) + " " + textOf(item, "instruction"));
            }
        }
        return !out.empty() ? Result{} : Result::fail("cannot disassemble" + (reply.error.empty() ? std::string() : ": " + reply.error));
    });
}

std::string DapSession::execute(const std::string& command) {
    Impl* impl = impl_.get();
    std::string text;
    impl->whenPaused([impl, &command, &text] {
        text = impl->ask(command);
        return Result{};
    });
    return text;
}

} // namespace dbg
