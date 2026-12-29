#include "build/process.h"

#include "text.h"

#include <windows.h>

#include <algorithm>
#include <cwctype>
#include <memory>

namespace build {

bool NoCaseLess::operator()(const std::string& a, const std::string& b) const {
    return ::CompareStringOrdinal(text::widen(a).c_str(), -1, text::widen(b).c_str(), -1, TRUE) == CSTR_LESS_THAN;
}

Environment currentEnvironment() {
    Environment env;
    wchar_t* block = ::GetEnvironmentStringsW();
    if (block == nullptr) {
        return env;
    }
    for (const wchar_t* p = block; *p != L'\0'; p += wcslen(p) + 1) {
        const std::wstring entry(p);
        const size_t eq = entry.find(L'=', 1);   // "=C:=C:\x" entries start with '='
        if (eq != std::wstring::npos && entry[0] != L'=') {
            env[text::narrow(entry.substr(0, eq))] = text::narrow(entry.substr(eq + 1));
        }
    }
    ::FreeEnvironmentStringsW(block);
    return env;
}

std::string quoteArgument(const std::string& arg) {
    if (!arg.empty() && arg.find_first_of(" \t\"") == std::string::npos) {
        return arg;
    }
    std::string out = "\"";
    size_t backslashes = 0;
    for (char c : arg) {
        if (c == '\\') {
            ++backslashes;
            continue;
        }
        if (c == '"') {
            out.append(backslashes * 2 + 1, '\\');
        } else {
            out.append(backslashes, '\\');
        }
        backslashes = 0;
        out += c;
    }
    out.append(backslashes * 2, '\\');
    out += '"';
    return out;
}

std::string commandLine(const std::vector<std::string>& args) {
    std::string out;
    for (const std::string& a : args) {
        if (!out.empty()) {
            out += ' ';
        }
        out += quoteArgument(a);
    }
    return out;
}

std::filesystem::path findOnPath(const std::string& exe, const Environment& env) {
    auto it = env.find("PATH");
    if (it == env.end()) {
        return {};
    }
    std::filesystem::path name = std::filesystem::u8path(exe);
    if (!name.has_extension()) {
        name += ".exe";
    }
    const std::string& path = it->second;
    size_t start = 0;
    while (start <= path.size()) {
        size_t end = path.find(';', start);
        if (end == std::string::npos) {
            end = path.size();
        }
        std::string dir = text::trim(path.substr(start, end - start));
        if (dir.size() >= 2 && dir.front() == '"' && dir.back() == '"') {
            dir = dir.substr(1, dir.size() - 2);
        }
        if (!dir.empty()) {
            const std::filesystem::path candidate = std::filesystem::u8path(dir) / name;
            std::error_code ec;
            if (std::filesystem::is_regular_file(candidate, ec)) {
                return candidate;
            }
        }
        start = end + 1;
    }
    return {};
}

namespace {

// pump() looks at the pipe every 15 ms: with the default 4 KB, a program that writes more waits for it each time.
constexpr DWORD kOutputPipeBytes = 1 << 20;

std::wstring environmentBlock(const Environment& env) {
    // CreateProcess wants the block sorted case-insensitively, which the map already is.
    std::wstring block;
    for (const auto& [name, value] : env) {
        block += text::widen(name) + L"=" + text::widen(value);
        block += L'\0';
    }
    block += L'\0';
    return block;
}

struct HandleCloser {
    void operator()(void* h) const {
        if (h != nullptr && h != INVALID_HANDLE_VALUE) {
            ::CloseHandle(h);
        }
    }
};
using Handle = std::unique_ptr<void, HandleCloser>;

std::string lastError(const char* what) {
    const DWORD code = ::GetLastError();
    wchar_t* buffer = nullptr;
    ::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0,
                     reinterpret_cast<wchar_t*>(&buffer), 0, nullptr);
    std::string message = buffer != nullptr ? text::trim(text::narrow(buffer)) : "error " + std::to_string(code);
    ::LocalFree(buffer);
    return std::string(what) + ": " + message;
}

} // namespace

Process::~Process() {
    kill();
    wait();
}

bool Process::start(const ProcessOptions& options, LineHandler onLine, ExitHandler onExit, std::string& error) {
    wait();   // a previous run's worker
    if (options.args.empty() && options.rawCommandLine.empty()) {
        error = "no program to run";
        return false;
    }
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    HANDLE readRaw = nullptr;
    HANDLE writeRaw = nullptr;
    if (!::CreatePipe(&readRaw, &writeRaw, &inherit, kOutputPipeBytes)) {
        error = lastError("CreatePipe");
        return false;
    }
    Handle read(readRaw);
    Handle write(writeRaw);
    ::SetHandleInformation(readRaw, HANDLE_FLAG_INHERIT, 0);
    Handle nul(::CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr));

    // Optional stderr pipe (its own lines) and stdin pipe (Process::write). Our ends are not inherited.
    Handle errorRead;
    Handle errorWrite;
    if (options.errorLines) {
        HANDLE r = nullptr;
        HANDLE w = nullptr;
        if (!::CreatePipe(&r, &w, &inherit, kOutputPipeBytes)) {
            error = lastError("CreatePipe");
            return false;
        }
        errorRead.reset(r);
        errorWrite.reset(w);
        ::SetHandleInformation(r, HANDLE_FLAG_INHERIT, 0);
    }
    Handle inputRead;
    Handle inputWrite;
    if (options.input) {
        HANDLE r = nullptr;
        HANDLE w = nullptr;
        if (!::CreatePipe(&r, &w, &inherit, kInputPipeBytes)) {
            error = lastError("CreatePipe");
            return false;
        }
        inputRead.reset(r);
        inputWrite.reset(w);
        ::SetHandleInformation(w, HANDLE_FLAG_INHERIT, 0);
    }
    HANDLE childInput = options.input ? inputRead.get() : nul.get();
    HANDLE childError = options.errorLines ? errorWrite.get() : writeRaw;

    Handle job(::CreateJobObjectW(nullptr, nullptr));
    if (!job) {
        error = lastError("CreateJobObject");
        return false;
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (options.lowPriority) {
        limits.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_PRIORITY_CLASS;
        limits.BasicLimitInformation.PriorityClass = BELOW_NORMAL_PRIORITY_CLASS;
    }
    ::SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits));

    // Only the child's pipe ends and NUL are inherited, not every inheritable handle the IDE holds.
    std::vector<HANDLE> inherited{writeRaw};
    for (HANDLE h : {nul.get(), errorWrite.get(), inputRead.get()}) {
        if (h != nullptr && h != INVALID_HANDLE_VALUE) {
            inherited.push_back(h);
        }
    }
    SIZE_T attrSize = 0;
    ::InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
    std::vector<unsigned char> attrBuffer(attrSize);
    auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuffer.data());
    if (!::InitializeProcThreadAttributeList(attrs, 1, 0, &attrSize) ||
        !::UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited.data(), inherited.size() * sizeof(HANDLE), nullptr,
                                     nullptr)) {
        error = lastError("process attributes");
        return false;
    }
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = childInput;
    si.StartupInfo.hStdOutput = writeRaw;
    si.StartupInfo.hStdError = childError;
    si.lpAttributeList = attrs;

    std::wstring cmd = text::widen(options.rawCommandLine.empty() ? commandLine(options.args) : options.rawCommandLine);
    std::wstring envBlock;
    if (options.env) {
        envBlock = environmentBlock(*options.env);
    }
    const std::wstring cwd = options.cwd.wstring();
    DWORD flags = CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT;
    if (options.lowPriority) {
        flags |= BELOW_NORMAL_PRIORITY_CLASS;
    }
    PROCESS_INFORMATION pi{};
    const BOOL ok = ::CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, flags, options.env ? envBlock.data() : nullptr,
                                     cwd.empty() ? nullptr : cwd.c_str(), &si.StartupInfo, &pi);
    ::DeleteProcThreadAttributeList(attrs);
    if (!ok) {
        error = lastError(("cannot start " + (options.args.empty() ? options.rawCommandLine : options.args[0])).c_str());
        return false;
    }
    Handle thread(pi.hThread);
    if (!::AssignProcessToJobObject(job.get(), pi.hProcess)) {
        error = lastError("AssignProcessToJobObject");
        ::TerminateProcess(pi.hProcess, 1);
        ::CloseHandle(pi.hProcess);
        return false;
    }
    ::ResumeThread(pi.hThread);
    write.reset();        // the child holds the only write end now: EOF when the tree is done with it
    errorWrite.reset();
    inputRead.reset();

    {
        std::lock_guard<std::mutex> lock(mutex_);
        job_ = job.release();
        process_ = pi.hProcess;
        readPipe_ = read.release();
        errorPipe_ = errorRead.release();
        killed_ = false;
        running_ = true;
    }
    {
        std::lock_guard<std::mutex> lock(inputMutex_);
        inputPipe_ = inputWrite.release();
    }
    options_ = options;   // the previous worker is done (wait() above)
    worker_ = std::thread(&Process::pump, this, std::move(onLine), options.errorLines, std::move(onExit));
    return true;
}

namespace {

// One output pipe and its partial line.
struct Stream {
    HANDLE pipe = nullptr;
    LineHandler* handler = nullptr;
    const ProcessOptions* options = nullptr;
    std::string pending;
    bool done = false;
    bool raw = false;         // to options->rawOutput
    bool skipping = false;    // inside a line over options->maxLineBytes
    size_t dropped = 0;

    void oversize() {
        if (options->oversizeLine) {
            options->oversizeLine(dropped);
        }
        skipping = false;
        dropped = 0;
    }

    void deliver(bool all) {
        size_t start = 0;
        for (size_t nl = pending.find('\n'); nl != std::string::npos; nl = pending.find('\n', start)) {
            if (skipping) {
                dropped += nl - start;
                oversize();
            } else if (options->maxLineBytes > 0 && nl - start > options->maxLineBytes) {
                dropped = nl - start;
                oversize();
            } else {
                std::string line = pending.substr(start, nl - start);
                if (!line.empty() && line.back() == '\r') {
                    line.pop_back();
                }
                if (*handler) {
                    (*handler)(text::toUtf8(line));
                }
            }
            start = nl + 1;
        }
        pending.erase(0, start);
        if (options->maxLineBytes > 0 && pending.size() > options->maxLineBytes) {
            skipping = true;   // don't buffer the rest of it
            dropped += pending.size();
            pending.clear();
        }
        if (all) {
            if (skipping) {
                dropped += pending.size();
                oversize();
            } else if (!pending.empty() && *handler) {
                (*handler)(text::toUtf8(pending));
            }
            pending.clear();
        }
    }

    // Reads what is there; true when something was read.
    bool poll() {
        if (done) {
            return false;
        }
        DWORD available = 0;
        if (!::PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr)) {
            done = true;   // every writer is gone
            return false;
        }
        if (available == 0) {
            return false;
        }
        char buffer[65536];
        DWORD got = 0;
        if (!::ReadFile(pipe, buffer, (std::min)(available, static_cast<DWORD>(sizeof(buffer))), &got, nullptr) || got == 0) {
            done = true;
            return false;
        }
        if (raw) {
            options->rawOutput(buffer, got);
            return true;
        }
        pending.append(buffer, got);
        deliver(false);
        return true;
    }
};

} // namespace

void Process::pump(LineHandler onLine, LineHandler onErrorLine, ExitHandler onExit) {
    HANDLE process = process_;
    Stream out{readPipe_, &onLine, &options_};
    Stream err{errorPipe_, &onErrorLine, &options_};
    err.done = errorPipe_ == nullptr;
    out.raw = static_cast<bool>(options_.rawOutput);
    // Peek instead of a blocking read: a helper the build leaves running (mspdbsrv) can hold the pipe open after the
    // program itself has exited, and its output must not keep the build "running".
    bool exited = false;
    for (;;) {
        const bool readOut = out.poll();
        const bool readErr = err.poll();
        if (readOut || readErr) {
            continue;
        }
        if (exited || (out.done && err.done)) {
            break;   // exited and drained, or every writer gone
        }
        exited = ::WaitForSingleObject(process, 15) == WAIT_OBJECT_0;
    }
    out.deliver(true);
    err.deliver(true);
    ::WaitForSingleObject(process, INFINITE);
    DWORD code = 0;
    ::GetExitCodeProcess(process, &code);
    closeInput();
    bool killed = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        killed = killed_;
        ::CloseHandle(readPipe_);
        if (errorPipe_ != nullptr) {
            ::CloseHandle(errorPipe_);
        }
        ::CloseHandle(process_);
        ::CloseHandle(job_);   // KILL_ON_JOB_CLOSE: whatever the build left behind goes too
        readPipe_ = errorPipe_ = process_ = job_ = nullptr;
        running_ = false;
    }
    if (onExit) {
        onExit(killed ? kKilledExitCode : static_cast<int>(code));
    }
}

bool Process::write(const std::string& data) {
    std::lock_guard<std::mutex> lock(inputMutex_);
    size_t sent = 0;
    while (inputPipe_ != nullptr && sent < data.size()) {
        DWORD wrote = 0;
        const DWORD chunk = static_cast<DWORD>((std::min)(data.size() - sent, static_cast<size_t>(1) << 20));
        if (!::WriteFile(inputPipe_, data.data() + sent, chunk, &wrote, nullptr)) {
            return false;
        }
        sent += wrote;
    }
    return inputPipe_ != nullptr && sent == data.size();
}

void Process::closeInput() {
    std::lock_guard<std::mutex> lock(inputMutex_);
    if (inputPipe_ != nullptr) {
        ::CloseHandle(inputPipe_);
        inputPipe_ = nullptr;
    }
}

void Process::kill() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (job_ != nullptr && running_) {
        killed_ = true;
        ::TerminateJobObject(job_, static_cast<UINT>(kKilledExitCode));
    }
}

void Process::wait() {
    if (worker_.joinable() && worker_.get_id() != std::this_thread::get_id()) {
        worker_.join();
    }
}

int runAndCapture(const ProcessOptions& options, std::vector<std::string>& lines, std::string& error) {
    Process process;
    int exitCode = -1;
    std::mutex m;
    if (!process.start(options, [&](const std::string& line) {
            std::lock_guard<std::mutex> lock(m);
            lines.push_back(line);
        }, [&](int code) { exitCode = code; }, error)) {
        return -1;
    }
    process.wait();
    return exitCode;
}

bool Process::running() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return running_;
}

bool Process::contains(unsigned long pid) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!running_ || job_ == nullptr || pid == 0) {
        return false;
    }
    HANDLE other = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (other == nullptr) {
        return false;
    }
    BOOL inJob = FALSE;
    const BOOL ok = ::IsProcessInJob(other, static_cast<HANDLE>(job_), &inJob);
    ::CloseHandle(other);
    return ok && inJob;
}

} // namespace build
