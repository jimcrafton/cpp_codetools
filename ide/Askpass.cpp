#include "Askpass.h"

#include <git/client.h>
#include <mcp/json.h>
#include <mcp/pipe.h>

#include <newui/bundle.h>
#include <newui/controls.h>
#include <newui/frame.h>
#include <newui/runloop.h>
#include <newui/utils.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <mutex>
#include <random>
#include <stdexcept>

namespace codetools
{
    namespace
    {
        constexpr std::chrono::milliseconds kClosingPoll{ 100 };

        std::filesystem::path helperPath()
        {
            std::wstring buffer(32768, L'\0');
            const DWORD length = ::GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
            buffer.resize(length);
            return std::filesystem::path(buffer).parent_path() / "codetools_askpass.exe";
        }

        std::wstring pipeName()
        {
            std::random_device random;   // the system's generator
            std::wstring name = L"\\\\.\\pipe\\codetools-askpass-";
            for (int i = 0; i < 4; ++i)
            {
                wchar_t part[9];
                ::swprintf_s(part, L"%08x", static_cast<unsigned>(random()));
                name += part;
            }
            return name;
        }
    }

    AskpassDialog::AskpassDialog(const std::string& title, const std::string& prompt)
    {
        setName("askprompt");
        newui::Bundle::instance().loadDialog(*this);
        setTitle(title);
        field_ = rootView().findView<newui::TextField>("askPromptField");
        auto* label = rootView().findView<newui::Label>("askPromptText");
        auto* ok = rootView().findView<newui::Button>("askPromptOk");
        auto* cancel = rootView().findView<newui::Button>("askPromptCancel");
        if (field_ == nullptr || label == nullptr || ok == nullptr || cancel == nullptr)
        {
            throw std::runtime_error("AskpassDialog: askprompt.newui lacks a view");
        }
        label->setText(prompt);
        field_->inputTraits().setSecureTextEntry(isSecret(prompt));
        connect(field_->onReturnPressed, [this](newui::TextField&) {
            close(newui::DialogResult::Ok);
            return newui::SyncReturn::Handled;
        });
        connect(ok->onClick, [this](newui::Control&) {
            close(newui::DialogResult::Ok);
            return newui::SyncReturn::Handled;
        });
        connect(cancel->onClick, [this](newui::Control&) {
            close(newui::DialogResult::Cancel);
            return newui::SyncReturn::Handled;
        });
    }

    std::string AskpassDialog::answer() const
    {
        return newui::utf16ToUtf8(field_->text());
    }

    bool AskpassDialog::isSecret(const std::string& prompt)
    {
        return prompt.rfind("Username", 0) != 0 && prompt.find("(yes/no") == std::string::npos && prompt.rfind("Please type 'yes'", 0) != 0;
    }

    struct Askpass::Shared
    {
        std::mutex mutex;
        build::Process* command = nullptr;   // the command that runs
        std::shared_ptr<git::RunningThere> there;   // or this one, on a host
        std::atomic<bool> closing{ false };
        newui::RunLoop* loop = nullptr;
        std::string title;
        Askpass* owner = nullptr;
        newui::Frame* frame = nullptr;
        bool overDialog = false;   // `frame` is a modal dialog
    };

    Askpass::Askpass() = default;
    Askpass::~Askpass() = default;

    void Askpass::bind(IdeContext& context, std::string who)
    {
        context_ = &context;
        who_ = std::move(who);
    }

    void Askpass::begin(newui::Frame* parent, const std::string& title)
    {
        finished();
        shared_ = std::make_shared<Shared>();
        shared_->loop = &newui::RunLoop::current();
        shared_->owner = this;
        shared_->title = title;
        shared_->overDialog = parent != nullptr;
        shared_->frame = parent != nullptr ? parent : context_->frame;
    }

    AskpassHooks Askpass::hostHooks(const std::string& host)
    {
        begin(nullptr, who_ + " on " + host + " asks");
        AskpassHooks hooks;
        hooks.startedThere = [shared = shared_](std::shared_ptr<git::RunningThere> there) {
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->there = std::move(there);
        };
        hooks.ended = [shared = shared_]() {
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->there.reset();
        };
        hooks.ask = [shared = shared_](const std::string& prompt) { return question(shared, prompt); };
        return hooks;
    }

    AskpassHooks Askpass::hooks(newui::Frame* parent)
    {
        begin(parent, who_ + " asks");
        AskpassHooks hooks;
        hooks.started = [shared = shared_](build::Process& process) {
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->command = &process;
        };
        hooks.ended = [shared = shared_]() {
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->command = nullptr;
        };
        const std::filesystem::path helper = helperPath();
        std::error_code ec;
        if (!std::filesystem::exists(helper, ec))
        {
            return hooks;   // the command fails with its own message where it would have asked
        }
        const std::wstring name = pipeName();
        server_ = std::make_unique<mcp::PipeServer>(name, [shared = shared_](std::string line) -> std::optional<std::string> {
            json5::document request;
            if (json5::from_string(line, request) || !request.is_object())
            {
                return std::nullopt;
            }
            const std::optional<std::string> answer = ask(shared, mcp::jget(request, "prompt").get_c_str(""));
            return answer ? "{\"answer\":" + mcp::jsonQuote(*answer) + "}" : std::string("{\"cancelled\":true}");
        });
        if (!server_->start())
        {
            server_.reset();
            return hooks;
        }
        hooks.env = { { "GIT_ASKPASS", helper.generic_u8string() },
                        { "SSH_ASKPASS", helper.generic_u8string() },
                        { "SSH_ASKPASS_REQUIRE", "force" },
                        { "CODETOOLS_ASKPASS_PIPE", newui::wideToUtf8(name) } };
        return hooks;
    }

    std::optional<std::string> Askpass::ask(const std::shared_ptr<Shared>& shared, const std::string& prompt)
    {
        const mcp::ClientProcess* client = mcp::PipeServer::callingClient();
        {
            std::lock_guard<std::mutex> lock(shared->mutex);
            if (client == nullptr || shared->command == nullptr || !shared->command->contains(client->pid))
            {
                return std::nullopt;
            }
        }
        return question(shared, prompt);
    }

    std::optional<std::string> Askpass::question(const std::shared_ptr<Shared>& shared, const std::string& prompt)
    {
        const auto answer = std::make_shared<std::promise<std::optional<std::string>>>();
        std::future<std::optional<std::string>> wanted = answer->get_future();
        const auto show = [shared, prompt, answer]() {
            if (shared->closing)
            {
                return;
            }
            std::optional<std::string> known;
            if (shared->owner->onAsked.syncCallFirst(*shared->owner, prompt, known).handled())
            {
                answer->set_value(known);
                return;
            }
            AskpassDialog dialog(shared->title, prompt);
            const bool ok = dialog.showModal(shared->frame) == newui::DialogResult::Ok;
            answer->set_value(ok ? std::optional<std::string>(dialog.answer()) : std::nullopt);
        };
        if (shared->overDialog)
        {
            // Its message loop leaves what is posted until it closes.
            shared->loop->postIdle(shared->owner, [show]() {
                show();
                return true;
            });
        }
        else
        {
            shared->loop->post(shared->owner, show);
        }
        while (wanted.wait_for(kClosingPoll) != std::future_status::ready)
        {
            if (shared->closing)
            {
                return std::nullopt;
            }
        }
        return wanted.get();
    }

    void Askpass::stopCommand()
    {
        if (shared_ != nullptr)
        {
            std::lock_guard<std::mutex> lock(shared_->mutex);
            if (shared_->command != nullptr)
            {
                shared_->command->kill();
            }
            if (shared_->there != nullptr)
            {
                shared_->there->kill();
            }
        }
    }

    void Askpass::finished()
    {
        if (shared_ != nullptr)
        {
            shared_->closing = true;
        }
        if (server_ != nullptr)
        {
            server_->stop();
            server_.reset();
        }
        shared_.reset();
    }

    void Askpass::shutdown()
    {
        finished();
        newui::RunLoop::current().cancelPosts(this);
    }

    void Askpass::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }
}
