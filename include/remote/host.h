// The Linux and macOS machines the user works on (docs/remote-host-plan.md), and how a command gets to one: over ssh.exe or
// wsl.exe. Hosts come from the user's settings only, never from a project. What a host answers is not trusted.
#pragma once

#include <build/process.h>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace remote {

struct Host {
    enum class Kind { Ssh, Wsl };

    std::string name;      // the user's name for it
    Kind kind = Kind::Ssh;
    std::string address;   // what ssh takes: "me@devbox", "ssh://me@devbox:2222", a Host of ~/.ssh/config. WSL: the distribution, empty: the default

    // "ssh me@devbox", "wsl Ubuntu", "wsl"
    std::string shown() const;
};

// The setting CodeTools.remote.hosts: "Dev box = ssh me@devbox; Ubuntu = wsl Ubuntu". What is wrong with an entry goes to `problems`, and
// the entry is left out.
std::vector<Host> readHosts(const std::string& setting, std::vector<std::string>& problems);

// What the host says it is.
struct HostInfo {
    static constexpr std::size_t kMaxValue = 200;   // characters of one value

    std::string system;         // uname -s: "Linux", "Darwin"
    std::string machine;        // uname -m: "x86_64", "aarch64", "arm64"
    std::string distribution;   // "Ubuntu 24.04.5 LTS"; may be empty
    std::string libc;           // "glibc 2.39"; empty: not glibc
    std::string home;

    // "Linux x86_64, Ubuntu 24.04.5 LTS, glibc 2.39"
    std::string shown() const;
};

// The local command lines that reach one host.
class HostConnection {
public:
    virtual ~HostConnection() = default;

    // Runs `script` with the host's sh. stdin, stdout and stderr are the command's own. canAsk: SSH_ASKPASS is set; without it, what would
    // ask fails instead of waiting on a console nobody sees.
    virtual std::vector<std::string> run(const std::string& script, bool canAsk) const = 0;
    // The user's shell there, for a terminal.
    virtual std::vector<std::string> terminal() const = 0;
    // On top of this computer's environment, for the local program. None of it reaches the host.
    virtual std::vector<std::pair<std::string, std::string>> environment() const { return {}; }
};

class SshHost : public HostConnection {
public:
    static constexpr const char* kConnectSeconds = "15";

    // config: instead of the user's ~/.ssh/config (tests); empty: that.
    SshHost(std::filesystem::path ssh, std::string address, std::filesystem::path config = {});
    std::vector<std::string> run(const std::string& script, bool canAsk) const override;
    std::vector<std::string> terminal() const override;

private:
    std::vector<std::string> start(const char* terminal) const;

    std::filesystem::path ssh_;
    std::string address_;
    std::filesystem::path config_;
};

class WslHost : public HostConnection {
public:
    WslHost(std::filesystem::path wsl, std::string distribution);
    std::vector<std::string> run(const std::string& script, bool canAsk) const override;
    std::vector<std::string> terminal() const override;
    std::vector<std::pair<std::string, std::string>> environment() const override;

private:
    std::vector<std::string> start() const;

    std::filesystem::path wsl_;
    std::string distribution_;
};

// Windows' own ssh.exe or wsl.exe; ssh.exe on PATH when Windows has none. nullptr, with `error`: there is no such program.
std::unique_ptr<HostConnection> connectionTo(const Host& host, const build::Environment& env, const std::filesystem::path& sshConfig, std::string& error);

// What a host is: run probeScript() there, and read what it printed. Login scripts may print around it. nullopt: it isn't all there.
std::string probeScript();
std::optional<HostInfo> readProbe(const std::vector<std::string>& lines);
// What to tell the user when it didn't work, from what ssh or wsl said.
std::string connectProblem(const std::vector<std::string>& errorLines, int exitCode);

} // namespace remote
