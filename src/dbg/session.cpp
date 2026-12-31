// DebugSession on dbgeng. One engine thread owns every COM pointer; it drains a command queue and
// polls WaitForEvent with a short timeout while the target runs. No COM pointer leaves this file.
#include "dbg/session.h"

#include <windows.h>
#include <dbghelp.h> // SYMOPT_*
#include <dbgeng.h>
#include <wrl/client.h>

#include "dbg/bobruntime.h"
#include "dbg/codeview.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <cwctype>
#include <deque>
#include <fstream>
#include <functional>
#include <future>
#include <map>
#include <mutex>
#include <set>
#include <thread>

using Microsoft::WRL::ComPtr;

namespace dbg {

namespace {

std::wstring toWide(const std::string& s) {
    if (s.empty()) {
        return {};
    }
    int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

std::string toUtf8(const std::wstring& w) {
    if (w.empty()) {
        return {};
    }
    int n = ::WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)n, '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

// A minidump's module list: each module's base and the PDB path in its CodeView record.
std::map<ULONG64, std::string> dumpPdbPaths(const std::filesystem::path& dump) {
    constexpr ULONG32 kMaxModules = 4096;
    constexpr ULONG32 kMaxCv = 4096;
    constexpr ULONG32 kRsdsHeader = 24;
    std::map<ULONG64, std::string> out;
    std::ifstream in(dump, std::ios::binary);
    const auto readAt = [&in](uint64_t at, void* buf, std::size_t size) {
        in.clear();
        in.seekg(static_cast<std::streamoff>(at));
        in.read(static_cast<char*>(buf), static_cast<std::streamsize>(size));
        return in.gcount() == static_cast<std::streamsize>(size);
    };
    MINIDUMP_HEADER header = {};
    if (!readAt(0, &header, sizeof header) || header.Signature != MINIDUMP_SIGNATURE) {
        return out;
    }
    for (ULONG32 i = 0; i < header.NumberOfStreams && i < 1024; ++i) {
        MINIDUMP_DIRECTORY dir = {};
        if (!readAt(header.StreamDirectoryRva + uint64_t(i) * sizeof dir, &dir, sizeof dir)) {
            break;
        }
        if (dir.StreamType != ModuleListStream) {
            continue;
        }
        ULONG32 count = 0;
        if (!readAt(dir.Location.Rva, &count, sizeof count)) {
            break;
        }
        for (ULONG32 m = 0; m < count && m < kMaxModules; ++m) {
            MINIDUMP_MODULE module = {};
            if (!readAt(dir.Location.Rva + sizeof count + uint64_t(m) * sizeof module, &module, sizeof module)) {
                break;
            }
            const ULONG32 size = (std::min)(module.CvRecord.DataSize, kMaxCv);
            if (size <= kRsdsHeader) {
                continue;
            }
            std::vector<char> cv(size);
            if (!readAt(module.CvRecord.Rva, cv.data(), size) || std::memcmp(cv.data(), "RSDS", 4) != 0) {
                continue;
            }
            std::string path(cv.data() + kRsdsHeader, size - kRsdsHeader);
            const std::size_t end = path.find('\0');
            if (end != std::string::npos) {
                path.resize(end);
                out[module.BaseOfImage] = path;
            }
        }
        break;
    }
    return out;
}

std::string hrText(const char* what, HRESULT hr) {
    char buf[32];
    std::snprintf(buf, sizeof buf, " (0x%08lX)", (unsigned long)hr);
    return std::string(what) + buf;
}

std::string trim(std::string s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) {
        return {};
    }
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

bool isPrimitiveType(const std::string& t) {
    static const char* names[] = {"int", "unsigned int", "char", "unsigned char", "signed char", "short",
                                  "unsigned short", "long", "unsigned long", "__int64", "unsigned __int64",
                                  "bool", "float", "double", "wchar_t", "size_t", "char16_t", "char32_t"};
    for (const char* n : names) {
        if (t == n) {
            return true;
        }
    }
    return false;
}

// One row of `dx` output: "<indent>name   : value [Type: T]" (value and type optional).
struct DxRow {
    size_t indent = 0;
    Variable var;
};

std::vector<DxRow> parseDx(const std::string& text) {
    std::vector<DxRow> rows;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t eol = text.find('\n', pos);
        std::string line = text.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
        pos = eol == std::string::npos ? text.size() : eol + 1;
        if (trim(line).empty()) {
            continue;
        }
        DxRow row;
        row.indent = line.find_first_not_of(' ');
        std::string body = trim(line);
        size_t typePos = body.rfind(" [Type: ");
        std::string rest = body;
        if (typePos != std::string::npos && body.back() == ']') {
            row.var.type = body.substr(typePos + 8, body.size() - typePos - 9);
            rest = body.substr(0, typePos);
        }
        size_t colon = rest.find(" : ");
        if (colon != std::string::npos) {
            row.var.name = trim(rest.substr(0, colon));
            row.var.value = trim(rest.substr(colon + 3));
        } else {
            row.var.name = trim(rest);
        }
        if (row.var.name.size() > 3 && row.var.name[0] == '[' && row.var.name[1] == '+') { // "[+0x008] name"
            size_t close = row.var.name.find("] ");
            if (close != std::string::npos) {
                row.var.name = trim(row.var.name.substr(close + 2));
            }
        }
        row.var.hasChildren = row.var.value.empty() || !isPrimitiveType(row.var.type);
        if (row.var.value.rfind("Value unavailable error", 0) == 0) { // optimized away, or before the function's first line
            row.var.value = "not available here";
            row.var.hasChildren = false;
        }
        rows.push_back(std::move(row));
    }
    return rows;
}

// dx reads C++, so a bob name such as `double` or `short` needs its quoted form; so does a Natvis item ("[count]").
bool isPlainDxName(const std::string& name) {
    static const std::set<std::string> keywords = {
        "alignas", "alignof", "and", "asm", "auto", "bool", "break", "case", "catch", "char", "char16_t", "char32_t", "class",
        "const", "constexpr", "const_cast", "continue", "decltype", "default", "delete", "do", "double", "dynamic_cast",
        "else", "enum", "explicit", "export", "extern", "false", "float", "for", "friend", "goto", "if", "inline", "int",
        "long", "mutable", "namespace", "new", "noexcept", "not", "nullptr", "operator", "or", "private", "protected",
        "public", "register", "reinterpret_cast", "return", "short", "signed", "sizeof", "static", "static_assert",
        "static_cast", "struct", "switch", "template", "thread_local", "throw", "true", "try", "typedef", "typeid",
        "typename", "union", "unsigned", "using", "var", "virtual", "void", "volatile", "wchar_t", "while", "xor"};
    if (name.empty() || isdigit((unsigned char)name[0]) || keywords.count(name) != 0) {
        return false;
    }
    for (const char c : name) {
        if (!isalnum((unsigned char)c) && c != '_') {
            return false;
        }
    }
    return true;
}

std::string dxMember(const std::string& parent, bool pointer, const std::string& name) {
    return parent + (pointer ? "->" : ".") + (isPlainDxName(name) ? name : "@\"" + name + "\"");
}

// Child rows (the shallowest indented ones) of a `dx -r1` result.
std::vector<Variable> childRows(const std::string& text, const std::string& parentExpr, size_t maxChildren) {
    auto rows = parseDx(text);
    const std::string parentType = rows.empty() || rows[0].indent != 0 ? std::string() : rows[0].var.type;
    const bool pointer = !parentType.empty() && parentType.back() == '*';
    size_t minIndent = std::string::npos;
    for (auto& r : rows) {
        if (r.indent > 0) {
            minIndent = (std::min)(minIndent, r.indent);
        }
    }
    std::vector<Variable> out;
    for (auto& r : rows) {
        if (r.indent != minIndent || r.var.name == "[<Raw View>]") {
            continue;
        }
        if (out.size() >= maxChildren) {
            break;
        }
        bool index = r.var.name.size() > 1 && r.var.name[0] == '[' && isdigit((unsigned char)r.var.name[1]);
        r.var.expression = index ? parentExpr + r.var.name : dxMember(parentExpr, pointer, r.var.name);
        out.push_back(std::move(r.var));
    }
    return out;
}

// Compares equal for the same file however its path is spelled.
std::wstring pathKey(const std::filesystem::path& path) {
    std::wstring key = path.lexically_normal().wstring();
    for (wchar_t& c : key) {
        c = c == L'/' ? L'\\' : (wchar_t)::towlower(c);
    }
    return key;
}

// How many trailing parts (the file name first) two pathKey()s share.
size_t commonTail(const std::wstring& a, const std::wstring& b) {
    size_t parts = 0;
    size_t i = 0;
    for (; i < a.size() && i < b.size() && a[a.size() - 1 - i] == b[b.size() - 1 - i]; ++i) {
        if (a[a.size() - 1 - i] == L'\\') {
            ++parts;
        }
    }
    const bool aEnds = i == a.size() || a[a.size() - 1 - i] == L'\\';
    const bool bEnds = i == b.size() || b[b.size() - 1 - i] == L'\\';
    return parts + (aEnds && bEnds && i > 0 ? 1 : 0);
}

bool endsWith(const std::wstring& s, const std::wstring& tail) {
    return s.size() >= tail.size() && s.compare(s.size() - tail.size(), tail.size(), tail) == 0;
}

bool dxError(const std::string& text, std::string& message) {
    // At the start of a line: a string's value may say "Error:" too.
    const auto lineStart = [&text](const char* what) {
        const size_t at = text.rfind(what, 0) == 0 ? 0 : text.find(std::string("\n") + what);
        return at == 0 || at == std::string::npos ? at : at + 1;
    };
    if (lineStart("***") != std::string::npos) {
        message = "unknown symbol or type information missing";
        return true;
    }
    size_t e = lineStart("Error:");
    if (e != std::string::npos) {
        size_t eol = text.find('\n', e);
        message = trim(text.substr(e + 6, eol == std::string::npos ? std::string::npos : eol - e - 6));
        return true;
    }
    return false;
}

} // namespace

struct DebugSession::Impl {
    static constexpr ULONG kMaxFrames = 64;
    static constexpr size_t kMaxConsole = 1u << 20;
    static constexpr DWORD kCppException = 0xE06D7363;

    // Engine-thread data (the COM objects of one live session).
    struct Engine {
        ComPtr<IDebugClient5> client;
        ComPtr<IDebugControl5> control;
        ComPtr<IDebugSymbols5> symbols;
        ComPtr<IDebugDataSpaces4> data;
        bool running = false;
        bool initialDone = false;
        bool isDump = false;
        std::set<ULONG64> pdbChecked;           // module bases whose recorded PDB path was looked at
        std::set<std::wstring> symbolFolders;   // folders appended to the symbol path (lower case)
        std::map<ULONG64, std::string> dumpPdbPaths;   // a dump's module list: base -> recorded PDB path
        std::map<ULONG64, std::wstring> bobModules;   // base -> pathKey() of the folder bob's runtime was built from
    };

    // One engine breakpoint: an address of a BpRec's line.
    struct Place {
        IDebugBreakpoint2* bp = nullptr;   // owned by the engine, dead after EndSession
        ULONG engineId = DEBUG_ANY_ID;
        uint64_t address = 0;
        uint64_t module = 0;
    };

    struct BpRec {
        uint32_t id = 0;
        BreakpointKind kind = BreakpointKind::Source;
        std::filesystem::path file;
        uint32_t line = 0;
        std::string condition;
        uint32_t hitCount = 0;
        uint64_t address = 0; // data breakpoints
        uint32_t size = 0;
        DataAccess access = DataAccess::Write;
        bool enabled = true;
        std::vector<Place> places; // none until the line is found in a loaded module
        SourceLocation bound;
        std::string note;
        uint32_t hits = 0; // this session, where the condition held
    };

    struct EventCb : IDebugEventCallbacksWide {
        Impl* owner = nullptr;
        STDMETHOD(QueryInterface)(REFIID id, PVOID* out) override {
            if (id == IID_IUnknown || id == IID_IDebugEventCallbacksWide) {
                *out = this;
                return S_OK;
            }
            *out = nullptr;
            return E_NOINTERFACE;
        }
        STDMETHOD_(ULONG, AddRef)() override { return 1; }
        STDMETHOD_(ULONG, Release)() override { return 1; }
        STDMETHOD(GetInterestMask)(PULONG mask) override {
            *mask = DEBUG_EVENT_BREAKPOINT | DEBUG_EVENT_EXCEPTION | DEBUG_EVENT_EXIT_PROCESS | DEBUG_EVENT_CREATE_PROCESS |
                    DEBUG_EVENT_LOAD_MODULE | DEBUG_EVENT_UNLOAD_MODULE;
            return S_OK;
        }
        STDMETHOD(Breakpoint)(PDEBUG_BREAKPOINT2 bp) override {
            ULONG engineId = 0;
            if (bp == nullptr || FAILED(bp->GetId(&engineId))) {
                return DEBUG_STATUS_BREAK;
            }
            return owner->breakpointHit(engineId) ? DEBUG_STATUS_BREAK : DEBUG_STATUS_IGNORE_EVENT;
        }
        STDMETHOD(Exception)(PEXCEPTION_RECORD64 rec, ULONG firstChance) override {
            DWORD code = (DWORD)rec->ExceptionCode;
            bool stop = true;
            if (code != EXCEPTION_BREAKPOINT && code != EXCEPTION_SINGLE_STEP && firstChance) {
                if (code == kCppException) {
                    stop = owner->policyCpp;
                } else if (isSerious(code)) {
                    stop = true;
                } else {
                    stop = owner->policyOther;
                }
            }
            if (!stop) {
                return DEBUG_STATUS_NO_CHANGE;
            }
            owner->pending.exceptionCode = code;
            owner->pending.firstChance = firstChance != 0;
            owner->pending.breakpointId = 0;
            if (code == EXCEPTION_BREAKPOINT) {
                owner->pending.kind = StopKind::Break;
            } else if (code == EXCEPTION_SINGLE_STEP) {
                owner->pending.kind = StopKind::Step;
            } else {
                owner->pending.kind = StopKind::Exception;
            }
            return DEBUG_STATUS_BREAK;
        }
        // The module's file, from its handle when there is one (dbgeng may name it after its recorded PDB).
        static std::wstring imageName(ULONG64 file, PCWSTR image) {
            if (file != 0) {
                wchar_t path[MAX_PATH * 2] = {};
                const DWORD n = ::GetFinalPathNameByHandleW(reinterpret_cast<HANDLE>(file), path, MAX_PATH * 2, FILE_NAME_NORMALIZED);
                if (n > 0 && n < MAX_PATH * 2) {
                    return path;
                }
            }
            return image != nullptr ? image : L"";
        }
        static bool isSerious(DWORD code) {
            return code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_ILLEGAL_INSTRUCTION ||
                   code == EXCEPTION_INT_DIVIDE_BY_ZERO || code == EXCEPTION_STACK_OVERFLOW ||
                   code == EXCEPTION_IN_PAGE_ERROR || code == EXCEPTION_PRIV_INSTRUCTION;
        }
        STDMETHOD(CreateThread)(ULONG64, ULONG64, ULONG64) override { return DEBUG_STATUS_NO_CHANGE; }
        STDMETHOD(ExitThread)(ULONG) override { return DEBUG_STATUS_NO_CHANGE; }
        // The exe arrives here, every DLL in LoadModule: both before their deferred symbols load.
        STDMETHOD(CreateProcess)(ULONG64 file, ULONG64, ULONG64 base, ULONG, PCWSTR, PCWSTR image, ULONG, ULONG, ULONG64,
                                 ULONG64, ULONG64) override {
            owner->followRecordedPdb(base, imageName(file, image));
            return DEBUG_STATUS_NO_CHANGE;
        }
        STDMETHOD(ExitProcess)(ULONG code) override {
            owner->exited = true;
            owner->exitCode = code;
            owner->pending.kind = StopKind::ProcessExited;
            return DEBUG_STATUS_BREAK;
        }
        STDMETHOD(LoadModule)(ULONG64 file, ULONG64 base, ULONG, PCWSTR, PCWSTR image, ULONG, ULONG) override {
            owner->followRecordedPdb(base, imageName(file, image));
            owner->moduleLoaded(base);
            return DEBUG_STATUS_NO_CHANGE;
        }
        STDMETHOD(UnloadModule)(PCWSTR, ULONG64 base) override {
            owner->moduleUnloaded(base);
            return DEBUG_STATUS_NO_CHANGE;
        }
        STDMETHOD(SystemError)(ULONG, ULONG) override { return DEBUG_STATUS_NO_CHANGE; }
        STDMETHOD(SessionStatus)(ULONG) override { return S_OK; }
        STDMETHOD(ChangeDebuggeeState)(ULONG, ULONG64) override { return S_OK; }
        STDMETHOD(ChangeEngineState)(ULONG, ULONG64) override { return S_OK; }
        STDMETHOD(ChangeSymbolState)(ULONG, ULONG64) override { return S_OK; }
    };

    struct OutputCb : IDebugOutputCallbacksWide {
        Impl* owner = nullptr;
        STDMETHOD(QueryInterface)(REFIID id, PVOID* out) override {
            if (id == IID_IUnknown || id == IID_IDebugOutputCallbacksWide) {
                *out = this;
                return S_OK;
            }
            *out = nullptr;
            return E_NOINTERFACE;
        }
        STDMETHOD_(ULONG, AddRef)() override { return 1; }
        STDMETHOD_(ULONG, Release)() override { return 1; }
        STDMETHOD(Output)(ULONG, PCWSTR text) override {
            if (owner->capture) { // engine thread only
                *owner->capture += toUtf8(text);
                return S_OK;
            }
            owner->appendConsole(toUtf8(text));
            return S_OK;
        }
    };

    void appendConsole(const std::string& text) {
        std::lock_guard<std::mutex> lock(mu);
        consoleText += text;
        if (consoleText.size() > kMaxConsole) {
            consoleText.erase(0, consoleText.size() - kMaxConsole);
        }
    }

    // Shared (guarded by mu).
    mutable std::mutex mu;
    std::condition_variable cv;
    std::deque<std::function<void()>> queue;
    Snapshot snap;
    std::string consoleText;
    bool quit = false;
    uint32_t nextBpId = 1;
    bool dumpMode = false;
    std::atomic<bool> policyCpp{false};
    std::atomic<bool> policyOther{false};
    std::atomic<bool> policyBobTraps{true};
    std::atomic<bool> policyBobContracts{true};

    // The target's process handle, for breakNow() from any thread (valid until EndSession).
    std::mutex ctlMu;
    HANDLE targetProcess = nullptr;

    // Engine-thread only.
    std::unique_ptr<Engine> eng;
    std::vector<BpRec> bps;
    std::string* capture = nullptr; // set while running a captured command
    StopInfo pending;
    StopKind lastStopKind = StopKind::None;
    StopKind defaultStop = StopKind::Break;
    enum class StepKind { None, Into, Over, Out };
    // A step on its way: it goes on when it ends in code that is not the user's (keepStepping).
    struct StepRun {
        StepKind kind = StepKind::None;
        ULONG64 function = 0;   // the start of the function it began in, and the line
        ULONG line = 0;
        bool wasOutside = false;   // it has been in other code since
        int budget = 0;
    };
    static constexpr int kStepBudget = 512;   // moves of one step; generated code is walked an instruction at a time
    StepRun step;
    std::vector<Place> trapPlaces;       // bobRuntimeTrap in every bob module
    std::vector<Place> contractPlaces;   // bobContractFailed
    bool exited = false;
    uint32_t exitCode = 0;
    EventCb events;
    OutputCb output;
    std::thread thread;

    Impl() {
        events.owner = this;
        output.owner = this;
        thread = std::thread([this] { run(); });
    }

    ~Impl() {
        {
            std::lock_guard<std::mutex> lock(mu);
            quit = true;
        }
        cv.notify_all();
        thread.join();
    }

    void post(std::function<void()> fn) {
        {
            std::lock_guard<std::mutex> lock(mu);
            queue.push_back(std::move(fn));
        }
        cv.notify_all();
    }

    // Runs fn on the engine thread and waits for it.
    template <class F>
    auto call(F fn) -> decltype(fn()) {
        auto task = std::make_shared<std::packaged_task<decltype(fn())()>>(std::move(fn));
        auto future = task->get_future();
        post([task] { (*task)(); });
        return future.get();
    }

    void run() {
        for (;;) {
            std::deque<std::function<void()>> batch;
            {
                std::unique_lock<std::mutex> lock(mu);
                bool polling = eng && eng->running;
                if (!polling && queue.empty() && !quit) {
                    cv.wait(lock, [&] { return quit || !queue.empty(); });
                }
                if (quit && queue.empty()) {
                    break;
                }
                batch.swap(queue);
            }
            for (auto& fn : batch) {
                fn();
            }
            if (eng && eng->running) {
                pump();
            }
        }
        if (eng) {
            endSession();
        }
    }

    // ---- state publishing -------------------------------------------------------------

    void publish(const std::function<void(Snapshot&)>& edit) {
        {
            std::lock_guard<std::mutex> lock(mu);
            edit(snap);
            if (snap.state == SessionState::Idle || snap.state == SessionState::Exited) {
                snap.processId.reset();
            }
            ++snap.version;
        }
        cv.notify_all();
    }

    std::vector<BreakpointInfo> breakpointInfos() {
        std::vector<BreakpointInfo> out;
        for (auto& r : bps) {
            BreakpointInfo info;
            info.id = r.id;
            info.kind = r.kind;
            info.requested.file = r.file;
            info.requested.line = r.line;
            info.condition = r.condition;
            info.hitCount = r.hitCount;
            info.size = r.size;
            info.pending = r.places.empty();
            info.enabled = r.enabled;
            info.note = r.note;
            info.bound = r.bound;
            for (const Place& p : r.places) {
                info.addresses.push_back(p.address);
            }
            out.push_back(std::move(info));
        }
        return out;
    }

    bool lineAt(uint64_t address, SourceLocation& loc) {
        wchar_t file[1024] = {};
        ULONG line = 0;
        loc.address = address;
        if (eng && SUCCEEDED(eng->symbols->GetLineByOffsetWide(address, &line, file, 1024, nullptr, nullptr))) {
            loc.file = std::filesystem::path(file);
            loc.line = line;
            return true;
        }
        return false;
    }

    std::vector<StackFrame> readStack() {
        std::vector<StackFrame> out;
        DEBUG_STACK_FRAME_EX frames[kMaxFrames] = {};
        ULONG filled = 0;
        if (FAILED(eng->control->GetStackTraceEx(0, 0, 0, frames, kMaxFrames, &filled))) {
            return out;
        }
        for (ULONG i = 0; i < filled; ++i) {
            StackFrame f;
            f.index = i;
            f.ip = frames[i].InstructionOffset;
            uint64_t lookup = i == 0 ? f.ip : f.ip - 1; // caller frames: the call, not the return address
            const ULONG inlined = frames[i].InlineFrameContext;   // an inlined function is a frame of its own
            wchar_t name[1024] = {};
            if (SUCCEEDED(eng->symbols->GetNameByInlineContextWide(lookup, inlined, name, 1024, nullptr, nullptr))) {
                std::string full = toUtf8(name);
                size_t bang = full.find('!');
                f.module = bang == std::string::npos ? std::string() : full.substr(0, bang);
                f.function = bang == std::string::npos ? full : full.substr(bang + 1);
            }
            wchar_t file[1024] = {};
            ULONG line = 0;
            if (SUCCEEDED(eng->symbols->GetLineByInlineContextWide(lookup, inlined, &line, file, 1024, nullptr, nullptr))) {
                f.where.file = std::filesystem::path(file);
                f.where.line = line;
            }
            f.where.address = f.ip;
            f.external = !isUserCode(lookup, f.where, f.function);
            const std::wstring extension = pathKey(f.where.file.extension());
            f.language = f.where.line == 0 ? "" : extension == L".bob" || extension == L".bobi" ? "bob" : "cpp";
            out.push_back(std::move(f));
        }
        return out;
    }

    // ---- engine lifecycle -------------------------------------------------------------

    void endSession(bool detach = false) {
        {
            std::lock_guard<std::mutex> lock(ctlMu);
            targetProcess = nullptr;
        }
        if (eng->client) {
            if (detach) {
                eng->client->DetachProcesses();
                eng->client->EndSession(DEBUG_END_ACTIVE_DETACH);
            } else {
                eng->client->TerminateProcesses();
                eng->client->EndSession(DEBUG_END_ACTIVE_TERMINATE);
            }
            eng->client->SetEventCallbacksWide(nullptr);
            eng->client->SetOutputCallbacksWide(nullptr);
        }
        for (auto& r : bps) {   // the engine freed them
            r.places.clear();
            r.bound = {};
            r.note.clear();
        }
        trapPlaces.clear();
        contractPlaces.clear();
        step = {};
        eng.reset();
    }

    void fail(const std::string& message) {
        if (eng) {
            endSession();
        }
        publish([&](Snapshot& s) {
            s.state = SessionState::Exited;
            s.error = message;
        });
    }

    // Engine objects + callbacks + options; null (and *error set) on failure.
    std::unique_ptr<Engine> createEngine(const std::wstring& symbolPath, std::string* error) {
        auto e = std::make_unique<Engine>();
        HRESULT hr = DebugCreate(IID_IDebugClient5, (void**)e->client.GetAddressOf());
        if (FAILED(hr)) {
            *error = hrText("DebugCreate failed", hr);
            return nullptr;
        }
        e->client->QueryInterface(IID_IDebugControl5, (void**)e->control.GetAddressOf());
        e->client->QueryInterface(IID_IDebugSymbols5, (void**)e->symbols.GetAddressOf());
        e->client->QueryInterface(IID_IDebugDataSpaces4, (void**)e->data.GetAddressOf());
        if (!e->control || !e->symbols || !e->data) {
            *error = "dbgeng interfaces unavailable";
            return nullptr;
        }
        e->client->SetEventCallbacksWide(&events);
        e->client->SetOutputCallbacksWide(&output);
        e->control->AddEngineOptions(DEBUG_ENGOPT_INITIAL_BREAK);
        e->control->SetCodeLevel(DEBUG_LEVEL_SOURCE);
        // IGNORE_CVREC: never follow the PDB path a module records (a \\server path would send the user's sign-in
        // there); followRecordedPdb adds it back when it is local.
        e->symbols->SetSymbolOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_IGNORE_CVREC |
                                     SYMOPT_FAIL_CRITICAL_ERRORS);
        if (!symbolPath.empty()) {
            e->symbols->SetSymbolPathWide(symbolPath.c_str());
        }
        return e;
    }

    // Adds a local folder to the symbol path, once.
    bool appendSymbolFolder(const paths::LocalPath& folder) {
        std::wstring key = folder.str();
        std::transform(key.begin(), key.end(), key.begin(), ::towlower);
        if (!eng->symbolFolders.insert(key).second) {
            return false;
        }
        return SUCCEEDED(eng->symbols->AppendSymbolPathWide(folder.str().c_str()));
    }

    // The PDB path the module at `base` records: from its headers in the target's (or dump's) memory, else from the
    // dump's module list.
    std::string recordedPdb(ULONG64 base) {
        std::string path = recordedPdbPath([this, base](uint64_t rva, void* out, uint32_t size) {
            ULONG got = 0;
            return SUCCEEDED(eng->data->ReadVirtual(base + rva, out, size, &got)) && got == size;
        });
        if (path.empty()) {
            auto it = eng->dumpPdbPaths.find(base);
            if (it != eng->dumpPdbPaths.end()) {
                path = it->second;
            }
        }
        return path;
    }

    // SYMOPT_IGNORE_CVREC's other half: a module's recorded PDB folder joins the symbol path only if it is on a local
    // drive (links included); anything else gets a console line. Runs before the module's deferred symbols load.
    void followRecordedPdb(ULONG64 base, const std::wstring& image) {
        if (!eng || !eng->pdbChecked.insert(base).second) {
            return;
        }
        const std::string recorded = recordedPdb(base);
        if (recorded.empty()) {
            return;
        }
        const paths::CheckedPath pdb = paths::CheckedPath::check(toWide(recorded));
        if (pdb.kind() == paths::PathKind::Relative) {
            return;   // a bare name (Windows' own DLLs): no place to follow, the symbol path is searched for it
        }
        std::optional<paths::LocalPath> folder;
        if (pdb.isLocal()) {
            folder = paths::LocalPath::from(paths::CheckedPath::check(std::filesystem::path(pdb.target()).parent_path().wstring()));
        }
        if (!folder) {
            const std::wstring file = std::filesystem::path(image).filename().wstring();
            appendConsole("not loading symbols from the path recorded in " + toUtf8(file.empty() ? image : file) + ": " + recorded +
                          "; add a local symbol folder to load them\n");
            return;
        }
        appendSymbolFolder(*folder);
    }

    // Every loaded module not seen in a load event yet (a dump's, or one loaded before attaching).
    void followAllRecordedPdbs() {
        ULONG loaded = 0;
        ULONG unloaded = 0;
        if (FAILED(eng->symbols->GetNumberModules(&loaded, &unloaded))) {
            return;
        }
        for (ULONG i = 0; i < loaded; ++i) {
            ULONG64 base = 0;
            wchar_t image[1024] = {};
            if (SUCCEEDED(eng->symbols->GetModuleByIndex(i, &base))) {
                eng->symbols->GetModuleNameStringWide(DEBUG_MODNAME_IMAGE, i, base, image, 1024, nullptr);
                followRecordedPdb(base, image);
            }
        }
    }

    // Takes over a created engine whose target is starting; the first WaitForEvent stop publishes Paused.
    void adopt(std::unique_ptr<Engine> e) {
        e->running = true;
        defaultStop = StopKind::InitialBreak;
        pending = {};
        exited = false;
        for (auto& r : bps) {
            r.hits = 0;
        }
        eng = std::move(e);
    }

    void doLaunch(const LaunchOptions& opt) {
        // Default symbol path: the exe's own folder (its PDB), no symbol server.
        std::wstring symPath = opt.symbolPath.empty() ? opt.exe.parent_path().wstring() : toWide(opt.symbolPath.str());
        std::string error;
        auto e = createEngine(symPath, &error);
        if (!e) {
            return fail(error);
        }
        std::wstring cmd = L"\"" + opt.exe.wstring() + L"\"";
        if (!opt.args.empty()) {
            cmd += L" " + toWide(opt.args);
        }
        std::wstring cwd = opt.cwd.wstring();
        DEBUG_CREATE_PROCESS_OPTIONS cpo = {};
        cpo.CreateFlags = DEBUG_PROCESS | DEBUG_ONLY_THIS_PROCESS;
        // Each entry, a NUL after it, and one more at the end. The engine knows it is wide: with CREATE_UNICODE_ENVIRONMENT
        // in CreateFlags it answers E_NOTIMPL.
        std::wstring environment;
        for (const std::string& entry : opt.environment) {
            environment += toWide(entry);
            environment += L'\0';
        }
        HRESULT hr = e->client->CreateProcess2Wide(0, cmd.data(), &cpo, sizeof cpo, cwd.empty() ? nullptr : cwd.c_str(),
                                                   environment.empty() ? nullptr : environment.c_str());
        if (FAILED(hr)) {
            return fail(hrText("CreateProcess failed", hr));
        }
        adopt(std::move(e));
    }

    void doAttach(uint32_t pid, const paths::SymbolPath& symbolPath) {
        std::string error;
        auto e = createEngine(toWide(symbolPath.str()), &error);
        if (!e) {
            return fail(error);
        }
        HRESULT hr = e->client->AttachProcess(0, pid, DEBUG_ATTACH_DEFAULT);
        if (FAILED(hr)) {
            return fail(hrText("AttachProcess failed", hr));
        }
        adopt(std::move(e));
    }

    void doOpenDump(const paths::CheckedPath& dump, const paths::SymbolPath& symbolPath) {
        std::string error;
        auto e = createEngine(toWide(symbolPath.str()), &error);
        if (!e) {
            return fail(error);
        }
        HRESULT hr = e->client->OpenDumpFileWide(dump.str().c_str(), 0);
        if (FAILED(hr)) {
            return fail(hrText("OpenDumpFile failed", hr));
        }
        e->isDump = true;
        e->dumpPdbPaths = dumpPdbPaths(dump.str());
        adopt(std::move(e));
    }

    void recordTargetProcess() {
        ComPtr<IDebugSystemObjects4> sys;
        eng->client->QueryInterface(IID_IDebugSystemObjects4, (void**)sys.GetAddressOf());
        ULONG64 handle = 0;
        if (sys && SUCCEEDED(sys->GetCurrentProcessHandle(&handle)) && !eng->isDump) {
            {
                std::lock_guard<std::mutex> lock(ctlMu);
                targetProcess = (HANDLE)handle;
            }
            ULONG pid = 0;
            if (SUCCEEDED(sys->GetCurrentProcessSystemId(&pid))) {
                publish([&](Snapshot& s) { s.processId = pid; });
            }
        }
    }

    // ---- breakpoints ------------------------------------------------------------------

    void removePlaces(std::vector<Place>& places) {
        for (const Place& p : places) {
            if (eng) {
                eng->control->RemoveBreakpoint2(p.bp);
            }
        }
        places.clear();
    }

    ULONG64 moduleOf(uint64_t address) {
        ULONG64 base = 0;
        return SUCCEEDED(eng->symbols->GetModuleByOffset(address, 0, nullptr, &base)) ? base : 0;
    }

    bool addPlace(std::vector<Place>& places, uint64_t address, bool enabled) {
        Place p;
        if (FAILED(eng->control->AddBreakpoint2(DEBUG_BREAKPOINT_CODE, DEBUG_ANY_ID, &p.bp)) || p.bp == nullptr) {
            return false;
        }
        if (FAILED(p.bp->SetOffset(address)) || FAILED(p.bp->GetId(&p.engineId))) {
            eng->control->RemoveBreakpoint2(p.bp);
            return false;
        }
        p.address = address;
        p.module = moduleOf(address);
        if (enabled) {
            p.bp->AddFlags(DEBUG_BREAKPOINT_ENABLED);
        }
        places.push_back(p);
        return true;
    }

    // Inside the engine's callback: whether this hit is a stop. Conditions and counts are the user breakpoint's, whichever
    // of its addresses was reached.
    bool breakpointHit(ULONG engineId) {
        const auto has = [engineId](const std::vector<Place>& places) {
            return std::any_of(places.begin(), places.end(), [engineId](const Place& p) { return p.engineId == engineId; });
        };
        if (has(trapPlaces) || has(contractPlaces)) {
            const bool contract = has(contractPlaces);
            if (!(contract ? policyBobContracts : policyBobTraps)) {
                return false;
            }
            pending = {};
            pending.kind = StopKind::Trap;
            pending.text = contract ? contractText() : trapText();
            return true;
        }
        for (BpRec& r : bps) {
            if (!has(r.places)) {
                continue;
            }
            if (!conditionHolds(r)) {
                return false;
            }
            ++r.hits;
            if (r.hits < r.hitCount) {
                return false;
            }
            if (pending.kind != StopKind::Trap) {
                pending = {};
                pending.kind = StopKind::Breakpoint;
                pending.breakpointId = r.id;
            }
            return true;
        }
        // Not ours: a step's or `gu`'s own, or one set with a raw engine command.
        return true;
    }

    // A condition that can't be evaluated stops, and says so.
    bool conditionHolds(const BpRec& r) {
        if (r.condition.empty()) {
            return true;
        }
        eng->symbols->ResetScope();
        DEBUG_VALUE value = {};
        if (FAILED(eng->control->EvaluateWide((L"@@c++(" + toWide(r.condition) + L")").c_str(), DEBUG_VALUE_INT64, &value, nullptr))) {
            appendConsole("breakpoint " + std::to_string(r.id) + ": can't evaluate its condition: " + r.condition + "\n");
            return true;
        }
        return value.I64 != 0;
    }

    // At a function's first instruction, before its prologue moves anything: argument `index` (0-based) of the x64 ABI.
    uint64_t argumentAtEntry(size_t index) {
        static const char* const names[] = {"rcx", "rdx", "r8", "r9"};
        ComPtr<IDebugRegisters2> regs;
        if (FAILED(eng->client.As(&regs))) {
            return 0;
        }
        ULONG number = 0;
        DEBUG_VALUE value = {};
        if (index < 4) {
            return SUCCEEDED(regs->GetIndexByName(names[index], &number)) && SUCCEEDED(regs->GetValue(number, &value)) ? value.I64 : 0;
        }
        ULONG64 stack = 0;
        uint64_t slot = 0;
        ULONG got = 0;
        regs->GetStackOffset(&stack);
        const uint64_t at = stack + 8 + 8 * index;
        return SUCCEEDED(eng->data->ReadVirtual(at, &slot, sizeof slot, &got)) && got == sizeof slot ? slot : 0;
    }

    std::string stringAt(uint64_t address) {
        constexpr ULONG kMaxText = 1024;
        char text[kMaxText] = {};
        if (address == 0 || FAILED(eng->data->ReadMultiByteStringVirtual(address, kMaxText, text, kMaxText, nullptr))) {
            return {};
        }
        text[kMaxText - 1] = '\0';
        return text;
    }

    // From the program's own table (bob's docs/debugging.md "A trap's text"); an older bobc's has none.
    std::string trapText() {
        const int32_t reason = static_cast<int32_t>(argumentAtEntry(0));
        ULONG64 countAt = 0;
        ULONG64 textsAt = 0;
        int32_t count = 0;
        ULONG got = 0;
        if (SUCCEEDED(eng->symbols->GetOffsetByName("bobTrapReasonCount", &countAt)) &&
            SUCCEEDED(eng->symbols->GetOffsetByName("bobTrapReasonText", &textsAt)) &&
            SUCCEEDED(eng->data->ReadVirtual(countAt, &count, sizeof count, &got)) && got == sizeof count && reason > 0 && reason < count) {
            uint64_t text = 0;
            if (SUCCEEDED(eng->data->ReadVirtual(textsAt + 8 * static_cast<uint64_t>(reason), &text, sizeof text, &got)) && got == sizeof text) {
                const std::string own = stringAt(text);
                if (!own.empty()) {
                    return own;
                }
            }
        }
        return bobTrapText(reason);
    }

    std::string contractText() {
        return bobContractText(static_cast<int32_t>(argumentAtEntry(0)), stringAt(argumentAtEntry(1)), stringAt(argumentAtEntry(2)));
    }

    // Loads the module's symbols (deferred until now), and finds out whether it is a bob program. Windows' own modules are
    // left alone: nobody sets breakpoints there, and with a symbol server each would be a download.
    void lookAtModule(ULONG64 base) {
        ULONG index = 0;
        wchar_t image[1024] = {};
        wchar_t name[256] = {};
        if (FAILED(eng->symbols->GetModuleByOffset(base, 0, &index, nullptr)) ||
            FAILED(eng->symbols->GetModuleNameStringWide(DEBUG_MODNAME_MODULE, index, base, name, 256, nullptr))) {
            return;
        }
        eng->symbols->GetModuleNameStringWide(DEBUG_MODNAME_IMAGE, index, base, image, 1024, nullptr);
        wchar_t windows[MAX_PATH] = {};
        ::GetWindowsDirectoryW(windows, MAX_PATH);
        if (pathKey(image).rfind(pathKey(windows) + L"\\", 0) == 0) {
            return;
        }
        const auto address = [&](const char* function) {
            ULONG64 at = 0;
            const std::wstring symbol = std::wstring(name) + L"!" + toWide(function);
            return SUCCEEDED(eng->symbols->GetOffsetByNameWide(symbol.c_str(), &at)) ? at : 0;
        };
        const ULONG64 trap = address(kBobTrapFunction);
        if (trap == 0) {
            return;
        }
        // <bob>/src/runtime/core/trap.cpp: everything in C++ under <bob>/src is bob's own.
        SourceLocation where;
        lineAt(trap, where);
        const std::filesystem::path source = pathKey(where.file);
        const bool known = endsWith(source.wstring(), L"\\src\\runtime\\core\\trap.cpp");
        eng->bobModules[base] = known ? source.parent_path().parent_path().parent_path().wstring() + L"\\" : std::wstring();
        if (eng->isDump) {
            return;
        }
        addPlace(trapPlaces, trap, true);
        if (const ULONG64 contract = address(kBobContractFunction)) {
            addPlace(contractPlaces, contract, true);
        }
    }

    void lookAtAllModules() {
        ULONG loaded = 0;
        ULONG unloaded = 0;
        if (FAILED(eng->symbols->GetNumberModules(&loaded, &unloaded))) {
            return;
        }
        for (ULONG i = 0; i < loaded; ++i) {
            ULONG64 base = 0;
            if (SUCCEEDED(eng->symbols->GetModuleByIndex(i, &base))) {
                lookAtModule(base);
            }
        }
    }

    // From the engine's load event, before any of the module's code runs. Before the initial stop, lookAtAllModules does it.
    void moduleLoaded(ULONG64 base) {
        if (!eng || !eng->initialDone) {
            return;
        }
        lookAtModule(base);
        if (resolveAll()) {
            auto infos = breakpointInfos();
            publish([&](Snapshot& s) { s.breakpoints = std::move(infos); });
        }
    }

    // Its addresses are gone: an engine breakpoint left there would keep the target from going on.
    void moduleUnloaded(ULONG64 base) {
        if (!eng) {
            return;
        }
        eng->bobModules.erase(base);
        eng->pdbChecked.erase(base);
        bool changed = false;
        const auto drop = [&](std::vector<Place>& places) {
            for (size_t i = places.size(); i-- > 0;) {
                if (places[i].module == base) {
                    eng->control->RemoveBreakpoint2(places[i].bp);
                    places.erase(places.begin() + (std::ptrdiff_t)i);
                    changed = true;
                }
            }
        };
        drop(trapPlaces);
        drop(contractPlaces);
        for (BpRec& r : bps) {
            drop(r.places);
            if (r.kind == BreakpointKind::Source && r.places.empty()) {
                r.bound = {};
                r.note.clear();
            }
        }
        if (changed) {
            auto infos = breakpointInfos();
            publish([&](Snapshot& s) { s.breakpoints = std::move(infos); });
        }
    }

    // An address of a line, as the engine lists it.
    struct LineEntry {
        uint64_t address = 0;
        uint32_t line = 0;
        bool inlined = false;
        SourceLocation where;   // empty for an inlined one: its address belongs to the function it was inlined into
    };

    // Every entry for `file` (a full path, or a name alone; the engine takes a path no module has for its name alone) and
    // the line. nearest: DEBUG_GSEL_ALLOW_LOWER and/or _HIGHER.
    std::vector<LineEntry> entriesFor(const std::wstring& file, uint32_t line, ULONG nearest = 0) {
        std::vector<LineEntry> out;
        // Ordinary and inlined places come from separate calls.
        for (const ULONG inlined : {0ul, (ULONG)DEBUG_GSEL_INLINE_CALLSITE}) {
            const ULONG flags = DEBUG_GSEL_NO_SYMBOL_LOADS | inlined | (nearest != 0 ? nearest | DEBUG_GSEL_NEAREST_ONLY : 0);
            std::vector<DEBUG_SYMBOL_SOURCE_ENTRY> entries(64);
            ULONG count = 0;
            HRESULT hr = eng->symbols->GetSourceEntriesByLineWide(line, file.c_str(), flags, entries.data(), (ULONG)entries.size(), &count);
            if (SUCCEEDED(hr) && count > entries.size()) {
                entries.resize(count);
                hr = eng->symbols->GetSourceEntriesByLineWide(line, file.c_str(), flags, entries.data(), (ULONG)entries.size(), &count);
            }
            if (FAILED(hr)) {
                continue;
            }
            for (size_t i = 0; i < count && i < entries.size(); ++i) {
                LineEntry e;
                e.address = entries[i].Offset;
                e.line = entries[i].StartLine;
                e.inlined = inlined != 0;
                // The compiler's "hidden line" markers are no lines.
                if (e.line == 0xFEEFEE || e.line == 0xF00F00 || (nearest == 0 && (line < e.line || line > entries[i].EndLine))) {
                    continue;
                }
                if (!e.inlined && !lineAt(e.address, e.where)) {
                    continue;
                }
                out.push_back(std::move(e));
            }
        }
        return out;
    }

    static std::vector<LineEntry> inFile(std::vector<LineEntry> entries, const std::wstring& key) {
        std::vector<LineEntry> out;
        for (LineEntry& e : entries) {
            if (e.inlined || pathKey(e.where.file) == key) {
                out.push_back(std::move(e));
            }
        }
        return out;
    }

    // Where the function around `address` starts (0: no symbol).
    uint64_t functionStart(uint64_t address) {
        ULONG64 displacement = 0;
        wchar_t name[8] = {};
        return SUCCEEDED(eng->symbols->GetNameByOffsetWide(address, name, 8, nullptr, &displacement)) ? address - displacement : 0;
    }

    // The next line below `line` that has code in a function `line` is in: one that starts at or above it.
    std::vector<LineEntry> nextInFunction(const std::wstring& file, const std::wstring& key, uint32_t line) {
        constexpr int kMaxLines = 64;
        uint32_t at = line + 1;
        for (int i = 0; i < kMaxLines; ++i) {
            uint32_t next = 0;
            for (const LineEntry& e : inFile(entriesFor(file, at, DEBUG_GSEL_ALLOW_HIGHER), key)) {
                if (!e.inlined && e.line >= at && (next == 0 || e.line < next)) {
                    next = e.line;
                }
            }
            if (next == 0) {
                break;
            }
            std::vector<LineEntry> found;
            for (LineEntry& e : inFile(entriesFor(file, next), key)) {
                SourceLocation start;
                const uint64_t function = e.inlined ? 0 : functionStart(e.address);
                if (function != 0 && lineAt(function, start) && start.line <= line && pathKey(start.file) == key) {
                    found.push_back(std::move(e));
                }
            }
            if (!found.empty()) {
                return found;
            }
            at = next + 1;
        }
        return {};
    }

    // No jump, call or return between two addresses of a function.
    bool runsStraight(uint64_t from, uint64_t to) {
        constexpr uint64_t kMaxPrologue = 256;
        if (to - from > kMaxPrologue) {
            return false;
        }
        for (ULONG64 at = from; at < to;) {
            char text[256] = {};
            ULONG64 next = 0;
            if (FAILED(eng->control->Disassemble(at, 0, text, sizeof text, nullptr, &next)) || next <= at) {
                return false;
            }
            // "00007ff6`f20d1244 7502            jne     ..."
            const std::string line = text;
            const size_t code = line.find(' ');
            const size_t gap = code == std::string::npos ? code : line.find(' ', code + 1);
            const size_t name = gap == std::string::npos ? gap : line.find_first_not_of(' ', gap);
            if (name == std::string::npos || line[name] == 'j' || line.compare(name, 4, "call") == 0 || line.compare(name, 3, "ret") == 0) {
                return false;
            }
            at = next;
        }
        return true;
    }

    // Two entries of a line with only that line's code between them are one place: a one-line function's header and body.
    // At a function's start the last one straight-line code reaches counts (the arguments are in place there), else the first.
    std::vector<uint64_t> placesOf(std::vector<LineEntry> entries) {
        std::sort(entries.begin(), entries.end(), [](const LineEntry& a, const LineEntry& b) { return a.address < b.address; });
        std::vector<uint64_t> out;
        for (const LineEntry& e : entries) {
            if (!out.empty() && out.back() == e.address) {
                continue;
            }
            const uint64_t function = e.inlined ? 0 : functionStart(e.address);
            SourceLocation before;
            if (!out.empty() && function != 0 && function < e.address && functionStart(out.back()) == function &&
                lineAt(e.address - 1, before) && before.line == e.line) {
                if (runsStraight(function, e.address)) {
                    out.back() = e.address;
                }
                continue;
            }
            out.push_back(e.address);
        }
        return out;
    }

    // Puts a source breakpoint wherever its line is now, keeping the places it has that still count. True when it changed.
    bool resolve(BpRec& r) {
        const std::wstring key = pathKey(r.file);
        const std::wstring full = r.file.lexically_normal().make_preferred().wstring();
        std::string note;
        std::vector<LineEntry> entries;
        const bool hasFolder = r.file.is_absolute();
        // The full path, when some module has it.
        if (hasFolder) {
            entries = inFile(entriesFor(full, r.line), key);
            const bool exact = std::any_of(entries.begin(), entries.end(), [](const LineEntry& e) { return !e.inlined; });
            bool known = exact;
            if (!known) {
                const auto around = inFile(entriesFor(full, r.line, DEBUG_GSEL_ALLOW_LOWER | DEBUG_GSEL_ALLOW_HIGHER), key);
                known = std::any_of(around.begin(), around.end(), [](const LineEntry& e) { return !e.inlined; });
            }
            if (known) {
                if (entries.empty()) {
                    entries = nextInFunction(full, key, r.line);
                }
                return place(r, entries, note);
            }
            entries.clear();
        }
        // By name: of several files with it, the one whose folders fit best.
        const std::wstring name = r.file.filename().wstring();
        std::vector<LineEntry> named = entriesFor(name, r.line);
        const bool exact = !named.empty();
        if (!exact) {
            named = entriesFor(name, r.line, DEBUG_GSEL_ALLOW_LOWER | DEBUG_GSEL_ALLOW_HIGHER);
        }
        size_t best = 0;
        std::set<std::wstring> files;
        for (const LineEntry& e : named) {
            if (e.inlined) {
                continue;
            }
            const std::wstring file = pathKey(e.where.file);
            const size_t tail = commonTail(file, key);
            if (tail > best) {
                best = tail;
                files.clear();
            }
            if (tail == best && tail > 0) {
                files.insert(file);
            }
        }
        for (const std::wstring& file : files) {
            for (LineEntry& e : exact ? inFile(named, file) : nextInFunction(file, file, r.line)) {
                if (!e.inlined) {
                    entries.push_back(std::move(e));
                }
            }
        }
        if (files.empty()) {   // only inlined code has the line
            entries = exact ? named : std::vector<LineEntry>{};
        }
        if (hasFolder && !entries.empty()) {
            note = "matched by file name only";
            if (files.size() == 1) {
                note += ": the program was built from " + toUtf8(entries.front().where.file.wstring());
            } else if (files.size() > 1) {
                note += ": " + std::to_string(files.size()) + " files have it";
            }
        }
        return place(r, entries, note);
    }

    bool place(BpRec& r, const std::vector<LineEntry>& entries, const std::string& note) {
        const std::vector<uint64_t> addresses = placesOf(entries);
        bool changed = note != r.note;
        r.note = note;
        for (size_t i = r.places.size(); i-- > 0;) {
            if (std::find(addresses.begin(), addresses.end(), r.places[i].address) == addresses.end()) {
                eng->control->RemoveBreakpoint2(r.places[i].bp);
                r.places.erase(r.places.begin() + (std::ptrdiff_t)i);
                changed = true;
            }
        }
        for (const uint64_t address : addresses) {
            const bool there = std::any_of(r.places.begin(), r.places.end(), [address](const Place& p) { return p.address == address; });
            if (!there && addPlace(r.places, address, r.enabled)) {
                changed = true;
            }
        }
        r.bound = {};
        if (!r.places.empty()) {
            r.bound.address = r.places.front().address;
            r.bound.file = r.file;
            r.bound.line = r.line;
            for (const LineEntry& e : entries) {
                if (e.address == r.bound.address) {
                    r.bound.line = e.line;
                    if (!e.inlined) {
                        r.bound.file = e.where.file;
                    }
                }
            }
        }
        return changed;
    }

    bool resolveAll() {
        bool changed = false;
        for (BpRec& r : bps) {
            if (r.kind == BreakpointKind::Source) {
                changed = resolve(r) || changed;
            }
        }
        return changed;
    }

    bool insertData(BpRec& r) {
        Place p;
        if (FAILED(eng->control->AddBreakpoint2(DEBUG_BREAKPOINT_DATA, DEBUG_ANY_ID, &p.bp)) || p.bp == nullptr) {
            return false;
        }
        ULONG access = r.access == DataAccess::Write       ? DEBUG_BREAK_WRITE
                       : r.access == DataAccess::ReadWrite ? (DEBUG_BREAK_READ | DEBUG_BREAK_WRITE)
                                                           : DEBUG_BREAK_EXECUTE;
        if (FAILED(p.bp->SetOffset(r.address)) || FAILED(p.bp->SetDataParameters(r.size, access)) || FAILED(p.bp->GetId(&p.engineId))) {
            eng->control->RemoveBreakpoint2(p.bp);
            return false;
        }
        p.address = r.address;
        p.bp->AddFlags(DEBUG_BREAKPOINT_ENABLED);
        r.places.push_back(p);
        r.bound.address = r.address;
        return true;
    }

    void pump() {
        HRESULT hr = eng->control->WaitForEvent(0, 1);
        if (hr == S_FALSE || hr == HRESULT_FROM_WIN32(ERROR_SEM_TIMEOUT)) {
            return;
        }
        if (FAILED(hr)) {
            // E_UNEXPECTED: the target is gone without an exit event.
            bool wasExited = exited;
            fail(wasExited ? std::string() : hrText("WaitForEvent failed", hr));
            return;
        }
        onStopped();
    }

    void onStopped() {
        eng->running = false;
        if (exited) {
            uint32_t code = exitCode;
            StopInfo stop = pending;
            endSession();
            publish([&](Snapshot& s) {
                s.state = SessionState::Exited;
                s.stop = stop;
                s.exitCode = code;
                s.stack.clear();
                s.current = {};
            });
            return;
        }
        StopInfo stop = pending;
        if (stop.kind == StopKind::None) {
            stop.kind = defaultStop;
        }
        pending = {};
        if (stop.kind == StopKind::Step && step.kind != StepKind::None && keepStepping()) {
            return;   // still on its way
        }
        step = {};
        lastStopKind = stop.kind;
        if (!eng->initialDone) {
            eng->initialDone = true;
            stop.kind = StopKind::InitialBreak;
            followAllRecordedPdbs();   // before anything loads symbols
            loadNatvis();
            lookAtAllModules();
            resolveAll();
            recordTargetProcess();
        }
        auto stack = readStack();
        // dx/locals scope: the top frame, or at a trap the code that failed, below the runtime's own frames.
        uint32_t selected = 0;
        if (stop.kind == StopKind::Trap) {
            for (const StackFrame& f : stack) {
                if (!f.external) {
                    selected = f.index;
                    break;
                }
            }
        }
        eng->symbols->SetScopeFrameByIndexEx(DEBUG_FRAME_DEFAULT, selected);
        auto infos = breakpointInfos();
        publish([&](Snapshot& s) {
            s.state = SessionState::Paused;
            s.stop = stop;
            s.selectedFrame = selected;
            ++s.stops;
            s.current = selected < stack.size() ? stack[selected].where : SourceLocation{};
            s.stack = std::move(stack);
            s.breakpoints = std::move(infos);
        });
    }

    // ---- whose code, and stepping through it ------------------------------------------

    // The bob program or DLL an address is in; null for any other module.
    const std::wstring* bobModule(uint64_t address) {
        const auto it = eng->bobModules.find(moduleOf(address));
        return it == eng->bobModules.end() ? nullptr : &it->second;
    }

    // The user's code: it has source lines, and is neither bob's runtime (which has them too) nor what starts a program.
    bool isUserCode(uint64_t address, const SourceLocation& where, const std::string& function) {
        static const std::set<std::string> startup = {"mainCRTStartup", "wmainCRTStartup", "WinMainCRTStartup", "wWinMainCRTStartup",
                                                      "_DllMainCRTStartup", "dllmain_dispatch", "invoke_main", "__scrt_common_main",
                                                      "__scrt_common_main_seh"};
        if (where.line == 0 || startup.count(function) != 0) {
            return false;
        }
        const std::wstring* bob = bobModule(address);
        if (bob == nullptr) {
            return true;
        }
        const std::wstring file = pathKey(where.file);
        if (endsWith(file, L".bob")) {
            return function != "bobMain";   // compiled around `main`, on its line
        }
        return bob->empty() || file.rfind(*bob, 0) != 0;
    }

    // Where the target is, for a step.
    struct Position {
        uint64_t ip = 0;
        ULONG64 function = 0;
        SourceLocation where;
        bool user = false;
        bool lineStart = false;   // on the first instruction of a line's code
    };

    Position here() {
        Position p;
        ComPtr<IDebugRegisters2> regs;
        ULONG64 ip = 0;
        if (FAILED(eng->client.As(&regs)) || FAILED(regs->GetInstructionOffset(&ip))) {
            return p;
        }
        p.ip = ip;
        wchar_t file[1024] = {};
        wchar_t name[1024] = {};
        ULONG line = 0;
        ULONG64 intoLine = 0;
        ULONG64 intoFunction = 0;
        if (SUCCEEDED(eng->symbols->GetNameByOffsetWide(ip, name, 1024, nullptr, &intoFunction))) {
            p.function = ip - intoFunction;
        }
        if (SUCCEEDED(eng->symbols->GetLineByOffsetWide(ip, &line, file, 1024, nullptr, &intoLine))) {
            p.where.file = std::filesystem::path(file);
            p.where.line = line;
            p.lineStart = intoLine == 0;
        }
        const std::string full = toUtf8(name);
        const size_t bang = full.find('!');
        p.user = isUserCode(ip, p.where, bang == std::string::npos ? full : full.substr(bang + 1));
        return p;
    }

    void beginStep(StepKind kind) {
        const Position p = here();
        // Out of code without source, one step is what was asked for.
        if (!p.user && kind != StepKind::Into) {
            return;
        }
        step.kind = kind;
        step.function = p.function;
        step.line = p.where.line;
        step.budget = kStepBudget;
    }

    HRESULT runOut() { return eng->control->ExecuteWide(DEBUG_OUTCTL_THIS_CLIENT, L"gu", DEBUG_EXECUTE_NOT_LOGGED); }

    // A step stopped here: when this is not the user's code it goes on, and true comes back. Into: through a jump stub (an
    // incremental-link entry, an import thunk) and bob's generated code (dispatch, thunks) into what they call, back out of
    // anything else, and on along the line. Over and out: to the nearest caller that is the user's.
    bool keepStepping() {
        if (--step.budget <= 0) {
            return false;
        }
        const Position p = here();
        const bool into = step.kind == StepKind::Into;
        HRESULT hr = E_FAIL;
        if (p.user) {
            // Back from code that was skipped, in the middle of the line the step began on: there may be more calls in it.
            if (!into || !step.wasOutside || p.lineStart || p.function != step.function || p.where.line != step.line) {
                return false;
            }
            hr = eng->control->SetExecutionStatus(DEBUG_STATUS_STEP_INTO);
        } else {
            step.wasOutside = true;
            if (into && (isJump(p.ip) || (p.where.line == 0 && bobModule(p.ip) != nullptr))) {
                hr = eng->control->SetExecutionStatus(DEBUG_STATUS_STEP_INTO);   // one instruction: there are no lines
            } else if (userCallerBelow()) {
                hr = runOut();
            } else if (step.line != 0) {
                // The last of the user's code has returned (out of main, or of a callback): the program runs on.
                step = {};
                defaultStop = StopKind::Break;
                hr = eng->control->SetExecutionStatus(DEBUG_STATUS_GO);
            }
        }
        if (FAILED(hr)) {
            return false;
        }
        eng->running = true;
        return true;
    }

    bool isJump(uint64_t address) {
        unsigned char code[2] = {};
        ULONG got = 0;
        const bool read = SUCCEEDED(eng->data->ReadVirtual(address, code, sizeof code, &got)) && got == sizeof code;
        return read && (code[0] == 0xE9 || code[0] == 0xEB || (code[0] == 0xFF && code[1] == 0x25));   // jmp rel32/rel8/[rip+x]
    }

    bool userCallerBelow() {
        for (const StackFrame& f : readStack()) {
            if (f.index > 0 && !f.external) {
                return true;
            }
        }
        return false;
    }

    // Starts the target moving; the caller already set the state to Running.
    void go(StopKind expected, const std::function<HRESULT(Engine&)>& action) {
        defaultStop = expected;
        step = {};
        pending = {};
        HRESULT hr = action(*eng);
        if (FAILED(hr)) {
            publish([&](Snapshot& s) {
                s.state = SessionState::Paused;
                s.error = hrText("run control failed", hr);
            });
            return;
        }
        eng->running = true;
    }

    // NatVis next to the engine DLL (cppdebug_copy_dbgeng copies it); without it dx shows raw members.
    void loadNatvis() {
        wchar_t path[MAX_PATH] = {};
        HMODULE dll = ::GetModuleHandleW(L"dbgeng.dll");
        if (!dll || !::GetModuleFileNameW(dll, path, MAX_PATH)) {
            return;
        }
        std::filesystem::path dir = std::filesystem::path(path).parent_path() / L"Visualizers";
        for (const wchar_t* file : {L"stl.natvis", L"windows.natvis"}) {
            if (std::filesystem::exists(dir / file)) {
                runCaptured(".nvload \"" + toUtf8((dir / file).wstring()) + "\"");
            }
        }
    }

    std::string runCaptured(const std::string& command) {
        std::string text;
        capture = &text;
        eng->control->ExecuteWide(DEBUG_OUTCTL_THIS_CLIENT, toWide(command).c_str(), DEBUG_EXECUTE_NOT_LOGGED);
        capture = nullptr;
        return text;
    }

    // Runs fn on the engine thread when the target is paused.
    template <class F>
    Result whenPaused(F fn) {
        {
            std::lock_guard<std::mutex> lock(mu);
            if (snap.state != SessionState::Paused) {
                return Result::fail("target is not paused");
            }
        }
        return call([this, fn]() -> Result {
            if (!eng) {
                return Result::fail("no target");
            }
            return fn();
        });
    }

    // ---- public-side helpers ----------------------------------------------------------

    Result runControl(StopKind expected, std::function<HRESULT(Engine&)> action) {
        {
            std::lock_guard<std::mutex> lock(mu);
            if (snap.state != SessionState::Paused) {
                return Result::fail("target is not paused");
            }
            if (dumpMode) {
                return Result::fail("a dump file cannot run");
            }
            snap.state = SessionState::Running;
            snap.error.clear();
            ++snap.version;
        }
        post([this, expected, action = std::move(action)] { go(expected, action); });
        return {};
    }
};

DebugSession::DebugSession() : impl_(std::make_unique<Impl>()) {}

DebugSession::~DebugSession() = default;

Result DebugSession::launch(const LaunchOptions& options) {
    if (!options.host.empty()) {
        return Result::fail("the program is on " + options.host + ", not on this computer");
    }
    if (!options.core.empty()) {
        return Result::fail("Windows' debugger opens no core dumps");
    }
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        if (impl_->snap.state != SessionState::Idle && impl_->snap.state != SessionState::Exited) {
            return Result::fail("a target is already being debugged");
        }
        if (!std::filesystem::exists(options.exe)) {
            return Result::fail("executable not found: " + options.exe.string());
        }
        impl_->snap.state = SessionState::Launching;
        impl_->dumpMode = false;
        impl_->snap.error.clear();
        impl_->snap.exitCode.reset();
        impl_->snap.stop = {};
        ++impl_->snap.version;
    }
    Impl* impl = impl_.get();
    impl->post([impl, options] { impl->doLaunch(options); });
    return {};
}

Result DebugSession::attach(uint32_t pid, const paths::SymbolPath& symbolPath) {
    Impl* impl = impl_.get();
    {
        std::lock_guard<std::mutex> lock(impl->mu);
        if (impl->snap.state != SessionState::Idle && impl->snap.state != SessionState::Exited) {
            return Result::fail("a target is already being debugged");
        }
        impl->snap.state = SessionState::Launching;
        impl->dumpMode = false;
        impl->snap.error.clear();
        impl->snap.exitCode.reset();
        impl->snap.stop = {};
        ++impl->snap.version;
    }
    impl->post([impl, pid, symbolPath] { impl->doAttach(pid, symbolPath); });
    return {};
}

Result DebugSession::openDump(const paths::CheckedPath& dump, const paths::SymbolPath& symbolPath) {
    Impl* impl = impl_.get();
    {
        std::lock_guard<std::mutex> lock(impl->mu);
        if (impl->snap.state != SessionState::Idle && impl->snap.state != SessionState::Exited) {
            return Result::fail("a target is already being debugged");
        }
        if (dump.kind() == paths::PathKind::Empty || dump.kind() == paths::PathKind::Url || dump.kind() == paths::PathKind::Device) {
            return Result::fail(std::string("not a dump file path (") + paths::kindName(dump.kind()) + ")");
        }
        if (!std::filesystem::exists(dump.str())) {
            return Result::fail("dump not found: " + toUtf8(dump.str()));
        }
        impl->snap.state = SessionState::Launching;
        impl->dumpMode = true;
        impl->snap.error.clear();
        impl->snap.exitCode.reset();
        impl->snap.stop = {};
        ++impl->snap.version;
    }
    impl->post([impl, dump, symbolPath] { impl->doOpenDump(dump, symbolPath); });
    return {};
}

Result DebugSession::detach() {
    Impl* impl = impl_.get();
    return impl->call([impl]() -> Result {
        if (!impl->eng) {
            return Result::fail("no target");
        }
        impl->endSession(true);
        impl->publish([](Snapshot& s) {
            s.state = SessionState::Exited;
            s.stack.clear();
            s.current = {};
        });
        return Result{};
    });
}

Result DebugSession::breakNow() {
    Impl* impl = impl_.get();
    {
        std::lock_guard<std::mutex> lock(impl->mu);
        if (impl->snap.state != SessionState::Running) {
            return Result::fail("target is not running");
        }
    }
    // SetInterrupt did nothing while the engine thread polls WaitForEvent; break the process directly,
    // the engine sees the resulting breakpoint event.
    std::lock_guard<std::mutex> lock(impl->ctlMu);
    if (!impl->targetProcess) {
        return Result::fail("no target");
    }
    return ::DebugBreakProcess(impl->targetProcess) ? Result{} : Result::fail("DebugBreakProcess failed");
}

void DebugSession::setExceptionPolicy(const ExceptionPolicy& policy) {
    impl_->policyCpp = policy.breakOnCpp;
    impl_->policyOther = policy.breakOnOtherFirstChance;
    impl_->policyBobTraps = policy.breakOnBobTraps;
    impl_->policyBobContracts = policy.breakOnBobContracts;
}

void DebugSession::terminate() {
    Impl* impl = impl_.get();
    impl->call([impl] {
        if (impl->eng) {
            impl->endSession();
        }
        impl->publish([](Snapshot& s) {
            if (s.state != SessionState::Idle) {
                s.state = SessionState::Exited;
            }
            s.stack.clear();
            s.current = {};
        });
        return 0;
    });
}

Result DebugSession::resume() {
    Impl* impl = impl_.get();
    // After an exception stop, continuing passes the exception to the program (a handler, or the crash).
    return impl->runControl(StopKind::Break, [impl](Impl::Engine& e) {
        return e.control->SetExecutionStatus(impl->lastStopKind == StopKind::Exception ? DEBUG_STATUS_GO_NOT_HANDLED
                                                                                      : DEBUG_STATUS_GO);
    });
}

Result DebugSession::stepOver() {
    Impl* impl = impl_.get();
    return impl->runControl(StopKind::Step, [impl](Impl::Engine& e) {
        impl->beginStep(Impl::StepKind::Over);
        return e.control->SetExecutionStatus(DEBUG_STATUS_STEP_OVER);
    });
}

Result DebugSession::stepInto() {
    Impl* impl = impl_.get();
    return impl->runControl(StopKind::Step, [impl](Impl::Engine& e) {
        impl->beginStep(Impl::StepKind::Into);
        return e.control->SetExecutionStatus(DEBUG_STATUS_STEP_INTO);
    });
}

Result DebugSession::stepOut() {
    Impl* impl = impl_.get();
    return impl->runControl(StopKind::Step, [impl](Impl::Engine&) {
        impl->beginStep(Impl::StepKind::Out);
        return impl->runOut();
    });
}

Result DebugSession::addBreakpoint(const BreakpointSpec& spec, uint32_t* id) {
    Impl* impl = impl_.get();
    uint32_t newId = impl->call([impl, spec] {
        Impl::BpRec rec;
        {
            std::lock_guard<std::mutex> lock(impl->mu);
            rec.id = impl->nextBpId++;
        }
        rec.file = spec.file;
        rec.line = spec.line;
        rec.condition = spec.condition;
        rec.hitCount = spec.hitCount;
        if (impl->eng && impl->eng->initialDone) {
            impl->resolve(rec);
        }
        uint32_t result = rec.id;
        impl->bps.push_back(std::move(rec));
        auto infos = impl->breakpointInfos();
        impl->publish([&](Snapshot& s) { s.breakpoints = std::move(infos); });
        return result;
    });
    if (id) {
        *id = newId;
    }
    return {};
}

Result DebugSession::addDataBreakpoint(const DataBreakpointSpec& spec, uint32_t* id) {
    Impl* impl = impl_.get();
    return impl->whenPaused([impl, spec, id] {
        Impl::BpRec rec;
        {
            std::lock_guard<std::mutex> lock(impl->mu);
            rec.id = impl->nextBpId++;
        }
        rec.kind = BreakpointKind::Data;
        rec.address = spec.address;
        rec.size = spec.size;
        rec.access = spec.access;
        if (!impl->insertData(rec)) {
            return Result::fail("the engine rejected the data breakpoint (size/alignment/hardware slots)");
        }
        if (id) {
            *id = rec.id;
        }
        impl->bps.push_back(std::move(rec));
        auto infos = impl->breakpointInfos();
        impl->publish([&](Snapshot& s) { s.breakpoints = std::move(infos); });
        return Result{};
    });
}

Result DebugSession::removeBreakpoint(uint32_t id) {
    Impl* impl = impl_.get();
    bool found = impl->call([impl, id] {
        for (size_t i = 0; i < impl->bps.size(); ++i) {
            if (impl->bps[i].id == id) {
                impl->removePlaces(impl->bps[i].places);
                impl->bps.erase(impl->bps.begin() + (std::ptrdiff_t)i);
                auto infos = impl->breakpointInfos();
                impl->publish([&](Snapshot& s) { s.breakpoints = std::move(infos); });
                return true;
            }
        }
        return false;
    });
    return found ? Result{} : Result::fail("no such breakpoint");
}

Result DebugSession::setBreakpointEnabled(uint32_t id, bool enabled) {
    Impl* impl = impl_.get();
    bool found = impl->call([impl, id, enabled] {
        for (auto& r : impl->bps) {
            if (r.id != id) {
                continue;
            }
            r.enabled = enabled;
            for (const Impl::Place& p : r.places) {
                if (enabled) {
                    p.bp->AddFlags(DEBUG_BREAKPOINT_ENABLED);
                } else {
                    p.bp->RemoveFlags(DEBUG_BREAKPOINT_ENABLED);
                }
            }
            auto infos = impl->breakpointInfos();
            impl->publish([&](Snapshot& s) { s.breakpoints = std::move(infos); });
            return true;
        }
        return false;
    });
    return found ? Result{} : Result::fail("no such breakpoint");
}

Snapshot DebugSession::snapshot() const {
    std::lock_guard<std::mutex> lock(impl_->mu);
    return impl_->snap;
}

Snapshot DebugSession::waitForStop(std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(impl_->mu);
    impl_->cv.wait_for(lock, timeout, [this] {
        SessionState s = impl_->snap.state;
        return s == SessionState::Paused || s == SessionState::Exited || s == SessionState::Idle;
    });
    return impl_->snap;
}

Result DebugSession::selectThread(uint32_t engineId) {
    Impl* impl = impl_.get();
    return impl->whenPaused([impl, engineId] {
        ComPtr<IDebugSystemObjects4> sys;
        impl->eng->client->QueryInterface(IID_IDebugSystemObjects4, (void**)sys.GetAddressOf());
        if (!sys || FAILED(sys->SetCurrentThreadId(engineId))) {
            return Result::fail("no such thread");
        }
        impl->eng->symbols->SetScopeFrameByIndex(0);
        auto stack = impl->readStack();
        impl->publish([&](Snapshot& s) {
            s.selectedFrame = 0;
            s.current = stack.empty() ? SourceLocation{} : stack.front().where;
            s.stack = std::move(stack);
        });
        return Result{};
    });
}

Result DebugSession::selectFrame(uint32_t index) {
    Impl* impl = impl_.get();
    return impl->whenPaused([impl, index] {
        HRESULT hr = impl->eng->symbols->SetScopeFrameByIndexEx(DEBUG_FRAME_DEFAULT, index);
        if (FAILED(hr)) {
            return Result::fail(hrText("no such frame", hr));
        }
        std::lock_guard<std::mutex> lock(impl->mu);
        impl->snap.selectedFrame = index;   // the target did not move: the version stays
        return Result{};
    });
}

Result DebugSession::locals(std::vector<Variable>& out) {
    Impl* impl = impl_.get();
    return impl->whenPaused([impl, &out] {
        out.clear();
        for (const char* group : {"@$curframe.Parameters", "@$curframe.LocalVariables"}) {
            std::string text = impl->runCaptured(std::string("dx -r1 ") + group);
            for (auto& v : childRows(text, "", 1000)) {
                // Plain names resolve in the current scope.
                v.expression = isPlainDxName(v.name) ? v.name : std::string(group) + ".@\"" + v.name + "\"";
                out.push_back(std::move(v));
            }
        }
        // dx sorts by name; a bob message's receiver comes first.
        std::stable_partition(out.begin(), out.end(), [](const Variable& v) { return v.name == "self"; });
        return Result{};
    });
}

Result DebugSession::children(const std::string& expression, std::vector<Variable>& out, size_t maxChildren) {
    Impl* impl = impl_.get();
    return impl->whenPaused([impl, &expression, &out, maxChildren] {
        std::string text = impl->runCaptured("dx -r1 " + expression);
        std::string error;
        if (dxError(text, error)) {
            return Result::fail(error);
        }
        out = childRows(text, expression, maxChildren);
        return Result{};
    });
}

EvalResult DebugSession::evaluate(const std::string& expression) {
    Impl* impl = impl_.get();
    EvalResult result;
    Result r = impl->whenPaused([&] {
        std::string text = impl->runCaptured("dx -r0 " + expression);
        if (dxError(text, result.error)) {
            return Result{};
        }
        auto rows = parseDx(text);
        if (rows.empty()) {
            result.error = "no result";
            return Result{};
        }
        result.ok = true;
        result.type = rows[0].var.type;
        result.value = rows[0].var.value;
        return Result{};
    });
    if (!r.ok) {
        result.error = r.error;
    }
    return result;
}

Result DebugSession::readMemory(uint64_t address, size_t length, std::vector<uint8_t>& out) {
    Impl* impl = impl_.get();
    return impl->whenPaused([impl, address, length, &out] {
        ComPtr<IDebugDataSpaces4> data;
        impl->eng->client->QueryInterface(IID_IDebugDataSpaces4, (void**)data.GetAddressOf());
        if (!data) {
            return Result::fail("data spaces unavailable");
        }
        out.assign(length, 0);
        ULONG got = 0;
        HRESULT hr = data->ReadVirtual(address, out.data(), (ULONG)length, &got);
        out.resize(got);
        return FAILED(hr) ? Result::fail(hrText("memory not readable", hr)) : Result{};
    });
}

Result DebugSession::registers(std::vector<RegisterValue>& out) {
    Impl* impl = impl_.get();
    return impl->whenPaused([impl, &out] {
        ComPtr<IDebugRegisters2> regs;
        impl->eng->client->QueryInterface(IID_IDebugRegisters2, (void**)regs.GetAddressOf());
        ULONG count = 0;
        if (!regs || FAILED(regs->GetNumberRegisters(&count))) {
            return Result::fail("registers unavailable");
        }
        out.clear();
        for (ULONG i = 0; i < count; ++i) {
            wchar_t name[64] = {};
            DEBUG_VALUE v = {};
            if (FAILED(regs->GetDescriptionWide(i, name, 64, nullptr, nullptr)) || FAILED(regs->GetValue(i, &v))) {
                continue;
            }
            RegisterValue rv;
            rv.name = toUtf8(name);
            if (v.Type == DEBUG_VALUE_INT64) {
                rv.value = v.I64;
            } else if (v.Type == DEBUG_VALUE_INT32) {
                rv.value = v.I32;
            } else if (v.Type == DEBUG_VALUE_INT16) {
                rv.value = v.I16;
            } else if (v.Type == DEBUG_VALUE_INT8) {
                rv.value = v.I8;
            } else {
                continue; // vector/float registers: later
            }
            out.push_back(std::move(rv));
        }
        return Result{};
    });
}

Result DebugSession::modules(std::vector<ModuleInfo>& out) {
    Impl* impl = impl_.get();
    return impl->whenPaused([impl, &out] {
        auto& sym = *impl->eng->symbols.Get();
        ULONG loaded = 0, unloaded = 0;
        if (FAILED(sym.GetNumberModules(&loaded, &unloaded))) {
            return Result::fail("modules unavailable");
        }
        out.clear();
        for (ULONG i = 0; i < loaded; ++i) {
            ULONG64 base = 0;
            DEBUG_MODULE_PARAMETERS params = {};
            wchar_t name[256] = {};
            wchar_t image[1024] = {};
            if (FAILED(sym.GetModuleByIndex(i, &base)) || FAILED(sym.GetModuleParameters(1, &base, 0, &params))) {
                continue;
            }
            sym.GetModuleNameStringWide(DEBUG_MODNAME_MODULE, i, base, name, 256, nullptr);
            sym.GetModuleNameStringWide(DEBUG_MODNAME_IMAGE, i, base, image, 1024, nullptr);
            ModuleInfo m;
            m.name = toUtf8(name);
            m.image = image;
            m.base = base;
            m.size = params.Size;
            switch (params.SymbolType) {
            case DEBUG_SYMTYPE_PDB:
            case DEBUG_SYMTYPE_DIA:
                m.symbols = "pdb";
                break;
            case DEBUG_SYMTYPE_DEFERRED:
                m.symbols = "deferred";
                break;
            case DEBUG_SYMTYPE_EXPORT:
                m.symbols = "export";
                break;
            default:
                m.symbols = "none";
                break;
            }
            out.push_back(std::move(m));
        }
        return Result{};
    });
}

Result DebugSession::threads(std::vector<ThreadInfo>& out) {
    Impl* impl = impl_.get();
    return impl->whenPaused([impl, &out] {
        ComPtr<IDebugSystemObjects4> sys;
        impl->eng->client->QueryInterface(IID_IDebugSystemObjects4, (void**)sys.GetAddressOf());
        ULONG count = 0;
        if (!sys || FAILED(sys->GetNumberThreads(&count))) {
            return Result::fail("threads unavailable");
        }
        std::vector<ULONG> ids(count), sysIds(count);
        ULONG current = 0;
        sys->GetCurrentThreadId(&current);
        if (count && FAILED(sys->GetThreadIdsByIndex(0, count, ids.data(), sysIds.data()))) {
            return Result::fail("threads unavailable");
        }
        out.clear();
        for (ULONG i = 0; i < count; ++i) {
            out.push_back({ids[i], sysIds[i], ids[i] == current});
        }
        return Result{};
    });
}

Result DebugSession::disassemble(uint64_t address, uint32_t count, std::vector<std::string>& out) {
    Impl* impl = impl_.get();
    return impl->whenPaused([impl, address, count, &out] {
        out.clear();
        ULONG64 at = address;
        for (uint32_t i = 0; i < count; ++i) {
            wchar_t line[512] = {};
            ULONG64 next = 0;
            if (FAILED(impl->eng->control->DisassembleWide(at, 0, line, 512, nullptr, &next))) {
                return out.empty() ? Result::fail("cannot disassemble") : Result{};
            }
            out.push_back(trim(toUtf8(line)));
            at = next;
        }
        return Result{};
    });
}

std::string DebugSession::execute(const std::string& command) {
    Impl* impl = impl_.get();
    std::string text;
    impl->whenPaused([&] {
        text = impl->runCaptured(command);
        return Result{};
    });
    return text;
}

std::string DebugSession::console() const {
    std::lock_guard<std::mutex> lock(impl_->mu);
    return impl_->consoleText;
}

} // namespace dbg
