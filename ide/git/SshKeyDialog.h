#pragma once

#include <git/sshkeys.h>

#include <newui/controls.h>
#include <newui/dialogs.h>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace codetools
{
    // Gets an SSH key working with a site, step by step: pick or make one, add its public half there, check the server, try it. It
    // only asks for the work (onMake, onTry) and shows what came of it; the private half is never shown. The chrome is
    // Resources/sshkey.newui. Modal, on the stack.
    // @ui role=dialog: a modal dialog on the stack that wires the controls its .newui loaded
    class SshKeyDialog : public newui::Dialog
    {
    public:
        static constexpr std::size_t kMinPassphrase = 5;   // ssh-keygen's

        struct Setup
        {
            std::string remote;             // the one it is for; empty: none
            std::string url;
            std::string sshUrl;             // what it would be over SSH; empty: it is, or can't be
            std::string host;               // to sign in to; empty: the user picks
            std::filesystem::path folder;   // where keys are
            std::string computer;           // a new key's label
        };
        struct Choice
        {
            std::filesystem::path key;
            bool named = false;   // ssh finds it by itself
            bool toSsh = false;   // the remote's address changes too
        };

        explicit SshKeyDialog(Setup setup);

        // What was there to pick from, and again after onMake: `made` is the new one's file, `problem` why there is none.
        void setKeys(std::vector<git::SshKey> keys);
        void keyMade(std::vector<git::SshKey> keys, const std::filesystem::path& made, const std::string& problem);
        // What came of onTry. `fingerprint`: the server isn't known yet, and says it has this one.
        void tried(const git::TryResult& result, const std::string& fingerprint);

        // The repository is to use this key. Nothing: closed.
        const std::optional<Choice>& choice() const { return choice_; }

        newui::Delegate<SshKeyDialog, const git::NewKey&, const std::string& /*passphrase*/> onMake;
        // `fingerprint`: the server's, as the user agreed to; empty before that.
        newui::Delegate<SshKeyDialog, const std::string& /*host*/, const std::filesystem::path& /*key*/, const std::string& /*fingerprint*/> onTry;

    private:
        enum class Page { NotNeeded, Choose, Create, Add, Server, Done };

        template <typename T>
        T* need(const char* name);
        void showPage(Page page);
        void setBusy(bool busy);
        void note(const std::string& text);
        void noteProblem(const std::string& text);
        void next();
        void back();
        void create();
        void tryIt(const std::string& fingerprint);
        void showPicked();
        void showSite();
        void copyPublic();
        void openPage(const std::string& address) const;
        const git::SshKey* key() const;
        const git::SshSite* site() const;   // null: another one
        std::string host() const;           // to sign in to
        std::string name() const;           // the site's, for texts
        static std::string textOf(const newui::TextField& field);

        Setup setup_;
        std::vector<git::SshKey> keys_;
        std::optional<std::size_t> key_;
        std::string fingerprint_;
        std::string user_;
        std::optional<Choice> choice_;
        Page page_ = Page::Choose;
        bool busy_ = false;
        // Owned by the dialog's view tree.
        newui::Label* title_ = nullptr;
        newui::Label* text_ = nullptr;
        newui::Label* note_ = nullptr;
        newui::SubView* pages_[4] = {};   // choose, create, add, server
        newui::SubView* address_ = nullptr;
        newui::Label* now_ = nullptr;
        newui::Label* after_ = nullptr;
        newui::DropDownList* pick_ = nullptr;
        newui::Label* about_ = nullptr;
        newui::Button* copyPicked_ = nullptr;
        newui::TextField* label_ = nullptr;
        newui::TextField* file_ = nullptr;
        newui::DropDownList* type_ = nullptr;
        newui::TextField* pass_ = nullptr;
        newui::TextField* again_ = nullptr;
        newui::DropDownList* site_ = nullptr;
        newui::SubView* hostRow_ = nullptr;
        newui::TextField* host_ = nullptr;
        newui::TextField* public_ = nullptr;
        newui::Button* openKeys_ = nullptr;
        newui::TextField* shownPrint_ = nullptr;
        newui::Button* openPrints_ = nullptr;
        newui::Button* back_ = nullptr;
        newui::Button* close_ = nullptr;
        newui::Button* next_ = nullptr;
    };
}
