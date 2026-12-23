// The terminal's profiles, as the setting names them (ide/terminal/TerminalProfiles.h).
#include <terminal/TerminalProfiles.h>

#include <gtest/gtest.h>

#include <string>

using namespace codetools;

namespace {

std::string names(const std::string& setting) {
    std::string out;
    for (const TerminalProfile& profile : terminalProfiles(setting)) {
        out += (out.empty() ? "" : "|") + profile.name + (profile.command.empty() ? "" : "=" + profile.command);
    }
    return out;
}

const char* const kOurs = "PowerShell|Command Prompt|Developer PowerShell";

} // namespace

TEST(TerminalProfiles, FromTheSetting) {
    EXPECT_EQ(names("PowerShell; Command Prompt; Developer PowerShell"), kOurs);
    EXPECT_EQ(names("command prompt;PowerShell"), "Command Prompt|PowerShell") << "in order, any case";
    EXPECT_EQ(names("Git Bash = \"C:\\Program Files\\Git\\bin\\bash.exe\" --a=b; PowerShell"),
              "Git Bash=\"C:\\Program Files\\Git\\bin\\bash.exe\" --a=b|PowerShell");
    EXPECT_EQ(names("Fish; = x; Empty = ; ;PowerShell; powershell = cmd"), "PowerShell") << "what is no profile, and a name again";
    EXPECT_EQ(names(""), kOurs);
    EXPECT_EQ(names("Fish"), kOurs);
}

TEST(TerminalProfiles, Commands) {
    const build::Environment env = build::currentEnvironment();
    const auto ours = terminalProfiles("");
    EXPECT_FALSE(ours[0].wantsDevEnvironment());
    EXPECT_TRUE(ours[2].wantsDevEnvironment());
    ASSERT_EQ(profileCommand(ours[0], env).size(), 2u);
    EXPECT_EQ(profileCommand(ours[0], env), profileCommand(ours[2], env));
    ASSERT_EQ(profileCommand(ours[1], env).size(), 1u);
    EXPECT_NE(profileCommand(ours[1], env)[0].find("cmd.exe"), std::string::npos);
    const TerminalProfile own{"x", TerminalProfile::Kind::Custom, "\"C:\\a b\\sh.exe\" --login \"two words\""};
    EXPECT_EQ(profileCommand(own, env), (std::vector<std::string>{"C:\\a b\\sh.exe", "--login", "two words"}));
    EXPECT_TRUE(profileCommand({"x", TerminalProfile::Kind::Custom, "no-such-program-here -x"}, env).empty());
}
