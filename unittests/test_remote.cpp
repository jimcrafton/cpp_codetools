// The hosts of docs/remote-host-plan.md: quoting, the setting, the command lines, and real connections to WSL, directly and over ssh.
#include "wslssh.h"

#include <remote/host.h>
#include <remote/shell.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace remote;

namespace {

const std::vector<std::string>& hardWords() {
    static const std::vector<std::string> words = {
        "", "a b", "$HOME", "`id`", "$(echo no)", "a'b", "'", "''", "a\"b", "\"", "\\", "a\\", "a\\\\b", "\\\"", "a\\'b", "%PATH%", "^x", "*", "~", "!x", "a;b|c&d>e<f",
        "tab\there", "new\nline", "-n", "--", "{a,b}", "#c", "\\\\server\\x", "\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87 \xF0\x9F\x98\x80", "end "};
    return words;
}

struct Ran {
    std::vector<std::string> out;
    std::vector<std::string> err;
    int exitCode = -1;
};

Ran run(const HostConnection& host, const std::string& script) {
    Ran ran;
    build::ProcessOptions options;
    options.args = host.run(script, false);   // nobody is there to answer
    options.env = build::currentEnvironment();
    for (const auto& [name, value] : host.environment()) {
        (*options.env)[name] = value;
    }
    options.errorLines = [&ran](const std::string& line) { ran.err.push_back(line); };
    std::string error;
    ran.exitCode = build::runAndCapture(options, ran.out, error);
    EXPECT_EQ(error, "");
    return ran;
}

// Each word in hexadecimal, a line each: no line end or odd byte is lost on the way back.
void expectWordsArrive(const HostConnection& host) {
    std::string script = "for word in";
    std::vector<std::string> expected;
    for (const std::string& word : hardWords()) {
        script += " " + shellQuote(word);
        std::string hex = ":";
        for (const char c : word) {
            char two[3];
            std::snprintf(two, sizeof(two), "%02x", static_cast<unsigned>(static_cast<unsigned char>(c)));
            hex += two;
        }
        expected.push_back(hex);
    }
    script += "; do printf ':%s\\n' \"$(printf %s \"$word\" | od -An -v -tx1 | tr -d ' \\n')\"; done";
    const Ran ran = run(host, script);
    EXPECT_EQ(ran.out, expected);
    EXPECT_EQ(ran.exitCode, 0);
}

std::unique_ptr<HostConnection> connection(const std::string& setting, const std::filesystem::path& config = {}) {
    std::vector<std::string> problems;
    const std::vector<Host> hosts = readHosts(setting, problems);
    std::string error;
    std::unique_ptr<HostConnection> made = hosts.empty() ? nullptr : connectionTo(hosts.front(), build::currentEnvironment(), config, error);
    if (made == nullptr) {
        throw std::runtime_error("no connection: " + error);
    }
    return made;
}

} // namespace

TEST(RemoteShell, QuotesOneWord) {
    EXPECT_EQ(shellQuote(""), "''");
    EXPECT_EQ(shellQuote("a b$c"), "'a b$c'");
    EXPECT_EQ(shellQuote("it's"), "'it'\\''s'");
    EXPECT_EQ(shellCommand({"ls", "-l", "a b"}), "'ls' '-l' 'a b'");
    EXPECT_THROW(shellQuote(std::string("a\0b", 3)), std::runtime_error);
}

TEST(RemoteHosts, TheSettingListsThem) {
    std::vector<std::string> problems;
    const std::vector<Host> hosts = readHosts(" Dev box = ssh me@devbox ; Ubuntu=wsl Ubuntu-24.04;; Here = WSL ; Port = ssh ssh://me@[::1]:2222", problems);
    EXPECT_TRUE(problems.empty()) << problems.front();
    ASSERT_EQ(hosts.size(), 4u);
    EXPECT_EQ(hosts[0].name, "Dev box");
    EXPECT_EQ(hosts[0].shown(), "ssh me@devbox");
    EXPECT_EQ(hosts[1].kind, Host::Kind::Wsl);
    EXPECT_EQ(hosts[1].address, "Ubuntu-24.04");
    EXPECT_EQ(hosts[2].shown(), "wsl");
    EXPECT_EQ(hosts[3].address, "ssh://me@[::1]:2222");
    EXPECT_TRUE(readHosts("", problems).empty());
    EXPECT_TRUE(problems.empty());
}

TEST(RemoteHosts, WhatCouldBeAnOptionOrACommandIsRefused) {
    for (const char* wrong : {"a = ssh", "a = ssh -oProxyCommand=calc", "a = ssh me@x y", "a = ssh me@x&calc", "a = ssh $(calc)", "a = ssh `calc`", "a = ssh x|y", "a = ssh \"x\"",
                              "a = wsl -u root", "a = wsl --shutdown", "a = telnet x", "a", "= ssh x", "a = "}) {
        std::vector<std::string> problems;
        EXPECT_TRUE(readHosts(wrong, problems).empty()) << wrong;
        EXPECT_EQ(problems.size(), 1u) << wrong;
    }
    std::vector<std::string> problems;
    EXPECT_EQ(readHosts("a = ssh x; A = ssh y; b = ssh -x; c = wsl", problems).size(), 2u) << "the good ones stay";
    EXPECT_EQ(problems.size(), 2u);
}

TEST(RemoteHosts, SshAlwaysChecksTheHostsKeyAndOpensNoPort) {
    const SshHost host("C:/ssh.exe", "me@devbox");
    const std::vector<std::string> args = host.run("echo 'a'", true);
    const auto has = [&args](const std::string& arg) { return std::find(args.begin(), args.end(), arg) != args.end(); };
    EXPECT_TRUE(has("StrictHostKeyChecking=ask"));
    EXPECT_TRUE(has("ClearAllForwardings=yes"));
    EXPECT_FALSE(has("-A"));
    EXPECT_FALSE(has("BatchMode=yes"));
    const std::vector<std::string> unasked = host.run("true", false);
    EXPECT_LT(std::find(unasked.begin(), unasked.end(), "BatchMode=yes"), std::find(unasked.begin(), unasked.end(), "--"));
    ASSERT_GE(args.size(), 3u);
    EXPECT_EQ(args[args.size() - 3], "--");
    EXPECT_EQ(args[args.size() - 2], "me@devbox");
    EXPECT_EQ(args.back(), "sh -c 'echo '\\''a'\\'''");
    EXPECT_EQ(host.terminal().back(), "me@devbox");
}

TEST(RemoteHosts, TheProbesAnswerIsFoundAmongWhatLoginScriptsPrint) {
    const std::vector<std::string> answer = {"Welcome!", "system=Fake", "codetools-host-1", "system=Linux", "machine=x86_64", "distribution=Ubuntu\x1b[31m 24.04", "libc=glibc 2.39",
                                             "home=/home/me", "unknown=1", "codetools-host-end", "system=Late"};
    const std::optional<HostInfo> info = readProbe(answer);
    ASSERT_TRUE(info);
    EXPECT_EQ(info->shown(), "Linux x86_64, Ubuntu[31m 24.04, glibc 2.39");
    EXPECT_EQ(info->home, "/home/me");

    EXPECT_FALSE(readProbe({}));
    EXPECT_FALSE(readProbe({"system=Linux", "machine=x86_64", "home=/", "codetools-host-end"})) << "no beginning";
    EXPECT_FALSE(readProbe({"codetools-host-1", "system=Linux", "machine=x86_64", "home=/"})) << "cut off";
    EXPECT_FALSE(readProbe({"codetools-host-1", "system=Linux", "machine=x86_64", "home=C:", "codetools-host-end"}));
    const std::optional<HostInfo> longOne = readProbe({"codetools-host-1", "system=" + std::string(5000, 'x'), "machine=m", "home=/", "codetools-host-end"});
    ASSERT_TRUE(longOne);
    EXPECT_EQ(longOne->system.size(), HostInfo::kMaxValue);
}

TEST(RemoteHosts, AFailureIsToldInSshsWords) {
    EXPECT_EQ(connectProblem({"debug", "me@x: Permission denied (publickey).", ""}, 255), "me@x: Permission denied (publickey).");
    EXPECT_NE(connectProblem({"@ WARNING: REMOTE HOST IDENTIFICATION HAS CHANGED! @", "Host key verification failed."}, 255).find("not the one it had before"), std::string::npos);
    EXPECT_NE(connectProblem({}, 7).find("7"), std::string::npos);
}

TEST(RemoteWsl, ConnectsAndPassesEveryWord) {
    if (!wslssh::hasWsl()) {
        GTEST_SKIP() << "no WSL";
    }
    const std::unique_ptr<HostConnection> host = connection("Here = wsl");
    const std::optional<HostInfo> info = readProbe(run(*host, probeScript()).out);
    ASSERT_TRUE(info);
    EXPECT_EQ(info->system, "Linux");
    EXPECT_FALSE(info->machine.empty());
    EXPECT_FALSE(info->distribution.empty());
    expectWordsArrive(*host);
    EXPECT_EQ(run(*host, "exit 3").exitCode, 3);

    const Ran none = run(*connection("None = wsl no-such-distribution"), "true");
    EXPECT_NE(none.exitCode, 0);
}

TEST(RemoteSsh, ConnectsAndPassesEveryWord) {
    const wslssh::Host server;
    if (!server.available()) {
        GTEST_SKIP() << wslssh::Host::kMissing;
    }
    server.trust();
    const std::unique_ptr<HostConnection> host = connection("Test = ssh wsltest", server.config());
    const Ran probe = run(*host, probeScript());
    const std::optional<HostInfo> info = readProbe(probe.out);
    ASSERT_TRUE(info) << (probe.err.empty() ? "" : probe.err.back());
    EXPECT_EQ(info->system, "Linux");
    expectWordsArrive(*host);
    EXPECT_EQ(run(*host, "exit 3").exitCode, 3);
}

TEST(RemoteSsh, AnUnknownOrChangedHostKeyIsRefused) {
    const wslssh::Host server;
    if (!server.available()) {
        GTEST_SKIP() << wslssh::Host::kMissing;
    }
    const std::unique_ptr<HostConnection> host = connection("Test = ssh wsltest", server.config());
    const Ran unknown = run(*host, probeScript());   // nobody says yes
    EXPECT_NE(unknown.exitCode, 0);
    EXPECT_FALSE(readProbe(unknown.out));
    EXPECT_FALSE(std::filesystem::exists(server.knownHosts()));

    server.trustAnother();
    const Ran changed = run(*host, probeScript());
    EXPECT_FALSE(readProbe(changed.out));
    EXPECT_NE(connectProblem(changed.err, changed.exitCode).find("not the one it had before"), std::string::npos);
}
