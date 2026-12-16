#include "mcp/pipe.h"

#include <windows.h>

#include <sddl.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cwctype>
#include <iterator>

namespace mcp {

namespace {

constexpr DWORD kBufferSize = 64 * 1024;

// One overlapped read or write that gives up when `stop` is set (null: never) or after timeoutMs. Returns false on failure,
// a closed pipe, stop or timeout.
bool transfer(HANDLE pipe, bool reading, void* data, DWORD size, DWORD& done, HANDLE stop, DWORD timeoutMs = INFINITE) {
    OVERLAPPED ov{};
    ov.hEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (ov.hEvent == nullptr) {
        return false;
    }
    done = 0;
    BOOL ok = reading ? ::ReadFile(pipe, data, size, nullptr, &ov) : ::WriteFile(pipe, data, size, nullptr, &ov);
    bool result = false;
    if (ok || ::GetLastError() == ERROR_IO_PENDING) {
        HANDLE waits[2] = {ov.hEvent, stop};
        const DWORD which = ::WaitForMultipleObjects(stop != nullptr ? 2 : 1, waits, FALSE, timeoutMs);
        if (which == WAIT_OBJECT_0) {
            result = ::GetOverlappedResult(pipe, &ov, &done, FALSE) != FALSE;
        } else {
            ::CancelIoEx(pipe, &ov);
            ::GetOverlappedResult(pipe, &ov, &done, TRUE);
        }
    }
    ::CloseHandle(ov.hEvent);
    return result;
}

bool writeAll(HANDLE pipe, const char* data, std::size_t size, HANDLE stop, DWORD timeoutMs = INFINITE) {
    while (size > 0) {
        DWORD done = 0;
        if (!transfer(pipe, false, const_cast<char*>(data), static_cast<DWORD>(size), done, stop, timeoutMs) || done == 0) {
            return false;
        }
        data += done;
        size -= done;
    }
    return true;
}

HANDLE makeInstance(const std::wstring& name, bool first, void* security) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), security, FALSE};
    return ::CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
                              PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, PIPE_UNLIMITED_INSTANCES,
                              kBufferSize, kBufferSize, 0, &sa);
}

// The user SID in a process's token (a copy); empty on failure.
std::vector<unsigned char> tokenUserSid(HANDLE process) {
    std::vector<unsigned char> sid;
    HANDLE token = nullptr;
    if (!::OpenProcessToken(process, TOKEN_QUERY, &token)) {
        return sid;
    }
    DWORD size = 0;
    ::GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<unsigned char> info(size);
    if (size > 0 && ::GetTokenInformation(token, TokenUser, info.data(), size, &size)) {
        PSID user = reinterpret_cast<TOKEN_USER*>(info.data())->User.Sid;
        if (::IsValidSid(user)) {
            const unsigned char* bytes = static_cast<const unsigned char*>(user);
            sid.assign(bytes, bytes + ::GetLengthSid(user));
        }
    }
    ::CloseHandle(token);
    return sid;
}

std::string narrow(const std::wstring& text) {
    const int size = ::WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(size), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}

std::wstring fileNameOf(const std::wstring& path) {
    const std::size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

bool sameText(const std::wstring& a, const std::wstring& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](wchar_t x, wchar_t y) {
               return std::towlower(x) == std::towlower(y);
           });
}

// A process's image file name and creation time (100 ns units); false when it can't be opened. `exited`: it has ended
// but someone still holds a handle, so it can still be opened.
bool processFacts(DWORD pid, std::wstring& image, ULONGLONG& created, bool* exited = nullptr) {
    HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process == nullptr) {
        return false;
    }
    wchar_t path[MAX_PATH * 2] = L"";
    DWORD size = static_cast<DWORD>(std::size(path));
    image = ::QueryFullProcessImageNameW(process, 0, path, &size) ? fileNameOf(std::wstring(path, size)) : std::wstring();
    FILETIME creation{}, exitTime{}, kernel{}, user{};
    const bool times = ::GetProcessTimes(process, &creation, &exitTime, &kernel, &user) != FALSE;
    created = times ? (static_cast<ULONGLONG>(creation.dwHighDateTime) << 32) | creation.dwLowDateTime : 0;
    if (exited != nullptr) {
        *exited = times && (exitTime.dwHighDateTime != 0 || exitTime.dwLowDateTime != 0);
    }
    ::CloseHandle(process);
    return true;
}

DWORD parentPidOf(DWORD pid) {
    HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return 0;
    }
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    DWORD parent = 0;
    for (BOOL more = ::Process32FirstW(snapshot, &entry); more; more = ::Process32NextW(snapshot, &entry)) {
        if (entry.th32ProcessID == pid) {
            parent = entry.th32ParentProcessID;
            break;
        }
    }
    ::CloseHandle(snapshot);
    return parent;
}

ClientProcess describeClient(HANDLE pipe, int id) {
    ClientProcess client;
    client.id = id;
    ULONG pid = 0;
    if (!::GetNamedPipeClientProcessId(pipe, &pid)) {
        return client;
    }
    client.pid = pid;
    ULONGLONG created = 0;
    if (!processFacts(pid, client.image, created)) {
        return client;
    }
    const DWORD parent = parentPidOf(pid);
    std::wstring parentImage;
    ULONGLONG parentCreated = 0;
    // A parent created after the client is a reused pid, not its parent.
    if (parent != 0 && processFacts(parent, parentImage, parentCreated) && created != 0 && parentCreated != 0 && parentCreated <= created) {
        client.parentPid = parent;
        client.parentImage = parentImage;
    }
    return client;
}

thread_local const ClientProcess* tCallingClient = nullptr;

// Empty when the server at the other end of `pipe` passes; else why not.
std::string checkServer(HANDLE pipe, const PipeClient::ConnectOptions& options) {
    ULONG pid = 0;
    if (!::GetNamedPipeServerProcessId(pipe, &pid)) {
        return "cannot tell which process serves the pipe";
    }
    HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process == nullptr) {
        return "cannot inspect the process serving the pipe (pid " + std::to_string(pid) + ")";
    }
    wchar_t image[MAX_PATH * 2] = L"";
    DWORD imageSize = static_cast<DWORD>(std::size(image));
    const std::wstring imagePath = ::QueryFullProcessImageNameW(process, 0, image, &imageSize) ? std::wstring(image, imageSize) : L"?";
    const std::vector<unsigned char> server = tokenUserSid(process);
    ::CloseHandle(process);
    const std::string who = narrow(imagePath) + " (pid " + std::to_string(pid) + ")";
    const std::vector<unsigned char> self = tokenUserSid(::GetCurrentProcess());
    if (server.empty() || self.empty() || !::EqualSid(const_cast<unsigned char*>(server.data()), const_cast<unsigned char*>(self.data()))) {
        return "the pipe is served by " + who + ", which does not run as the current user";
    }
    if (!options.serverImageName.empty() && !sameText(fileNameOf(imagePath), options.serverImageName)) {
        return "the pipe is served by " + who + ", not " + narrow(options.serverImageName);
    }
    return {};
}

} // namespace

std::string ClientProcess::describe() const {
    const auto one = [](const std::wstring& image, unsigned long pid) {
        return (image.empty() ? std::string("unknown process") : narrow(image)) + " (pid " + std::to_string(pid) + ")";
    };
    if (pid == 0) {
        return "unknown process";
    }
    return parentPid != 0 ? one(parentImage, parentPid) + " via " + one(image, pid) : one(image, pid);
}

std::string ClientProcess::shortName() const {
    if (parentPid != 0 && !parentImage.empty()) {
        return narrow(parentImage);
    }
    return image.empty() ? std::string("an unknown process") : narrow(image);
}

bool processImage(unsigned long pid, std::wstring& image, unsigned long long* created) {
    image.clear();
    ULONGLONG when = 0;
    bool exited = false;
    if (pid != 0 && processFacts(pid, image, when, &exited)) {
        if (exited) {
            image.clear();
            return false;   // gone, though a handle keeps its object (and pid) alive
        }
        if (created != nullptr) {
            *created = when;
        }
        return true;
    }
    return pid != 0 && ::GetLastError() != ERROR_INVALID_PARAMETER;   // the error OpenProcess gives for no such pid
}

const ClientProcess* PipeServer::callingClient() {
    return tCallingClient;
}

std::wstring userPipeName(const std::wstring& base) {
    wchar_t user[256] = L"";
    DWORD size = 256;
    if (!::GetUserNameW(user, &size) || user[0] == L'\0') {
        return {};
    }
    return L"\\\\.\\pipe\\" + base + L"-" + user;
}

std::wstring currentUserSid() {
    const std::vector<unsigned char> sid = tokenUserSid(::GetCurrentProcess());
    if (sid.empty()) {
        return {};
    }
    wchar_t* text = nullptr;
    if (!::ConvertSidToStringSidW(const_cast<unsigned char*>(sid.data()), &text)) {
        return {};
    }
    std::wstring out(text);
    ::LocalFree(text);
    return out;
}

PipeServer::PipeServer(std::wstring name, LineHandler handler) : name_(std::move(name)), handler_(std::move(handler)) {}

PipeServer::~PipeServer() {
    stop();
}

bool PipeServer::start() {
    if (running_) {
        return true;
    }
    const std::wstring sid = currentUserSid();
    if (name_.empty() || sid.empty()) {
        return false;
    }
    // Protected DACL, one entry: generic all for this user. The default medium mandatory label still keeps
    // low-integrity processes out.
    const std::wstring sddl = L"D:P(A;;GA;;;" + sid + L")";
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!::ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr)) {
        return false;
    }
    HANDLE first = makeInstance(name_, true, descriptor);
    if (first == INVALID_HANDLE_VALUE) {
        ::LocalFree(descriptor);
        return false;
    }
    security_ = descriptor;
    stopEvent_ = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    running_ = true;
    acceptThread_ = std::thread([this, first]() { acceptLoop(first); });
    return true;
}

void PipeServer::stop() {
    if (!running_) {
        return;
    }
    ::SetEvent(static_cast<HANDLE>(stopEvent_));
    if (acceptThread_.joinable()) {
        acceptThread_.join();
    }
    std::vector<Client> threads;
    {
        std::lock_guard<std::mutex> lock(threadsMutex_);
        threads.swap(clientThreads_);
    }
    for (Client& c : threads) {
        c.thread.join();
    }
    ::CloseHandle(static_cast<HANDLE>(stopEvent_));
    stopEvent_ = nullptr;
    ::LocalFree(security_);
    security_ = nullptr;
    running_ = false;
}

std::size_t PipeServer::clientThreadCount() {
    std::lock_guard<std::mutex> lock(threadsMutex_);
    return clientThreads_.size();
}

void PipeServer::reapFinished() {
    std::vector<Client> finished;
    {
        std::lock_guard<std::mutex> lock(threadsMutex_);
        auto split = std::stable_partition(clientThreads_.begin(), clientThreads_.end(), [](const Client& c) { return !c.done->load(); });
        std::move(split, clientThreads_.end(), std::back_inserter(finished));
        clientThreads_.erase(split, clientThreads_.end());
    }
    for (Client& c : finished) {
        c.thread.join();
    }
}

void PipeServer::acceptLoop(void* firstPipe) {
    HANDLE stop = static_cast<HANDLE>(stopEvent_);
    HANDLE pipe = static_cast<HANDLE>(firstPipe);
    while (pipe != INVALID_HANDLE_VALUE) {
        OVERLAPPED ov{};
        ov.hEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        bool connected = ::ConnectNamedPipe(pipe, &ov) != FALSE;
        if (!connected) {
            const DWORD error = ::GetLastError();
            if (error == ERROR_PIPE_CONNECTED) {
                connected = true;
            } else if (error == ERROR_IO_PENDING) {
                HANDLE waits[2] = {ov.hEvent, stop};
                if (::WaitForMultipleObjects(2, waits, FALSE, INFINITE) == WAIT_OBJECT_0) {
                    DWORD unused = 0;
                    connected = ::GetOverlappedResult(pipe, &ov, &unused, FALSE) != FALSE;
                } else {
                    ::CancelIoEx(pipe, &ov);
                    DWORD unused = 0;
                    ::GetOverlappedResult(pipe, &ov, &unused, TRUE);
                }
            }
        }
        ::CloseHandle(ov.hEvent);
        if (::WaitForSingleObject(stop, 0) == WAIT_OBJECT_0) {
            ::CloseHandle(pipe);
            return;
        }
        reapFinished();
        if (connected) {
            auto done = std::make_shared<std::atomic<bool>>(false);
            std::lock_guard<std::mutex> lock(threadsMutex_);
            clientThreads_.push_back({std::thread([this, pipe, done]() {
                                          serveClient(pipe);
                                          done->store(true);
                                      }),
                                      done});
        } else {
            ::CloseHandle(pipe);
        }
        pipe = makeInstance(name_, false, security_);
    }
}

void PipeServer::serveClient(void* handle) {
    HANDLE pipe = static_cast<HANDLE>(handle);
    HANDLE stop = static_cast<HANDLE>(stopEvent_);
    ++clients_;
    const ClientProcess client = describeClient(pipe, nextClientId_++);
    tCallingClient = &client;
    if (connectionHandler_) {
        connectionHandler_(client, true);
    }
    std::string pending;
    char buffer[8192];
    for (;;) {
        DWORD got = 0;
        if (!transfer(pipe, true, buffer, sizeof(buffer), got, stop) || got == 0) {
            break;
        }
        pending.append(buffer, got);
        std::size_t newline = 0;
        bool ok = true;
        while (ok && (newline = pending.find('\n')) != std::string::npos) {
            std::string line = pending.substr(0, newline);
            pending.erase(0, newline + 1);
            if (std::optional<std::string> reply = handler_(std::move(line))) {
                reply->push_back('\n');
                ok = writeAll(pipe, reply->data(), reply->size(), stop);
            }
        }
        if (ok && pending.size() > kMaxLineBytes) {
            const std::string error = "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32700,\"message\":\"line too long\"}}\n";
            // No FlushFileBuffers: it waits for the client to read, so a client that never reads would hold this thread
            // and stop() forever. Instead, read and drop until the client closes, stop() or kOverlongGraceMs.
            const ULONGLONG deadline = ::GetTickCount64() + kOverlongGraceMs;
            if (writeAll(pipe, error.data(), error.size(), stop, kOverlongGraceMs)) {
                for (ULONGLONG now = ::GetTickCount64(); now < deadline; now = ::GetTickCount64()) {
                    DWORD dropped = 0;
                    if (!transfer(pipe, true, buffer, sizeof(buffer), dropped, stop, static_cast<DWORD>(deadline - now))) {
                        break;
                    }
                }
            }
            ok = false;
        }
        if (!ok) {
            break;
        }
    }
    ::DisconnectNamedPipe(pipe);
    ::CloseHandle(pipe);
    --clients_;
    if (connectionHandler_) {
        connectionHandler_(client, false);
    }
    tCallingClient = nullptr;
}

PipeClient::~PipeClient() {
    close();
}

bool PipeClient::connect(const std::wstring& name, int timeoutMs, const ConnectOptions& options) {
    refused_ = false;
    error_.clear();
    if (name.empty()) {
        error_ = "no pipe name (the user name could not be read)";
        return false;
    }
    const ULONGLONG deadline = ::GetTickCount64() + static_cast<ULONGLONG>(timeoutMs);
    for (;;) {
        HANDLE pipe = ::CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) {
            if (options.verifyServer) {
                const std::string why = checkServer(pipe, options);
                if (!why.empty()) {
                    ::CloseHandle(pipe);
                    refused_ = true;
                    error_ = why;
                    return false;
                }
            }
            pipe_ = pipe;
            return true;
        }
        const DWORD error = ::GetLastError();
        const ULONGLONG now = ::GetTickCount64();
        if (now >= deadline) {
            error_ = "timed out waiting for the pipe";
            return false;
        }
        if (error == ERROR_PIPE_BUSY) {
            ::WaitNamedPipeW(name.c_str(), static_cast<DWORD>((std::min)(deadline - now, ULONGLONG(1000))));
        } else {
            ::Sleep(100);   // not there yet (still starting)
        }
    }
}

bool PipeClient::write(const char* data, std::size_t size) {
    return pipe_ != nullptr && writeAll(static_cast<HANDLE>(pipe_), data, size, nullptr);
}

bool PipeClient::read(char* buffer, std::size_t capacity, std::size_t& got) {
    DWORD done = 0;
    const bool ok = pipe_ != nullptr && transfer(static_cast<HANDLE>(pipe_), true, buffer, static_cast<DWORD>(capacity), done, nullptr) && done > 0;
    got = done;
    return ok;
}

void PipeClient::close() {
    if (pipe_ != nullptr) {
        ::CloseHandle(static_cast<HANDLE>(pipe_));
        pipe_ = nullptr;
    }
}

} // namespace mcp
