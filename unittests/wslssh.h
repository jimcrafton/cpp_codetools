// A host for tests of ssh: Windows' ssh.exe talks to an sshd in WSL over a pipe (ssh's ProxyCommand), so there is no port, and nothing of the
// user's is read or changed: the keys, the known hosts and both configs are made for one test. fixtures/remote/get_sshd.sh gets the sshd.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

namespace wslssh {

// What `command`, a whole Windows command line, prints; "" when it fails.
inline std::string outputOf(const std::string& command) {
    FILE* pipe = ::_popen(command.c_str(), "rb");
    if (pipe == nullptr) {
        return {};
    }
    std::string out;
    char buffer[4096];
    for (std::size_t got = 0; (got = std::fread(buffer, 1, sizeof(buffer), pipe)) > 0;) {
        out.append(buffer, got);
    }
    return ::_pclose(pipe) == 0 ? out : std::string();
}

inline bool hasWsl() {
    static const bool has = outputOf("wsl.exe -e echo here 2>nul") == "here\n";
    return has;
}

class Host {
public:
    // passphrase: of the user's key (letters only); empty: none.
    explicit Host(const std::string& passphrase = "") {
        if (!hasWsl()) {
            return;
        }
        // Everything on the Linux side in a folder of its own.
        linux_ = outputOf("wsl.exe -e sh -c \"test -x $HOME/.cache/codetools-tests/sshd/root/usr/sbin/sshd && mktemp -d /tmp/codetools-ssh-XXXXXX\" 2>nul");
        while (!linux_.empty() && linux_.back() == '\n') {
            linux_.pop_back();
        }
        if (linux_.empty()) {
            return;
        }
        namespace fs = std::filesystem;
        folder_ = fs::canonical(fs::temp_directory_path()) / ("codetools_ssh_" + std::to_string(::GetCurrentProcessId()) + "_" + std::to_string(::GetTickCount64()));
        fs::create_directories(folder_);
        const std::string make = "cd " + linux_ + " && ssh-keygen -q -t ed25519 -N '' -f host && ssh-keygen -q -t ed25519 -N '" + passphrase + "' -f user" +
            " && mv user.pub authorized && printf 'HostKey " + linux_ + "/host\\nAuthorizedKeysFile " + linux_ + "/authorized\\nPasswordAuthentication no\\n" +
            "KbdInteractiveAuthentication no\\nUsePAM no\\nStrictModes no\\nPidFile none\\n' > config && cat user";
        const std::string key = outputOf("wsl.exe -e sh -c \"" + make + "\" 2>nul");
        if (key.empty()) {
            throw std::runtime_error("wslssh::Host: the keys were not made");
        }
        std::ofstream(folder_ / "key", std::ios::binary) << key;
        std::ofstream(folder_ / "config", std::ios::binary)
            << "Host wsltest\n  User " << user() << "\n  IdentityFile \"" << (folder_ / "key").generic_string() << "\"\n  IdentitiesOnly yes\n  IdentityAgent none\n"
            << "  UserKnownHostsFile \"" << (folder_ / "known").generic_string() << "\"\n  GlobalKnownHostsFile none\n"
            << "  ProxyCommand wsl.exe -e sh -c \"exec $HOME/.cache/codetools-tests/sshd/root/usr/sbin/sshd -i -f " << linux_ << "/config\"\n";
    }
    ~Host() {
        if (!folder_.empty()) {
            std::error_code ignored;
            std::filesystem::remove_all(folder_, ignored);
        }
        if (linux_.rfind("/tmp/codetools-ssh-", 0) == 0) {
            outputOf("wsl.exe -e rm -rf " + linux_ + " 2>nul");
        }
    }
    Host(const Host&) = delete;
    Host& operator=(const Host&) = delete;

    bool available() const { return !folder_.empty(); }
    static constexpr const char* kAddress = "wsltest";
    static constexpr const char* kMissing = "no WSL, or no sshd there: run unittests/fixtures/remote/get_sshd.sh in it";
    std::filesystem::path config() const { return folder_ / "config"; }
    std::filesystem::path knownHosts() const { return folder_ / "known"; }

    // The host is known already: nothing is asked.
    void trust() const {
        std::string key = outputOf("wsl.exe -e cat " + linux_ + "/host.pub");
        std::ofstream(knownHosts(), std::ios::binary) << kAddress << " " << key;
    }
    // Another key than the host has.
    void trustAnother() const {
        const std::string key = outputOf("wsl.exe -e sh -c \"cd " + linux_ + " && ssh-keygen -q -t ed25519 -N '' -f other && cat other.pub\"");
        std::ofstream(knownHosts(), std::ios::binary) << kAddress << " " << key;
    }

private:
    static std::string user() {
        std::string name = outputOf("wsl.exe -e id -un");
        while (!name.empty() && name.back() == '\n') {
            name.pop_back();
        }
        return name;
    }

    std::string linux_;
    std::filesystem::path folder_;
};

// A shell script for WSL: in the repository it runs in, the remote "origin" becomes one that git reaches by ssh, over a pipe as above. ssh asks
// whether to trust the host, then for the passphrase of the key. `folder`, on the Linux side, gets the keys and server.git.
inline std::string remoteOverSsh(const std::string& folder, const std::string& passphrase) {
    return "set -e\nsshd=$HOME/.cache/codetools-tests/sshd/root/usr/sbin/sshd\ntest -x $sshd\nat=" + folder + "\nmkdir -p $at\ngit init -q --bare -b main $at/server.git\n"
           "ssh-keygen -q -t ed25519 -N '' -f $at/host\nssh-keygen -q -t ed25519 -N '" + passphrase + "' -f $at/user\nmv $at/user.pub $at/authorized\n"
           "printf \"HostKey $at/host\\nAuthorizedKeysFile $at/authorized\\nPasswordAuthentication no\\nKbdInteractiveAuthentication no\\nUsePAM no\\nStrictModes no\\nPidFile none\\n\" > $at/config\n"
           "printf \"Host pushtest\\n  User $(id -un)\\n  IdentityFile $at/user\\n  IdentitiesOnly yes\\n  IdentityAgent none\\n  UserKnownHostsFile $at/known\\n"
           "  GlobalKnownHostsFile none\\n  ProxyCommand $sshd -i -f $at/config\\n\" > $at/client\n"
           "git config core.sshCommand \"ssh -F $at/client\"\ngit remote add origin pushtest:$at/server.git\n";
}

} // namespace wslssh
