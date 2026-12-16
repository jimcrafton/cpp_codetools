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

// The process at the other end of a pipe, and the process that started it (for a stdio bridge, what drives it).
// From the OS, not from anything the client says (docs/ide-mcp-security.md §5).
struct ClientProcess {
    int id = 0;   // the server's own connection number, from 1
    unsigned long pid = 0;
    std::wstring image;   // file name only; empty when unknown
    unsigned long parentPid = 0;   // 0 when unknown or exited (a reused pid is not reported)
    std::wstring parentImage;

    // "claude.exe (pid 12) via codetools_mcp.exe (pid 34)", or just the client when there is no parent. UTF-8.
    std::string describe() const;
    // The name to show first: the parent's image when known, else the client's.
    std::string shortName() const;
};

// Process `pid`'s image file name (no folder) in `image`, empty when it can't be read (another user's or a protected
// process), and its creation time (FILETIME units, 0 when unknown), which tells it from a later process given the same
// pid. False when there is no such process, or it has exited (even while a handle keeps its pid taken).
bool processImage(unsigned long pid, std::wstring& image, unsigned long long* created = nullptr);

// Serves lines on a named pipe, a thread per client. Only local clients, and only the current user: the pipe's DACL
// has a single entry, for this user's SID (docs/ide-mcp-security.md §1).
class PipeServer {
public:
    using LineHandler = std::function<std::optional<std::string>(std::string line)>;
    // On the client's thread: once when it connects, once when it goes.
    using ConnectionHandler = std::function<void(const ClientProcess& client, bool connected)>;

    // The client whose line the LineHandler is handling on this thread; null on any other thread.
    static const ClientProcess* callingClient();
    // Set before start().
    void setConnectionHandler(ConnectionHandler handler) { connectionHandler_ = std::move(handler); }

    // A client line longer than this (no newline yet) gets a parse error and is disconnected.
    static constexpr std::size_t kMaxLineBytes = 16u << 20;
    // How long a dropped client has to read that error; it is disconnected then (or at stop()) whether it read or not.
    static constexpr unsigned long kOverlongGraceMs = 1000;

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
    ConnectionHandler connectionHandler_;
    std::atomic<int> nextClientId_{1};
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
