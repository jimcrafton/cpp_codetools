// Newline-delimited JSON-RPC over a Windows named pipe: the server end (PipeServer, in the process that
// serves the tools) and the client end the stdio bridge uses (PipeClient).
#pragma once

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace mcp {

// \\.\pipe\<base>-<user name>: one name per user, so two users on a machine do not meet. Empty when the user name
// cannot be read (a PipeServer then refuses to start, rather than share one name between users).
std::wstring userPipeName(const std::wstring& base);

// The current user's SID as text ("S-1-5-21-..."); empty on failure.
std::wstring currentUserSid();

// Serves lines on a named pipe, a thread per client. Only local clients, and only the current user: the pipe's DACL
// has a single entry, for this user's SID (docs/ide-mcp-security.md §1).
class PipeServer {
public:
    using LineHandler = std::function<std::optional<std::string>(std::string line)>;

    // A client line longer than this (no newline yet) gets a parse error and is disconnected.
    static constexpr std::size_t kMaxLineBytes = 16u << 20;

    PipeServer(std::wstring name, LineHandler handler);
    ~PipeServer();
    PipeServer(const PipeServer&) = delete;
    PipeServer& operator=(const PipeServer&) = delete;

    // False when another process already serves this name, the name is empty, or the pipe cannot be made.
    bool start();
    void stop();
    const std::wstring& name() const { return name_; }
    int clientCount() const { return clients_.load(); }
    // Client threads not yet joined (finished ones are joined before the next client is accepted). For tests.
    std::size_t clientThreadCount();

private:
    struct Client {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };

    void acceptLoop(void* firstPipe);
    void serveClient(void* pipe);
    void reapFinished();

    std::wstring name_;
    LineHandler handler_;
    void* stopEvent_ = nullptr;
    void* security_ = nullptr;   // the pipe's security descriptor (LocalAlloc'd)
    std::thread acceptThread_;
    std::mutex threadsMutex_;
    std::vector<Client> clientThreads_;
    std::atomic<int> clients_{0};
    bool running_ = false;
};

// Reads and writes one overlapped pipe handle from two threads. Blocking calls; false once the pipe is closed or broken.
class PipeClient {
public:
    struct ConnectOptions {
        // Refuse a server that does not run as the current user (someone else squatting the name).
        bool verifyServer = true;
        // When set (and verifying), the server process's image file name must be this, compared without case.
        std::wstring serverImageName;
    };

    PipeClient() = default;
    ~PipeClient();
    PipeClient(const PipeClient&) = delete;
    PipeClient& operator=(const PipeClient&) = delete;

    // Waits up to timeoutMs for the pipe to exist and have a free instance. False on timeout, or at once when the
    // server fails verification (refused() is then true and error() names the process).
    bool connect(const std::wstring& name, int timeoutMs, const ConnectOptions& options);
    bool connect(const std::wstring& name, int timeoutMs) { return connect(name, timeoutMs, ConnectOptions{}); }
    bool refused() const { return refused_; }
    const std::string& error() const { return error_; }

    bool write(const char* data, std::size_t size);
    // Some bytes (at most `capacity`); false at the end.
    bool read(char* buffer, std::size_t capacity, std::size_t& got);
    void close();

private:
    void* pipe_ = nullptr;
    bool refused_ = false;
    std::string error_;
};

} // namespace mcp
