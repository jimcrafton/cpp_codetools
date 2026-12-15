#include "mcp/pipe.h"

#include <windows.h>

#include <algorithm>

namespace mcp {

namespace {

constexpr DWORD kBufferSize = 64 * 1024;

// One overlapped read or write that gives up when `stop` is set (null: never). Returns false on failure, a closed pipe or stop.
bool transfer(HANDLE pipe, bool reading, void* data, DWORD size, DWORD& done, HANDLE stop) {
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
        const DWORD which = ::WaitForMultipleObjects(stop != nullptr ? 2 : 1, waits, FALSE, INFINITE);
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

bool writeAll(HANDLE pipe, const char* data, std::size_t size, HANDLE stop) {
    while (size > 0) {
        DWORD done = 0;
        if (!transfer(pipe, false, const_cast<char*>(data), static_cast<DWORD>(size), done, stop) || done == 0) {
            return false;
        }
        data += done;
        size -= done;
    }
    return true;
}

HANDLE makeInstance(const std::wstring& name, bool first) {
    return ::CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
                              PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, PIPE_UNLIMITED_INSTANCES,
                              kBufferSize, kBufferSize, 0, nullptr);
}

} // namespace

std::wstring userPipeName(const std::wstring& base) {
    wchar_t user[256] = L"";
    DWORD size = 256;
    if (!::GetUserNameW(user, &size)) {
        user[0] = L'\0';
    }
    return L"\\\\.\\pipe\\" + base + L"-" + user;
}

PipeServer::PipeServer(std::wstring name, LineHandler handler) : name_(std::move(name)), handler_(std::move(handler)) {}

PipeServer::~PipeServer() {
    stop();
}

bool PipeServer::start() {
    if (running_) {
        return true;
    }
    HANDLE first = makeInstance(name_, true);
    if (first == INVALID_HANDLE_VALUE) {
        return false;
    }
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
    std::vector<std::thread> threads;
    {
        std::lock_guard<std::mutex> lock(threadsMutex_);
        threads.swap(clientThreads_);
    }
    for (std::thread& t : threads) {
        t.join();
    }
    ::CloseHandle(static_cast<HANDLE>(stopEvent_));
    stopEvent_ = nullptr;
    running_ = false;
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
        if (connected) {
            std::lock_guard<std::mutex> lock(threadsMutex_);
            clientThreads_.emplace_back([this, pipe]() { serveClient(pipe); });
        } else {
            ::CloseHandle(pipe);
        }
        pipe = makeInstance(name_, false);
    }
}

void PipeServer::serveClient(void* handle) {
    HANDLE pipe = static_cast<HANDLE>(handle);
    HANDLE stop = static_cast<HANDLE>(stopEvent_);
    ++clients_;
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
        if (!ok) {
            break;
        }
    }
    ::DisconnectNamedPipe(pipe);
    ::CloseHandle(pipe);
    --clients_;
}

PipeClient::~PipeClient() {
    close();
}

bool PipeClient::connect(const std::wstring& name, int timeoutMs) {
    const ULONGLONG deadline = ::GetTickCount64() + static_cast<ULONGLONG>(timeoutMs);
    for (;;) {
        HANDLE pipe = ::CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) {
            pipe_ = pipe;
            return true;
        }
        const DWORD error = ::GetLastError();
        const ULONGLONG now = ::GetTickCount64();
        if (now >= deadline) {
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
