#include "remote/host.h"

#include "remote/shell.h"

#include <algorithm>
#include <cctype>
#include <system_error>

namespace remote {

namespace {

namespace fs = std::filesystem;

constexpr const char* kProbeBegins = "codetools-host-1";
constexpr const char* kProbeEnds = "codetools-host-end";

std::string trim(const std::string& text) {
    const std::size_t first = text.find_first_not_of(" \t\r\n");
    return first == std::string::npos ? std::string() : text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// ssh and wsl.exe get it as an argument, and ssh may put it into the user's ProxyCommand.
std::string addressProblem(const Host& host) {
    if (host.address.empty()) {
        return host.kind == Host::Kind::Ssh ? "ssh needs an address, like ssh me@devbox" : "";
    }
    if (host.address[0] == '-') {
        return "an address can't start with -";
    }
    for (const char c : host.address) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u <= ' ' || u == 0x7f || std::string("\"'`$&|<>(){}*?!^#").find(c) != std::string::npos) {
            return "an address can't have spaces or shell characters";
        }
    }
    return "";
}

// For the user's eyes: no control characters, and an end.
std::string shownValue(const std::string& text) {
    std::string out;
    for (const char c : text) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u >= ' ' && u != 0x7f && out.size() < HostInfo::kMaxValue) {
            out += c;
        }
    }
    return trim(out);
}

fs::path systemFolder(const build::Environment& env) {
    const auto windows = env.find("SystemRoot");
    return windows == env.end() ? fs::path() : fs::u8path(windows->second) / "System32";
}

} // namespace

std::string Host::shown() const {
    return (kind == Kind::Ssh ? "ssh" : "wsl") + (address.empty() ? std::string() : " " + address);
}

std::vector<Host> readHosts(const std::string& setting, std::vector<std::string>& problems) {
    std::vector<Host> hosts;
    for (std::size_t at = 0; at <= setting.size();) {
        const std::size_t end = setting.find(';', at);
        const std::string entry = trim(setting.substr(at, end == std::string::npos ? end : end - at));
        at = end == std::string::npos ? setting.size() + 1 : end + 1;
        if (entry.empty()) {
            continue;
        }
        const std::size_t equals = entry.find('=');
        Host host;
        host.name = trim(entry.substr(0, equals));
        const std::string how = equals == std::string::npos ? std::string() : trim(entry.substr(equals + 1));
        const std::size_t space = how.find_first_of(" \t");
        const std::string kind = lower(how.substr(0, space));
        host.address = space == std::string::npos ? std::string() : trim(how.substr(space));
        host.kind = kind == "wsl" ? Host::Kind::Wsl : Host::Kind::Ssh;
        std::string problem;
        if (host.name.empty() || (kind != "ssh" && kind != "wsl")) {
            problem = "a host is written as Name = ssh me@devbox, or Name = wsl Ubuntu";
        } else if (std::any_of(hosts.begin(), hosts.end(), [&host](const Host& there) { return lower(there.name) == lower(host.name); })) {
            problem = "there are two hosts with this name";
        } else {
            problem = addressProblem(host);
        }
        if (problem.empty()) {
            hosts.push_back(host);
        } else {
            problems.push_back("\"" + entry + "\": " + problem);
        }
    }
    return hosts;
}

std::string HostInfo::shown() const {
    std::string out = system + " " + machine;
    for (const std::string& more : {distribution, libc}) {
        out += more.empty() ? "" : ", " + more;
    }
    return out;
}

SshHost::SshHost(fs::path ssh, std::string address, fs::path config) : ssh_(std::move(ssh)), address_(std::move(address)), config_(std::move(config)) {}

std::vector<std::string> SshHost::start(const char* terminal) const {
    std::vector<std::string> args{ssh_.u8string()};
    if (!config_.empty()) {
        args.insert(args.end(), {"-F", config_.u8string()});
    }
    // Over the user's config: the host's key is always checked and asked about, and no port is opened on either side.
    args.insert(args.end(), {terminal, "-o", "StrictHostKeyChecking=ask", "-o", "ClearAllForwardings=yes", "-o", std::string("ConnectTimeout=") + kConnectSeconds,
                             "-o", "ServerAliveInterval=15", "--", address_});
    return args;
}

std::vector<std::string> SshHost::run(const std::string& script, bool canAsk) const {
    std::vector<std::string> args = start("-T");
    if (!canAsk) {
        args.insert(args.end() - 2, {"-o", "BatchMode=yes"});   // before "--" and the address
    }
    args.push_back("sh -c " + shellQuote(script));   // one word: the user's login shell reads it
    return args;
}

std::vector<std::string> SshHost::terminal() const {
    return start("-t");
}

WslHost::WslHost(fs::path wsl, std::string distribution) : wsl_(std::move(wsl)), distribution_(std::move(distribution)) {}

std::vector<std::string> WslHost::start() const {
    std::vector<std::string> args{wsl_.u8string()};
    if (!distribution_.empty()) {
        args.insert(args.end(), {"-d", distribution_});
    }
    args.insert(args.end(), {"--cd", "~"});
    return args;
}

std::vector<std::string> WslHost::run(const std::string& script, bool) const {
    std::vector<std::string> args = start();
    args.insert(args.end(), {"--exec", "sh", "-c", script});   // --exec: no shell reads the words
    return args;
}

std::vector<std::string> WslHost::terminal() const {
    return start();
}

std::vector<std::pair<std::string, std::string>> WslHost::environment() const {
    return {{"WSL_UTF8", "1"}};   // its own messages are UTF-16 otherwise
}

std::unique_ptr<HostConnection> connectionTo(const Host& host, const build::Environment& env, const fs::path& sshConfig, std::string& error) {
    const fs::path system = systemFolder(env);
    std::error_code ec;
    if (host.kind == Host::Kind::Wsl) {
        const fs::path wsl = system / "wsl.exe";
        if (system.empty() || !fs::is_regular_file(wsl, ec)) {
            error = "WSL is not installed on this computer";
            return nullptr;
        }
        return std::make_unique<WslHost>(wsl, host.address);
    }
    fs::path ssh = system / "OpenSSH" / "ssh.exe";
    if (system.empty() || !fs::is_regular_file(ssh, ec)) {
        ssh = build::findOnPath("ssh", env);
    }
    if (ssh.empty()) {
        error = "ssh.exe was not found: add Windows' optional feature OpenSSH Client";
        return nullptr;
    }
    return std::make_unique<SshHost>(ssh, host.address, sshConfig);
}

std::string probeScript() {
    return std::string("printf '\\n%s\\n' ") + kProbeBegins +
           "; printf 'system=%s\\n' \"$(uname -s)\""
           "; printf 'machine=%s\\n' \"$(uname -m)\""
           "; printf 'distribution=%s\\n' \"$( ( . /etc/os-release && printf %s \"$PRETTY_NAME\" ) 2>/dev/null )\""
           "; printf 'libc=%s\\n' \"$(getconf GNU_LIBC_VERSION 2>/dev/null)\""
           "; printf 'home=%s\\n' \"$HOME\""
           "; printf '%s\\n' " + kProbeEnds;
}

std::optional<HostInfo> readProbe(const std::vector<std::string>& lines) {
    HostInfo info;
    bool inside = false;
    for (const std::string& line : lines) {
        if (line == kProbeBegins) {
            info = HostInfo();
            inside = true;
        } else if (inside && line == kProbeEnds) {
            if (info.system.empty() || info.machine.empty() || info.home.empty() || info.home[0] != '/') {
                return std::nullopt;
            }
            return info;
        } else if (inside) {
            const std::size_t equals = line.find('=');
            const std::string key = line.substr(0, equals);
            const std::string value = equals == std::string::npos ? std::string() : shownValue(line.substr(equals + 1));
            for (const auto& [name, field] : std::vector<std::pair<const char*, std::string*>>{{"system", &info.system}, {"machine", &info.machine},
                     {"distribution", &info.distribution}, {"libc", &info.libc}, {"home", &info.home}}) {
                if (key == name) {
                    *field = value;
                }
            }
        }
    }
    return std::nullopt;
}

std::string connectProblem(const std::vector<std::string>& errorLines, int exitCode) {
    std::string last;
    for (const std::string& line : errorLines) {
        if (line.find("REMOTE HOST IDENTIFICATION HAS CHANGED") != std::string::npos) {
            return "the host's key is not the one it had before. If you didn't expect that, don't connect. Output has ssh's explanation";
        }
        const std::string text = shownValue(line);
        if (!text.empty()) {
            last = text;
        }
    }
    return last.empty() ? "it ended with exit code " + std::to_string(exitCode) + " and no answer" : last;
}

} // namespace remote
