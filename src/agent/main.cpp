// codetools_agent: does codetools' work on a Linux or Mac host (docs/remote-host-plan.md). codetools starts it over ssh or wsl.exe and speaks to it
// on stdin and stdout (remote/link.h). It runs as the user, opens no port, and ends, with everything it started, when its input does.
#include "ask.h"
#include "folder.h"
#include "gitwatch.h"
#include "jobs.h"
#include "push.h"
#include "watch.h"

#include <remote/agent.h>
#include <remote/link.h>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <poll.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

namespace {

constexpr int kPollMs = 200;          // how long an ended job may keep its memory, and what it left its place in the process table
constexpr std::size_t kMaxJobs = 64;
constexpr std::size_t kMaxFolders = 100;

volatile std::sig_atomic_t gStop = 0;

void onSignal(int) {
    gStop = 1;
}

bool writeAll(const char* data, std::size_t size) {
    while (size > 0) {
        const ssize_t wrote = ::write(STDOUT_FILENO, data, size);
        if (wrote > 0) {
            data += wrote;
            size -= static_cast<std::size_t>(wrote);
        } else if (wrote < 0 && errno != EINTR) {
            return false;
        }
    }
    return true;
}

} // namespace

int main(int argc, char** argv) {
    if (const char* socket = std::getenv(agent::kAskVariable)) {
        return agent::askForThem(socket, argc > 1 ? argv[1] : "");   // git or ssh started it
    }
    if (argc != 2 || std::string(argv[1]) != "--stdio") {
        std::fprintf(stderr, "codetools starts this program on a host by itself.\n");
        return 2;
    }
    std::signal(SIGPIPE, SIG_IGN);
    struct sigaction stop {};
    stop.sa_handler = onSignal;   // no SA_RESTART: poll() returns
    for (const int signal : {SIGHUP, SIGINT, SIGTERM}) {
        ::sigaction(signal, &stop, nullptr);
    }
#ifdef __linux__
    ::prctl(PR_SET_CHILD_SUBREAPER, 1);
#endif
    const std::string marker = std::string(remote::Link::kMarker) + "\n";
    if (!writeAll(marker.data(), marker.size())) {
        return 1;
    }

    std::optional<build::Environment> env;   // read once, for the first job: a slow profile doesn't hold up the start
    std::vector<std::string> toolFolders;
    std::map<std::uint32_t, std::unique_ptr<agent::Job>> jobs;
    std::unique_ptr<remote::Link> link;
    link = std::make_unique<remote::Link>(writeAll, [&](remote::Message& message) {
        if (message.channel == 0) {
            if (message.type == "ping") {
                link->send(0, "pong");
            } else if (message.type == "path") {
                const json5::value folders = message.field("folders");
                if (folders.is_array()) {
                    for (const auto& folder : json5::array_view(folders)) {
                        if (folder.is_string() && toolFolders.size() < kMaxFolders) {
                            toolFolders.emplace_back(folder.get_c_str(""));
                        }
                    }
                }
            }
            return true;
        }
        const auto it = jobs.find(message.channel);
        if (it != jobs.end()) {
            return it->second->message(message);
        }
        const bool process = message.type == "process";
        const bool push = message.type == "push";
        const bool terminal = message.type == "terminal";
        const bool folder = message.type == "folder";
        const bool browse = message.type == "browse";
        const bool watch = message.type == "watch";
        const bool gitWatch = message.type == "gitwatch";
        if (!process && !push && !terminal && !folder && !browse && !watch && !gitWatch && message.type != "tools") {
            return true;   // for a job that has ended
        }
        link->open(message.channel);
        if (jobs.size() >= kMaxJobs) {
            link->send(message.channel, "end", "{\"error\":\"too much runs at once\"}");
            link->finish(message.channel);
            return true;
        }
        if (push) {
            jobs[message.channel] = std::make_unique<agent::PushJob>(*link, message);
            return true;
        }
        if (terminal) {
            jobs[message.channel] = std::make_unique<agent::TerminalJob>(*link, message);
            return true;
        }
        if (browse) {
            jobs[message.channel] = std::make_unique<agent::BrowseJob>(*link, message);
            return true;
        }
        if (gitWatch) {
            jobs[message.channel] = std::make_unique<agent::GitWatchJob>(*link, message);
            return true;
        }
        if (!env) {
            env = agent::loginEnvironment();
            agent::putFirst(*env, toolFolders);
        }
        if (folder) {
            jobs[message.channel] = std::make_unique<agent::FolderJob>(*link, message, *env);
        } else if (watch) {
            jobs[message.channel] = std::make_unique<agent::WatchJob>(*link, message, *env);
        } else if (process) {
            jobs[message.channel] = std::make_unique<agent::ProcessJob>(*link, message, *env, argv[0]);
        } else {
            jobs[message.channel] = std::make_unique<agent::ToolsJob>(*link, message, *env);
        }
        return true;
    });

    int result = 0;
    auto heard = std::chrono::steady_clock::now();
    while (gStop == 0) {
        pollfd input{STDIN_FILENO, POLLIN, 0};
        const int ready = ::poll(&input, 1, kPollMs);
        for (auto it = jobs.begin(); it != jobs.end();) {
            it = it->second->ended() ? jobs.erase(it) : std::next(it);
        }
        const auto now = std::chrono::steady_clock::now();
        if (ready <= 0) {
            build::reapOrphans();
            if (now - heard > std::chrono::seconds(remote::Agent::kSilentSeconds)) {
                std::fprintf(stderr, "codetools_agent: codetools is gone\n");
                break;
            }
            continue;
        }
        heard = now;
        char buffer[65536];
        const ssize_t got = ::read(STDIN_FILENO, buffer, sizeof(buffer));
        if (got < 0 && errno == EINTR) {
            continue;
        }
        if (got <= 0) {
            break;
        }
        std::string problem;
        if (!link->feed(buffer, static_cast<std::size_t>(got), problem)) {
            std::fprintf(stderr, "codetools_agent: codetools sent %s\n", problem.c_str());
            result = 1;
            break;
        }
    }
    // The other side may not read any more, and the sender may wait for it: end what runs, then ourselves without waiting.
    for (auto& [channel, job] : jobs) {
        job->kill();
    }
    build::endOrphans();
    ::_exit(result);
}
