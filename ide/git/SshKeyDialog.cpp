#include "SshKeyDialog.h"

#include <git/repository.h>

#include <newui/bundle.h>
#include <newui/clipboardmgr.h>
#include <newui/models.h>
#include <newui/rootview.h>
#include <newui/utils.h>

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <iterator>
#include <stdexcept>

namespace codetools
{
    namespace fs = std::filesystem;

    template <typename T>
    T* SshKeyDialog::need(const char* name)
    {
        T* view = rootView().findView<T>(name);
        if (view == nullptr)
        {
            throw std::runtime_error(std::string("SshKeyDialog::need: sshkey.newui lacks ") + name);
        }
        return view;
    }

    SshKeyDialog::SshKeyDialog(Setup setup) : setup_(std::move(setup))
    {
        setup_.folder.make_preferred();
        setName("sshkey");
        newui::Bundle::instance().loadDialog(*this);
        title_ = need<newui::Label>("sshKeyTitle");
        text_ = need<newui::Label>("sshKeyText");
        note_ = need<newui::Label>("sshKeyNote");
        pages_[0] = need<newui::SubView>("sshPageChoose");
        pages_[1] = need<newui::SubView>("sshPageCreate");
        pages_[2] = need<newui::SubView>("sshPageAdd");
        pages_[3] = need<newui::SubView>("sshPageServer");
        address_ = need<newui::SubView>("sshPageAddress");
        now_ = need<newui::Label>("sshKeyNow");
        after_ = need<newui::Label>("sshKeyAfter");
        pick_ = need<newui::DropDownList>("sshKeyPick");
        about_ = need<newui::Label>("sshKeyAbout");
        copyPicked_ = need<newui::Button>("sshKeyCopyPicked");
        label_ = need<newui::TextField>("sshKeyLabel");
        file_ = need<newui::TextField>("sshKeyFile");
        type_ = need<newui::DropDownList>("sshKeyType");
        pass_ = need<newui::TextField>("sshKeyPass");
        again_ = need<newui::TextField>("sshKeyAgain");
        site_ = need<newui::DropDownList>("sshKeySite");
        hostRow_ = need<newui::SubView>("sshKeyHostRow");
        host_ = need<newui::TextField>("sshKeyHost");
        public_ = need<newui::TextField>("sshKeyPublic");
        openKeys_ = need<newui::Button>("sshKeyOpenPage");
        shownPrint_ = need<newui::TextField>("sshKeyFingerprint");
        openPrints_ = need<newui::Button>("sshKeyOpenServer");
        back_ = need<newui::Button>("sshKeyBack");
        close_ = need<newui::Button>("sshKeyClose");
        next_ = need<newui::Button>("sshKeyNext");

        pass_->inputTraits().setSecureTextEntry(true);
        again_->inputTraits().setSecureTextEntry(true);
        label_->setText(newui::utf8ToUtf16(setup_.computer));
        host_->setText(newui::utf8ToUtf16(setup_.host));

        auto* types = new newui::StringListModel();
        types->addItem("Ed25519 (recommended)");
        types->addItem("RSA 4096 (Azure DevOps takes only this)");
        type_->setModel(types);   // adopted
        auto* sites = new newui::StringListModel();
        const std::vector<git::SshSite>& known = git::sshSites();
        for (const git::SshSite& one : known)
        {
            sites->addItem(one.name);
        }
        sites->addItem("Other");
        site_->setModel(sites);   // adopted
        const git::SshSite* mine = git::siteOf(setup_.host);
        site_->setSelectedIndex(mine != nullptr ? static_cast<std::size_t>(mine - known.data()) : setup_.host.empty() ? 0 : known.size());
        type_->setSelectedIndex(mine != nullptr && mine->type == git::SshKeyType::Rsa ? 1 : 0);

        const auto click = [this](newui::Button* button, void (SshKeyDialog::*run)()) {
            connect(button->onClick, [this, run](newui::Control&) {
                (this->*run)();
                return newui::SyncReturn::Handled;
            });
        };
        click(next_, &SshKeyDialog::next);
        click(back_, &SshKeyDialog::back);
        click(copyPicked_, &SshKeyDialog::copyPublic);
        click(need<newui::Button>("sshKeyCopy"), &SshKeyDialog::copyPublic);
        connect(need<newui::Button>("sshKeyCreate")->onClick, [this](newui::Control&) {
            showPage(Page::Create);
            return newui::SyncReturn::Handled;
        });
        connect(close_->onClick, [this](newui::Control&) {
            close(newui::DialogResult::Cancel);
            return newui::SyncReturn::Handled;
        });
        connect(openKeys_->onClick, [this](newui::Control&) {
            openPage(site() != nullptr ? site()->keysPage : std::string());
            return newui::SyncReturn::Handled;
        });
        connect(openPrints_->onClick, [this](newui::Control&) {
            openPage(site() != nullptr ? site()->hostKeysPage : std::string());
            return newui::SyncReturn::Handled;
        });
        connect(pick_->onSelectionChanged, [this](newui::DropDownList&) {
            key_ = pick_->selectedIndex();
            showPicked();
            return newui::SyncReturn::Handled;
        });
        connect(site_->onSelectionChanged, [this](newui::DropDownList&) {
            showSite();
            return newui::SyncReturn::Handled;
        });
        showPage(setup_.sshUrl.empty() ? Page::Choose : Page::NotNeeded);
    }

    std::string SshKeyDialog::textOf(const newui::TextField& field)
    {
        return newui::utf16ToUtf8(field.text());
    }

    const git::SshKey* SshKeyDialog::key() const
    {
        return key_ && *key_ < keys_.size() ? &keys_[*key_] : nullptr;
    }

    const git::SshSite* SshKeyDialog::site() const
    {
        const std::optional<std::size_t> index = site_->selectedIndex();
        return index && *index < git::sshSites().size() ? &git::sshSites()[*index] : nullptr;
    }

    std::string SshKeyDialog::host() const
    {
        return site() != nullptr ? site()->sshHost : textOf(*host_);
    }

    std::string SshKeyDialog::name() const
    {
        return site() != nullptr ? site()->name : host();
    }

    void SshKeyDialog::note(const std::string& text)
    {
        note_->setTextRole("DisabledText");
        note_->setText(text);
    }

    void SshKeyDialog::noteProblem(const std::string& text)
    {
        note_->setTextRole("ErrorText");
        note_->setText(text);
    }

    void SshKeyDialog::openPage(const std::string& address) const
    {
        if (!address.empty())
        {
            ::ShellExecuteW(nullptr, L"open", newui::utf8ToWide(address).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
    }

    void SshKeyDialog::showPage(Page page)
    {
        page_ = page;
        const bool needed = page != Page::NotNeeded;
        for (std::size_t i = 0; i < std::size(pages_); ++i)
        {
            pages_[i]->setVisible(needed && i + 1 == static_cast<std::size_t>(page));
        }
        address_->setVisible(false);
        back_->setVisible(page == Page::Create || page == Page::Add || page == Page::Server);
        next_->setVisible(true);
        close_->setText("Cancel");
        note("");
        switch (page)
        {
        case Page::NotNeeded:
            title_->setText("You may not need a key");
            text_->setText(setup_.remote + " uses HTTPS: git signs in to " + git::hostOf(setup_.url) + " by itself and remembers it, so fetch and push work without an SSH key.");
            address_->setVisible(true);
            now_->setText(setup_.remote + ":  " + setup_.url);
            after_->setText("");
            note("Use SSH if your organization asks for it, or if you prefer keys.");
            next_->setText("Use SSH Anyway");
            close_->setText("Close");
            break;
        case Page::Choose:
            title_->setText("Use a key you have, or make one");
            text_->setText(keys_.empty() ? "There are no SSH keys in " + setup_.folder.u8string() + " yet." : "The keys in " + setup_.folder.u8string() + ". Only their public halves are read.");
            next_->setText("Use This Key");
            showPicked();
            break;
        case Page::Create:
        {
            title_->setText("Create a key");
            text_->setText("The label is what you'll see in the site's list of keys. A passphrase protects the key if someone copies the file; leave it empty for none.");
            const git::SshSite* mine = site();
            const bool rsa = type_->selectedIndex().value_or(0) == 1;
            const std::string usual = rsa ? "id_rsa" : "id_ed25519";
            std::string file = usual;   // which ssh finds by itself
            std::error_code ec;
            for (std::size_t i = 1; fs::exists(setup_.folder / file, ec) || fs::exists(setup_.folder / (file + ".pub"), ec); ++i)
            {
                std::string part = mine != nullptr ? mine->name.substr(0, mine->name.find(' ')) : "key";
                std::transform(part.begin(), part.end(), part.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                file = usual + "_" + part + (i > 1 ? std::to_string(i) : "");
            }
            file_->setText(newui::fromWide((setup_.folder / file).make_preferred().wstring()));
            pass_->setText(u"");
            again_->setText(u"");
            next_->setText("Create");
            break;
        }
        case Page::Add:
            title_->setText("Add the public key to your account");
            text_->setText("Copy it, open the site's page for SSH keys, paste it there and save. Then test it here. If you added this key before, just test it.");
            public_->setText(key() != nullptr ? newui::utf8ToUtf16(key()->publicText) : std::u16string());
            next_->setText("I Added It: Test");
            showSite();
            break;
        case Page::Server:
            title_->setText("First connection to " + host());
            text_->setText("The server shows the fingerprint below. Compare it with the one " + name() + " publishes. If they differ, stop: something may be between you and the site.");
            shownPrint_->setText(newui::utf8ToUtf16(fingerprint_));
            openPrints_->setVisible(site() != nullptr);
            next_->setText("They Match: Connect");
            break;
        case Page::Done:
        {
            title_->setText("It works");
            text_->setText(host() + " accepted the key" + (user_.empty() ? "." : " and knows you as " + user_ + "."));
            const bool ours = !setup_.remote.empty() && (host() == setup_.host || (site() != nullptr && site() == git::siteOf(setup_.host)));
            const bool named = key() != nullptr && key()->isDefaultName();
            const bool change = ours && !setup_.sshUrl.empty();
            next_->setVisible(change || (ours && !named));
            next_->setText(change ? "Switch " + setup_.remote + " to SSH" : "Use for This Repository");
            close_->setText(change ? "Keep HTTPS" : "Close");
            address_->setVisible(change);
            now_->setText("Now:  " + setup_.url);
            after_->setText("After:  " + setup_.sshUrl);
            note(!named && ours ? "ssh doesn't try a key with this name by itself, so this repository's own git settings will name it." : "");
            break;
        }
        }
        setBusy(false);
        rootView().updateLayout();
    }

    void SshKeyDialog::setBusy(bool busy)
    {
        busy_ = busy;
        back_->setEnabled(!busy);
        next_->setEnabled(!busy && (page_ != Page::Choose || key() != nullptr));
    }

    void SshKeyDialog::showPicked()
    {
        const git::SshKey* one = key();
        about_->setText(one == nullptr ? std::string() : one->type + " " + std::to_string(one->bits) + (one->label.empty() ? "" : ", " + one->label));
        copyPicked_->setEnabled(one != nullptr);
        if (page_ == Page::Choose)
        {
            note(one != nullptr && one->isWeak() ? "An old kind of key, which some sites refuse: better make a new one." : "");
            setBusy(busy_);
        }
    }

    void SshKeyDialog::showSite()
    {
        const git::SshSite* one = site();
        hostRow_->setVisible(one == nullptr);
        openKeys_->setEnabled(one != nullptr);
        pages_[2]->updateLayout();
        if (page_ == Page::Add && key() != nullptr)
        {
            const std::string file = key()->file.filename().u8string();
            if (one != nullptr && one->type == git::SshKeyType::Rsa && key()->type != "RSA")
            {
                noteProblem(one->name + " takes only RSA keys, and this one isn't: go back and create one.");
            }
            else
            {
                note("This half is safe to share. The private half stays in " + file + " on this computer: never send it to anyone.");
            }
        }
    }

    void SshKeyDialog::copyPublic()
    {
        if (key() != nullptr)
        {
            newui::ClipboardManager::setText(newui::utf8ToUtf16(key()->publicText), &rootView());
            note("Copied the public key of " + key()->file.filename().u8string() + ".");
        }
    }

    void SshKeyDialog::setKeys(std::vector<git::SshKey> keys)
    {
        keys_ = std::move(keys);
        auto* names = new newui::StringListModel();
        for (const git::SshKey& one : keys_)
        {
            names->addItem(one.file.filename().u8string());
        }
        pick_->setModel(names);   // adopted
        key_ = keys_.empty() ? std::nullopt : std::optional<std::size_t>(0);
        pick_->setSelectedIndex(key_);
        if (page_ == Page::Choose)
        {
            showPage(Page::Choose);
        }
    }

    void SshKeyDialog::keyMade(std::vector<git::SshKey> keys, const fs::path& made, const std::string& problem)
    {
        setBusy(false);
        if (!problem.empty())
        {
            noteProblem(problem);
            return;
        }
        pass_->setText(u"");
        again_->setText(u"");
        setKeys(std::move(keys));
        const auto it = std::find_if(keys_.begin(), keys_.end(), [&made](const git::SshKey& one) { return one.file == made; });
        if (it == keys_.end())
        {
            noteProblem("The key was made, but isn't in " + setup_.folder.u8string() + ": use one there.");
            return;
        }
        key_ = static_cast<std::size_t>(it - keys_.begin());
        pick_->setSelectedIndex(key_);
        showPage(Page::Add);
    }

    void SshKeyDialog::tried(const git::TryResult& result, const std::string& fingerprint)
    {
        setBusy(false);
        if (result.accepted)
        {
            user_ = result.user;
            showPage(Page::Done);
            return;
        }
        if (!fingerprint.empty() && fingerprint != fingerprint_)
        {
            fingerprint_ = fingerprint;
            showPage(Page::Server);
            return;
        }
        showPage(Page::Add);
        noteProblem(result.message.substr(0, 400));
    }

    void SshKeyDialog::next()
    {
        if (busy_)
        {
            return;
        }
        switch (page_)
        {
        case Page::NotNeeded:
            showPage(Page::Choose);
            break;
        case Page::Choose:
            if (key() != nullptr)
            {
                showPage(Page::Add);
            }
            break;
        case Page::Create:
            create();
            break;
        case Page::Add:
            fingerprint_.clear();
            tryIt("");
            break;
        case Page::Server:
            tryIt(fingerprint_);
            break;
        case Page::Done:
            choice_ = Choice{ key()->file, key()->isDefaultName(), !setup_.sshUrl.empty() };
            close(newui::DialogResult::Ok);
            break;
        }
    }

    void SshKeyDialog::back()
    {
        showPage(page_ == Page::Server ? Page::Add : Page::Choose);
    }

    void SshKeyDialog::create()
    {
        const std::string passphrase = textOf(*pass_);
        git::NewKey wanted;
        wanted.file = fs::path(newui::utf8ToWide(textOf(*file_)));
        wanted.type = type_->selectedIndex().value_or(0) == 1 ? git::SshKeyType::Rsa : git::SshKeyType::Ed25519;
        wanted.label = textOf(*label_);
        wanted.passphrase = !passphrase.empty();
        std::string problem = git::checkNewKey(wanted);
        if (problem.empty() && pass_->text() != again_->text())
        {
            problem = "The two passphrases differ.";
        }
        if (problem.empty() && wanted.passphrase && passphrase.size() < kMinPassphrase)
        {
            problem = "A passphrase needs at least " + std::to_string(kMinPassphrase) + " characters.";
        }
        std::error_code ec;
        if (problem.empty() && fs::weakly_canonical(wanted.file.parent_path(), ec) != fs::weakly_canonical(setup_.folder, ec))
        {
            problem = "Save it in " + setup_.folder.u8string() + ", where ssh looks for keys.";
        }
        if (!problem.empty())
        {
            noteProblem(problem);
            return;
        }
        setBusy(true);
        note("Making the key...");
        onMake(*this, wanted, passphrase);
    }

    void SshKeyDialog::tryIt(const std::string& fingerprint)
    {
        if (key() == nullptr || host().empty())
        {
            noteProblem("Say which host to sign in to.");
            return;
        }
        setBusy(true);
        note("Connecting to " + host() + "...");
        onTry(*this, host(), key()->file, fingerprint);
    }
}
