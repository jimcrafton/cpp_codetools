// git's and ssh's questions on the host (RH-6e): they start this program to ask (GIT_ASKPASS, SSH_ASKPASS), which hands the question over a
// socket in a folder only the user can open. There is no port. What is typed goes to the command that asked and is kept nowhere.
#pragma once

#include <build/process.h>

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace agent {

constexpr const char* kAskVariable = "CODETOOLS_ASKPASS_SOCKET";

// This program, started by git or ssh: asks, and prints the answer. The exit code.
int askForThem(const std::string& socket, const std::string& prompt);

// Takes the questions of one command, one after the other.
class Questions {
public:
    static constexpr std::size_t kMaxPrompt = 4096;
    static constexpr std::size_t kMaxAnswer = 16384;
    static constexpr int kPromptSeconds = 5;   // for the program that asks to say what

    // On a thread of this class.
    using Asked = std::function<void(std::uint32_t id, const std::string& prompt)>;

    // command: only what it started may ask.
    Questions(const build::Process& command, Asked asked);
    ~Questions();   // close()
    Questions(const Questions&) = delete;
    Questions& operator=(const Questions&) = delete;

    // program: this one, by its full path; the socket goes beside the folder it is in. Adds to the command's variables. False: nothing can be asked.
    bool open(const std::string& program, build::Environment& env);
    // nullopt: the user doesn't say. For a question that is over, nothing happens.
    void answer(std::uint32_t id, const std::optional<std::string>& text);
    void removeFiles();   // doesn't wait; no new question comes
    void close();

private:
    void serve();
    void one(int client);
    bool isTheirs(int client) const;

    const build::Process& command_;
    const Asked asked_;
    int listener_ = -1;
    int wake_[2] = {-1, -1};
    std::mutex mutex_;   // the rest
    std::condition_variable changed_;
    std::string folder_;
    std::uint32_t id_ = 0;
    bool answered_ = false;
    std::optional<std::string> answer_;
    bool closing_ = false;
    std::thread thread_;
};

} // namespace agent
