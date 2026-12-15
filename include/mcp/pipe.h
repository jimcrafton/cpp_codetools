// Newline-delimited JSON-RPC over a Windows named pipe: the server end (PipeServer, in the process that
// serves the tools) and the client end the stdio bridge uses (PipeClient).
#pragma once

#include <atomic>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace mcp {

// \\.\pipe\<base>-<user name>: one name per user, so two users on a machine do not meet.
std::wstring userPipeName(const std::wstring& base);

// Serves lines on a named pipe, a thread per client. Only local clients; the pipe's default security lets only this user
// (and administrators) write to it.
class PipeServer {
public:
    using LineHandler = std::function<std::optional<std::string>(std::string line)>;

    PipeServer(std::wstring name, LineHandler handler);
    ~PipeServer();
    PipeServer(const PipeServer&) = delete;
    PipeServer& operator=(const PipeServer&) = delete;

    // False when another process already serves this name, or the pipe cannot be made.
    bool start();
    void stop();
    const std::wstring& name() const { return name_; }
    int clientCount() const { return clients_.load(); }

private:
    void acceptLoop(void* firstPipe);
    void serveClient(void* pipe);

    std::wstring name_;
    LineHandler handler_;
    void* stopEvent_ = nullptr;
    std::thread acceptThread_;
    std::mutex threadsMutex_;
    std::vector<std::thread> clientThreads_;
    std::atomic<int> clients_{0};
    bool running_ = false;
};

// Reads and writes one overlapped pipe handle from two threads. Blocking calls; false once the pipe is closed or broken.
class PipeClient {
public:
    PipeClient() = default;
    ~PipeClient();
    PipeClient(const PipeClient&) = delete;
    PipeClient& operator=(const PipeClient&) = delete;

    // Waits up to timeoutMs for the pipe to exist and have a free instance.
    bool connect(const std::wstring& name, int timeoutMs);
    bool write(const char* data, std::size_t size);
    // Some bytes (at most `capacity`); false at the end.
    bool read(char* buffer, std::size_t capacity, std::size_t& got);
    void close();

private:
    void* pipe_ = nullptr;
};

} // namespace mcp
