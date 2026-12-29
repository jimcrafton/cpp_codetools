// SSH keys for the user's git: finding, making and trying them with the ssh that comes with git (or Windows'). Only what the
// user started. A private key is never read: ssh and ssh-keygen do that.
#pragma once

#include <git/client.h>

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

namespace git {

struct SshTools {
    std::filesystem::path ssh;
    std::filesystem::path keygen;
    bool found() const { return !ssh.empty() && !keygen.empty(); }
};
// Beside `git`, whose ssh is the one it uses, else in Windows.
SshTools findSshTools(const std::filesystem::path& git);

// Where ssh looks for keys: %HOME%\.ssh, else the profile's.
std::filesystem::path sshFolder(const build::Environment& env);

struct SshKey {
    std::filesystem::path file;   // the private one; the public one has ".pub" after it
    std::string type;             // "ED25519", "RSA"
    std::size_t bits = 0;
    std::string label;
    std::string publicText;       // the line a site wants
    bool isWeak() const { return type == "DSA" || (type == "RSA" && bits < 3072); }
    // One ssh tries without being told.
    bool isDefaultName() const;
};
// The keys in `folder` that have both halves, by name.
std::vector<SshKey> listKeys(const SshTools& tools, const std::filesystem::path& folder);
// Empty when `text` isn't one public key.
std::string publicKeyLine(const std::string& text);

enum class SshKeyType { Ed25519, Rsa };

struct NewKey {
    std::filesystem::path file;
    SshKeyType type = SshKeyType::Ed25519;
    std::string label;
    bool passphrase = false;   // ssh-keygen asks for it (SSH_ASKPASS): never on a command line
};
// Why a key can't be made so; empty: it can.
std::string checkNewKey(const NewKey& key);
// Never over a file that is there.
Output makeKey(const SshTools& tools, const NewKey& key, const ActOptions& options);

// Signs in to `host` with that key and nothing else, and does nothing there.
Output tryKey(const SshTools& tools, const std::string& host, const std::filesystem::path& key, const ActOptions& options);
struct TryResult {
    bool accepted = false;
    std::string user;     // who the site says it is, if it does
    std::string message;  // why not
};
TryResult resultOfTry(const Output& output);
// "SHA256:..." in ssh's question about a host it doesn't know; empty for another question.
std::string fingerprintAsked(const std::string& prompt);

// What the config of a repository needs for a key ssh doesn't try by itself: core.sshCommand's value.
std::string sshCommandFor(const std::filesystem::path& key);

// A site's pages for SSH keys.
struct SshSite {
    std::string name;            // "GitHub"
    std::string host;            // "github.com": in https addresses
    std::string sshHost;         // in ssh ones
    std::string keysPage;        // where a key is added
    std::string hostKeysPage;    // where it says what its own are
    SshKeyType type = SshKeyType::Ed25519;   // what it takes
};
const std::vector<SshSite>& sshSites();
// Null: not one that is known.
const SshSite* siteOf(const std::string& host);

}  // namespace git
