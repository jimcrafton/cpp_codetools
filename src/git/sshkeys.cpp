#include <git/sshkeys.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <optional>

namespace git {

namespace fs = std::filesystem;

namespace {

constexpr std::uintmax_t kMaxPublicKey = 32u << 10;
constexpr std::size_t kMaxSaid = 64u << 10;
constexpr const char* kRsaBits = "4096";

std::string trimmed(const std::string& text) {
    const std::size_t first = text.find_first_not_of(" \t\r\n");
    return first == std::string::npos ? std::string() : text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

Output runTool(const std::vector<std::string>& args, const ActOptions& options) {
    Output result;
    build::Process process;
    build::ProcessOptions start;
    start.args = args;
    start.cwd = fs::u8path(args[0]).parent_path();
    build::Environment env = build::currentEnvironment();
    for (const auto& [name, value] : options.env) {
        env[name] = value;
    }
    start.env = env;
    start.lowPriority = false;
    start.rawOutput = [&result](const char* data, std::size_t size) {
        if (result.out.size() + size <= kMaxSaid) {
            result.out.append(data, size);
        }
    };
    start.errorLines = [&result](const std::string& line) {
        if (result.err.size() + line.size() < kMaxSaid) {
            result.err += line + "\n";
        }
    };
    std::string error;
    if (!process.start(start, {}, [&result](int code) { result.exitCode = code; }, error)) {
        result.err = error;
        return result;
    }
    result.started = true;
    if (options.started) {
        options.started(process);
    }
    process.wait();
    if (options.ended) {
        options.ended();
    }
    return result;
}

bool isKeyType(const std::string& word) {
    static const char* const starts[] = {"ssh-", "ecdsa-sha2-", "sk-ssh-", "sk-ecdsa-"};
    return std::any_of(std::begin(starts), std::end(starts), [&word](const char* start) { return word.rfind(start, 0) == 0; });
}

// "256 SHA256:... a label (ED25519)", as ssh-keygen -l says it.
void readListed(const std::string& line, SshKey& key) {
    key.bits = static_cast<std::size_t>(std::strtoull(line.c_str(), nullptr, 10));
    const std::size_t open = line.rfind('(');
    const std::size_t close = line.rfind(')');
    if (open != std::string::npos && close != std::string::npos && close > open) {
        key.type = line.substr(open + 1, close - open - 1);
    }
}

std::string after(const std::string& text, const char* start, const char* ends) {
    const std::size_t at = text.find(start);
    if (at == std::string::npos) {
        return {};
    }
    const std::size_t from = at + std::char_traits<char>::length(start);
    const std::size_t end = text.find_first_of(ends, from);
    return end == std::string::npos ? std::string() : text.substr(from, end - from);
}

}  // namespace

SshTools findSshTools(const fs::path& git) {
    std::vector<fs::path> places;
    // <Git>\cmd\git.exe, <Git>\bin\git.exe, <Git>\mingw64\bin\git.exe
    for (fs::path place = git.parent_path(); place.has_relative_path() && places.size() < 3; place = place.parent_path()) {
        places.push_back(place / "usr" / "bin");
    }
    const build::Environment env = build::currentEnvironment();
    const auto windows = env.find("SystemRoot");
    if (windows != env.end()) {
        places.push_back(fs::u8path(windows->second) / "System32" / "OpenSSH");
    }
    for (const fs::path& place : places) {
        std::error_code ec;
        if (fs::is_regular_file(place / "ssh.exe", ec) && fs::is_regular_file(place / "ssh-keygen.exe", ec)) {
            return {place / "ssh.exe", place / "ssh-keygen.exe"};
        }
    }
    return {};
}

fs::path sshFolder(const build::Environment& env) {
    for (const char* name : {"HOME", "USERPROFILE"}) {
        const auto it = env.find(name);
        if (it != env.end() && fs::u8path(it->second).is_absolute()) {
            return fs::u8path(it->second) / ".ssh";
        }
    }
    return {};
}

bool SshKey::isDefaultName() const {
    static const char* const names[] = {"id_ed25519", "id_rsa", "id_ecdsa", "id_ecdsa_sk", "id_ed25519_sk"};
    const std::string name = file.filename().u8string();
    return std::any_of(std::begin(names), std::end(names), [&name](const char* one) { return name == one; });
}

std::string publicKeyLine(const std::string& text) {
    const std::string line = trimmed(text);
    const std::size_t space = line.find(' ');
    if (line.find_first_of("\r\n") != std::string::npos || space == std::string::npos || !isKeyType(line.substr(0, space))) {
        return {};
    }
    return line;
}

std::vector<SshKey> listKeys(const SshTools& tools, const fs::path& folder) {
    std::vector<SshKey> keys;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code one;
        const fs::path pub = it->path();
        SshKey key;
        key.file = fs::path(pub).replace_extension();
        if (pub.extension() != ".pub" || !fs::is_regular_file(pub, one) || fs::file_size(pub, one) > kMaxPublicKey || !fs::is_regular_file(key.file, one)) {
            continue;
        }
        std::ifstream in(pub, std::ios::binary);
        key.publicText = publicKeyLine({std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()});
        if (key.publicText.empty()) {
            continue;
        }
        const std::size_t data = key.publicText.find(' ') + 1;
        const std::size_t label = key.publicText.find(' ', data);
        key.label = label == std::string::npos ? std::string() : trimmed(key.publicText.substr(label));
        const Output listed = runTool({tools.keygen.u8string(), "-l", "-f", pub.u8string()}, {});
        if (!listed.ok()) {
            continue;   // not one after all
        }
        readListed(trimmed(listed.out), key);
        keys.push_back(std::move(key));
    }
    std::sort(keys.begin(), keys.end(), [](const SshKey& a, const SshKey& b) { return a.file < b.file; });
    return keys;
}

std::string checkNewKey(const NewKey& key) {
    std::error_code ec;
    const std::string name = key.file.filename().u8string();
    if (name.empty() || !key.file.is_absolute()) {
        return "Say where to save the key";
    }
    if (name.find_first_of("\"<>|?*:") != std::string::npos || name.back() == '.' || name.back() == ' ' || key.file.extension() == ".pub") {
        return "That isn't a name for a key's file";
    }
    if (fs::exists(key.file, ec) || fs::exists(fs::path(key.file) += ".pub", ec)) {
        return "There is a key with that name already: pick another";
    }
    if (key.label.find_first_of("\r\n\"") != std::string::npos) {
        return "The label can't have quotes in it";
    }
    return {};
}

Output makeKey(const SshTools& tools, const NewKey& key, const ActOptions& options) {
    Output refused;
    refused.err = checkNewKey(key);
    if (!refused.err.empty()) {
        return refused;
    }
    const auto asks = [](const std::pair<std::string, std::string>& one) { return one.first == "SSH_ASKPASS"; };
    if (key.passphrase && std::none_of(options.env.begin(), options.env.end(), asks)) {
        refused.err = "There is no way to hand over the passphrase: codetools_askpass.exe is missing";
        return refused;
    }
    std::error_code ec;
    fs::create_directories(key.file.parent_path(), ec);
    std::vector<std::string> args = {tools.keygen.u8string(), "-q", "-t", key.type == SshKeyType::Rsa ? "rsa" : "ed25519"};
    if (key.type == SshKeyType::Rsa) {
        args.insert(args.end(), {"-b", kRsaBits});
    }
    args.insert(args.end(), {"-C", key.label, "-f", key.file.u8string()});
    if (!key.passphrase) {
        args.insert(args.end(), {"-N", ""});
    }
    Output made = runTool(args, options);   // with a file there after all it asks, and gets no yes
    // ssh-keygen takes no answer for an empty passphrase: a key that opens without one isn't what was asked for.
    if (made.ok() && key.passphrase && runTool({tools.keygen.u8string(), "-y", "-P", "", "-f", key.file.u8string()}, {}).ok()) {
        fs::remove(key.file, ec);
        fs::remove(fs::path(key.file) += ".pub", ec);
        made.exitCode = 1;
        made.err = "The passphrase didn't reach ssh-keygen, so no key was made";
    }
    return made;
}

Output tryKey(const SshTools& tools, const std::string& host, const fs::path& key, const ActOptions& options) {
    if (host.empty() || host[0] == '-') {
        Output refused;
        refused.err = "That isn't a host";
        return refused;
    }
    return runTool({tools.ssh.u8string(), "-T", "-o", "ConnectTimeout=15", "-o", "IdentitiesOnly=yes", "-o", "PreferredAuthentications=publickey", "-o",
                    "ControlPath=none", "-i", key.generic_u8string(), "--", "git@" + host},
                   options);
}

TryResult resultOfTry(const Output& output) {
    TryResult result;
    const std::string said = output.err + output.out;
    // 255 is ssh's own failure; what a site answers after it let the key in is its own affair.
    result.accepted = output.started && output.exitCode >= 0 && output.exitCode < 255;
    // Azure DevOps lets the key in, then ends the session as a failure.
    result.accepted = result.accepted || (output.started && said.find("Shell access is not supported") != std::string::npos);
    if (!result.accepted) {
        result.message = said.find("Permission denied") != std::string::npos ? "The site doesn't know this key yet, or it is another account's" : trimmed(said);
        return result;
    }
    result.user = after(said, "Hi ", "!");                    // GitHub
    if (result.user.empty()) {
        result.user = after(said, "Welcome to GitLab, @", "!");
    }
    if (result.user.empty()) {
        result.user = after(said, "logged in as ", ".\r\n");   // Bitbucket
    }
    return result;
}

std::string fingerprintAsked(const std::string& prompt) {
    if (prompt.find("authenticity of host") == std::string::npos) {
        return {};
    }
    const std::size_t at = prompt.find("SHA256:");
    if (at == std::string::npos) {
        return {};
    }
    std::size_t end = at + 7;
    while (end < prompt.size() && (std::isalnum(static_cast<unsigned char>(prompt[end])) || prompt[end] == '+' || prompt[end] == '/' || prompt[end] == '=')) {
        ++end;
    }
    return prompt.substr(at, end - at);
}

std::string sshCommandFor(const fs::path& key) {
    return "ssh -i \"" + key.generic_u8string() + "\" -o IdentitiesOnly=yes";   // read by a shell
}

const std::vector<SshSite>& sshSites() {
    static const std::vector<SshSite> sites = {
        {"GitHub", "github.com", "github.com", "https://github.com/settings/ssh/new",
         "https://docs.github.com/en/authentication/keeping-your-account-and-data-secure/githubs-ssh-key-fingerprints"},
        {"GitLab", "gitlab.com", "gitlab.com", "https://gitlab.com/-/user_settings/ssh_keys", "https://docs.gitlab.com/user/ssh/"},
        {"Bitbucket", "bitbucket.org", "ssh.bitbucket.org", "https://bitbucket.org/account/settings/ssh-keys/",
         "https://www.atlassian.com/blog/bitbucket/ssh-host-key-changes"},
        {"Azure DevOps", "dev.azure.com", "ssh.dev.azure.com", "https://dev.azure.com/",
         "https://learn.microsoft.com/azure/devops/repos/git/use-ssh-keys-to-authenticate", SshKeyType::Rsa},
    };
    return sites;
}

const SshSite* siteOf(const std::string& host) {
    const std::vector<SshSite>& sites = sshSites();
    const auto it = std::find_if(sites.begin(), sites.end(), [&host](const SshSite& site) { return site.host == host || site.sshHost == host; });
    return it != sites.end() ? &*it : nullptr;
}

}  // namespace git
