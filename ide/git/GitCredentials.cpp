#include "GitCredentials.h"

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

    GitPromptDialog::GitPromptDialog(const std::string& prompt)
    {
        setName("gitprompt");
        newui::Bundle::instance().loadDialog(*this);
        field_ = rootView().findView<newui::TextField>("gitPromptField");
        auto* label = rootView().findView<newui::Label>("gitPromptText");
        auto* ok = rootView().findView<newui::Button>("gitPromptOk");
        auto* cancel = rootView().findView<newui::Button>("gitPromptCancel");
        if (field_ == nullptr || label == nullptr || ok == nullptr || cancel == nullptr)
        {
            throw std::runtime_error("GitPromptDialog: gitprompt.newui lacks a view");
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

    std::string GitPromptDialog::answer() const
    {
        return newui::utf16ToUtf8(field_->text());
    }

    bool GitPromptDialog::isSecret(const std::string& prompt)
    {
        return prompt.rfind("Username", 0) != 0 && prompt.find("(yes/no") == std::string::npos;
    }

    struct GitCredentials::Shared
    {
        std::mutex mutex;
        build::Process* git = nullptr;   // the command that runs
        std::atomic<bool> closing{ false };
        newui::RunLoop* loop = nullptr;
        GitCredentials* owner = nullptr;
        newui::Frame* frame = nullptr;
        bool overDialog = false;   // `frame` is a modal dialog
    };

    GitCredentials::GitCredentials() = default;
    GitCredentials::~GitCredentials() = default;

    void GitCredentials::bind(IdeContext& context)
    {
        context_ = &context;
    }

    git::ActOptions GitCredentials::options(newui::Frame* parent)
    {
        finished();
        git::ActOptions options;
        shared_ = std::make_shared<Shared>();
        options.started = [shared = shared_](build::Process& process) {
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->git = &process;
        };
        options.ended = [shared = shared_]() {
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->git = nullptr;
        };
        const std::filesystem::path helper = helperPath();
        std::error_code ec;
        if (!std::filesystem::exists(helper, ec))
        {
            return options;   // git fails with its own message where it would have asked
        }
        shared_->loop = &newui::RunLoop::current();
        shared_->owner = this;
        shared_->overDialog = parent != nullptr;
        shared_->frame = parent != nullptr ? parent : context_->frame;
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
            return options;
        }
        options.env = { { "GIT_ASKPASS", helper.generic_u8string() },
                        { "SSH_ASKPASS", helper.generic_u8string() },
                        { "SSH_ASKPASS_REQUIRE", "force" },
                        { "CODETOOLS_ASKPASS_PIPE", newui::wideToUtf8(name) } };
        return options;
    }

    std::optional<std::string> GitCredentials::ask(const std::shared_ptr<Shared>& shared, const std::string& prompt)
    {
        const mcp::ClientProcess* client = mcp::PipeServer::callingClient();
        {
            std::lock_guard<std::mutex> lock(shared->mutex);
            if (client == nullptr || shared->git == nullptr || !shared->git->contains(client->pid))
            {
                return std::nullopt;
            }
        }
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
            GitPromptDialog dialog(prompt);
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

    void GitCredentials::stopCommand()
    {
        if (shared_ != nullptr)
        {
            std::lock_guard<std::mutex> lock(shared_->mutex);
            if (shared_->git != nullptr)
            {
                shared_->git->kill();
            }
        }
    }

    void GitCredentials::finished()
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

    void GitCredentials::shutdown()
    {
        finished();
        newui::RunLoop::current().cancelPosts(this);
    }

    void GitCredentials::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }
}
