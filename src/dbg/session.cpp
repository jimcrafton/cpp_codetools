// DebugSession on dbgeng. One engine thread owns every COM pointer; it drains a command queue and
// polls WaitForEvent with a short timeout while the target runs. No COM pointer leaves this file.
#include "dbg/session.h"

#include <windows.h>
#include <dbghelp.h> // SYMOPT_*
#include <dbgeng.h>
#include <wrl/client.h>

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
        rows.push_back(std::move(row));
    }
    return rows;
}

// Child rows (the shallowest indented ones) of a `dx -r1` result.
std::vector<Variable> childRows(const std::string& text, const std::string& parentExpr, size_t maxChildren) {
    auto rows = parseDx(text);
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
        r.var.expression = parentExpr + (index ? "" : ".") + r.var.name;
        out.push_back(std::move(r.var));
    }
    return out;
}

bool dxError(const std::string& text, std::string& message) {
    if (text.find("***") != std::string::npos) {
        message = "unknown symbol or type information missing";
        return true;
    }
    size_t e = text.find("Error:");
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
        ComPtr<IDebugControl4> control;
        ComPtr<IDebugSymbols3> symbols;
        ComPtr<IDebugDataSpaces4> data;
        bool running = false;
        bool initialDone = false;
        bool isDump = false;
        std::set<ULONG64> pdbChecked;           // module bases whose recorded PDB path was looked at
        std::set<std::wstring> symbolFolders;   // folders appended to the symbol path (lower case)
        std::map<ULONG64, std::string> dumpPdbPaths;   // a dump's module list: base -> recorded PDB path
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
        IDebugBreakpoint2* bp = nullptr; // owned by the engine; null until inserted, dead after EndSession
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
                    DEBUG_EVENT_LOAD_MODULE;
            return S_OK;
        }
        STDMETHOD(Breakpoint)(PDEBUG_BREAKPOINT2 bp) override {
            owner->pending.kind = StopKind::Breakpoint;
            ULONG engineId = 0;
            if (bp && SUCCEEDED(bp->GetId(&engineId))) {
                for (auto& r : owner->bps) {
                    ULONG rid = 0;
                    if (r.bp && SUCCEEDED(r.bp->GetId(&rid)) && rid == engineId) {
                        owner->pending.breakpointId = r.id;
                    }
                }
            }
            // Not BREAK: let the engine run the breakpoint's command (conditions) and pass count first.
            return DEBUG_STATUS_NO_CHANGE;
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
            return DEBUG_STATUS_NO_CHANGE;
        }
        STDMETHOD(UnloadModule)(PCWSTR, ULONG64) override { return DEBUG_STATUS_NO_CHANGE; }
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
    int stepIntoBudget = 0;   // > 0 while a step into may still move past code without source
    static constexpr int kStepIntoBudget = 16;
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
            info.pending = true;
            if (r.bp) {
                ULONG flags = 0;
                ULONG64 addr = 0;
                if (SUCCEEDED(r.bp->GetFlags(&flags)) && !(flags & DEBUG_BREAKPOINT_DEFERRED) &&
                    SUCCEEDED(r.bp->GetOffset(&addr))) {
                    info.pending = false;
                    info.bound.address = addr;
                    lineAt(addr, info.bound);
                }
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
        DEBUG_STACK_FRAME frames[kMaxFrames] = {};
        ULONG filled = 0;
        if (FAILED(eng->control->GetStackTrace(0, 0, 0, frames, kMaxFrames, &filled))) {
            return out;
        }
        for (ULONG i = 0; i < filled; ++i) {
            StackFrame f;
            f.index = i;
            f.ip = frames[i].InstructionOffset;
            uint64_t lookup = i == 0 ? f.ip : f.ip - 1; // caller frames: the call, not the return address
            wchar_t name[512] = {};
            if (SUCCEEDED(eng->symbols->GetNameByOffsetWide(lookup, name, 512, nullptr, nullptr))) {
                std::string full = toUtf8(name);
                size_t bang = full.find('!');
                f.module = bang == std::string::npos ? std::string() : full.substr(0, bang);
                f.function = bang == std::string::npos ? full : full.substr(bang + 1);
            }
            lineAt(lookup, f.where);
            f.where.address = f.ip;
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
        for (auto& r : bps) {
            r.bp = nullptr; // the engine freed them
        }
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
        e->client->QueryInterface(IID_IDebugControl4, (void**)e->control.GetAddressOf());
        e->client->QueryInterface(IID_IDebugSymbols3, (void**)e->symbols.GetAddressOf());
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
        if (appendSymbolFolder(*folder)) {
            rebindPending();
        }
    }

    // A source breakpoint waiting for a module was evaluated before its load event reached followRecordedPdb, so it
    // missed the folder just added: evaluating it again finds the module's (still deferred) symbols there.
    void rebindPending() {
        for (auto& r : bps) {
            ULONG flags = 0;
            if (r.bp == nullptr || r.kind != BreakpointKind::Source || FAILED(r.bp->GetFlags(&flags)) ||
                !(flags & DEBUG_BREAKPOINT_DEFERRED)) {
                continue;
            }
            r.bp->SetOffsetExpressionWide(lineExpression(r).c_str());
        }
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
            std::lock_guard<std::mutex> lock(ctlMu);
            targetProcess = (HANDLE)handle;
        }
    }

    // After the first stop: breakpoints requested before launch.
    void insertAll() {
        for (auto& r : bps) {
            if (!r.bp) {
                insert(r);
            }
        }
    }

    // A resolved source breakpoint must land on a real line of the requested file (a line past the end
    // otherwise binds to a compiler "hidden line" marker). Deferred ones are fine: they bind later.
    bool boundToRealLine(IDebugBreakpoint2* bp, const BpRec& r) {
        ULONG flags = 0;
        ULONG64 addr = 0;
        if (FAILED(bp->GetFlags(&flags)) || (flags & DEBUG_BREAKPOINT_DEFERRED)) {
            return true;
        }
        if (FAILED(bp->GetOffset(&addr))) {
            return false;
        }
        SourceLocation where;
        if (!lineAt(addr, where) || where.line == 0xFEEFEE || where.line == 0xF00F00) {
            return false;
        }
        return _wcsicmp(where.file.filename().c_str(), r.file.filename().c_str()) == 0;
    }

    // Backtick source-line form; a not-yet-loaded module leaves it deferred until the module loads.
    static std::wstring lineExpression(const BpRec& r) {
        return L"`" + r.file.filename().wstring() + L":" + std::to_wstring(r.line) + L"`";
    }

    bool insert(BpRec& r) {
        bool data = r.kind == BreakpointKind::Data;
        IDebugBreakpoint2* bp = nullptr;
        if (FAILED(eng->control->AddBreakpoint2(data ? DEBUG_BREAKPOINT_DATA : DEBUG_BREAKPOINT_CODE, DEBUG_ANY_ID,
                                                &bp)) ||
            !bp) {
            return false;
        }
        if (data) {
            ULONG access = r.access == DataAccess::Write       ? DEBUG_BREAK_WRITE
                           : r.access == DataAccess::ReadWrite ? (DEBUG_BREAK_READ | DEBUG_BREAK_WRITE)
                                                               : DEBUG_BREAK_EXECUTE;
            if (FAILED(bp->SetOffset(r.address)) || FAILED(bp->SetDataParameters(r.size, access))) {
                eng->control->RemoveBreakpoint2(bp);
                return false;
            }
        } else {
            bp->SetOffsetExpressionWide(lineExpression(r).c_str());
            if (!boundToRealLine(bp, r)) {
                eng->control->RemoveBreakpoint2(bp);
                return false;
            }
        }
        if (!r.condition.empty()) {
            std::wstring cmd = L"j (@@c++(" + toWide(r.condition) + L")) '';'gc'";
            bp->SetCommandWide(cmd.c_str());
        }
        if (r.hitCount > 0) {
            bp->SetPassCount(r.hitCount);
        }
        bp->AddFlags(DEBUG_BREAKPOINT_ENABLED);
        r.bp = bp;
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
        if (stop.kind == StopKind::Step && stepIntoBudget > 0 && stepPastCodeWithoutSource()) {
            return;   // still stepping
        }
        stepIntoBudget = 0;
        lastStopKind = stop.kind;
        if (!eng->initialDone) {
            eng->initialDone = true;
            stop.kind = StopKind::InitialBreak;
            followAllRecordedPdbs();   // before anything loads symbols
            loadNatvis();
            insertAll();
            recordTargetProcess();
        }
        eng->symbols->SetScopeFrameByIndex(0); // dx/locals scope follows the top frame after every stop
        auto stack = readStack();
        auto infos = breakpointInfos();
        publish([&](Snapshot& s) {
            s.state = SessionState::Paused;
            s.stop = stop;
            s.current = stack.empty() ? SourceLocation{} : stack.front().where;
            s.stack = std::move(stack);
            s.breakpoints = std::move(infos);
        });
    }

    // A step into that stopped where there is no source line goes on: through a jump stub (an incremental-link ILT
    // entry or an import thunk) into its target, out of any other function. False: stop here.
    bool stepPastCodeWithoutSource() {
        --stepIntoBudget;
        DEBUG_STACK_FRAME frame{};
        ULONG filled = 0;
        if (FAILED(eng->control->GetStackTrace(0, 0, 0, &frame, 1, &filled)) || filled == 0) {
            return false;
        }
        ULONG line = 0;
        if (SUCCEEDED(eng->symbols->GetLineByOffset(frame.InstructionOffset, &line, nullptr, 0, nullptr, nullptr)) && line != 0) {
            return false;
        }
        unsigned char code[2] = {};
        ULONG got = 0;
        const bool read = SUCCEEDED(eng->data->ReadVirtual(frame.InstructionOffset, code, sizeof code, &got)) && got == sizeof code;
        const bool jump = read && (code[0] == 0xE9 || code[0] == 0xEB || (code[0] == 0xFF && code[1] == 0x25));   // jmp rel32/rel8/[rip+x]
        const HRESULT hr = jump ? eng->control->SetExecutionStatus(DEBUG_STATUS_STEP_INTO)
                                : eng->control->ExecuteWide(DEBUG_OUTCTL_THIS_CLIENT, L"gu", DEBUG_EXECUTE_NOT_LOGGED);
        if (FAILED(hr)) {
            return false;
        }
        eng->running = true;
        return true;
    }

    // Starts the target moving; the caller already set the state to Running.
    void go(StopKind expected, const std::function<HRESULT(Engine&)>& action) {
        defaultStop = expected;
        stepIntoBudget = 0;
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
    return impl_->runControl(StopKind::Step,
                             [](Impl::Engine& e) { return e.control->SetExecutionStatus(DEBUG_STATUS_STEP_OVER); });
}

Result DebugSession::stepInto() {
    Impl* impl = impl_.get();
    return impl->runControl(StopKind::Step, [impl](Impl::Engine& e) {
        impl->stepIntoBudget = Impl::kStepIntoBudget;
        return e.control->SetExecutionStatus(DEBUG_STATUS_STEP_INTO);
    });
}

Result DebugSession::stepOut() {
    return impl_->runControl(StopKind::Step, [](Impl::Engine& e) {
        return e.control->ExecuteWide(DEBUG_OUTCTL_THIS_CLIENT, L"gu", DEBUG_EXECUTE_NOT_LOGGED);
    });
}

Result DebugSession::addBreakpoint(const std::filesystem::path& file, uint32_t line, uint32_t* id) {
    BreakpointSpec spec;
    spec.file = file;
    spec.line = line;
    return addBreakpoint(spec, id);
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
            impl->insert(rec);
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
        if (!impl->insert(rec)) {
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
                if (impl->bps[i].bp && impl->eng) {
                    impl->eng->control->RemoveBreakpoint2(impl->bps[i].bp);
                }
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
            s.current = stack.empty() ? SourceLocation{} : stack.front().where;
            s.stack = std::move(stack);
        });
        return Result{};
    });
}

Result DebugSession::selectFrame(uint32_t index) {
    Impl* impl = impl_.get();
    return impl->whenPaused([impl, index] {
        HRESULT hr = impl->eng->symbols->SetScopeFrameByIndex(index);
        return FAILED(hr) ? Result::fail(hrText("no such frame", hr)) : Result{};
    });
}

Result DebugSession::locals(std::vector<Variable>& out) {
    Impl* impl = impl_.get();
    return impl->whenPaused([impl, &out] {
        out.clear();
        for (const char* group : {"@$curframe.Parameters", "@$curframe.LocalVariables"}) {
            std::string text = impl->runCaptured(std::string("dx -r1 ") + group);
            for (auto& v : childRows(text, "", 1000)) {
                v.expression = v.name; // plain names resolve in the current scope
                out.push_back(std::move(v));
            }
        }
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
