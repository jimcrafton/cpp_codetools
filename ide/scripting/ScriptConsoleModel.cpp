#include "ScriptConsoleModel.h"

#include <exception>

namespace codetools
{
    ScriptConsoleModel::ScriptConsoleModel(std::filesystem::path pythonHome) : pythonHome_(std::move(pythonHome)) {}

    bool ScriptConsoleModel::start()
    {
        if (console_ != nullptr)
        {
            return true;
        }
        if (closed_)
        {
            return false;
        }
        try
        {
            console_ = std::make_unique<scripting::ScriptConsole>(pythonHome_);
        }
        catch (const std::exception& e)
        {
            append(std::string("Python cannot start: ") + e.what() + "\n");
            return false;
        }
        loop_ = &newui::RunLoop::current();
        console_->setHost(this);
        append("Python " + console_->version() + "\n");
        return true;
    }

    bool ScriptConsoleModel::execute(const std::string& code)
    {
        if (running_ || code.find_first_not_of(" \t\r\n") == std::string::npos)
        {
            return false;
        }
        if (history_.empty() || history_.back() != code)
        {
            history_.push_back(code);
        }
        recallAt_ = history_.size();
        const bool started = start();
        append(">>> " + code + "\n");
        if (started && console_->runInBackground(code))
        {
            running_ = true;
            cancelling_ = false;
            timer_ = loop_->postDelayed(this, kRefresh, [this]() {
                refresh();
                return false;   // repeats
            });
        }
        refresh();
        return running_;
    }

    void ScriptConsoleModel::cancel()
    {
        if (running_)
        {
            cancelling_ = true;
            console_->cancel();
            refresh();
        }
    }

    void ScriptConsoleModel::append(const std::string& text)
    {
        finished_ += text;
        if (finished_.size() > kMaxText)
        {
            std::size_t cut = finished_.find('\n', finished_.size() - kMaxText);
            cut = cut == std::string::npos ? finished_.size() - kMaxText : cut + 1;
            while (cut < finished_.size() && (static_cast<unsigned char>(finished_[cut]) & 0xC0u) == 0x80u)
            {
                ++cut;   // not inside a UTF-8 character
            }
            finished_.erase(0, cut);
        }
    }

    std::string ScriptConsoleModel::status() const
    {
        if (cancelling_)
        {
            return "stopping...\n";
        }
        const scripting::ScriptProgress progress = console_->progress();
        std::string line = "running...";
        if (progress.fraction >= 0.0f)
        {
            line += " " + std::to_string(static_cast<int>(progress.fraction * 100.0f + 0.5f)) + "%";
        }
        if (!progress.message.empty())
        {
            line += " " + progress.message;
        }
        return line + " (Esc cancels)\n";
    }

    std::string ScriptConsoleModel::text() const
    {
        return running_ ? finished_ + console_->outputSoFar() + status() : finished_;
    }

    void ScriptConsoleModel::refresh()
    {
        std::string now = text();
        if (now != shown_)
        {
            shown_ = std::move(now);
            onChanged(*this);
        }
    }

    std::optional<std::string> ScriptConsoleModel::recall(int direction)
    {
        if (direction < 0)
        {
            if (recallAt_ == 0)
            {
                return std::nullopt;
            }
            --recallAt_;
        }
        else if (recallAt_ < history_.size())
        {
            ++recallAt_;
        }
        return recallAt_ < history_.size() ? history_[recallAt_] : std::string();
    }

    void ScriptConsoleModel::postToMainThread(std::function<void()> task)
    {
        loop_->post(this, std::move(task));
    }

    void ScriptConsoleModel::scriptFinished(const scripting::ScriptResult& result)
    {
        stopTimer();
        running_ = false;
        std::string text = result.output + result.error;
        if (!text.empty() && text.back() != '\n')
        {
            text += '\n';
        }
        append(text);
        shown_ = finished_;
        onChanged(*this);
        onFinished(*this, result);
    }

    void ScriptConsoleModel::stopTimer()
    {
        if (timer_ != newui::RunLoop::kInvalidTimerHandle)
        {
            loop_->cancelDelayed(timer_);
            timer_ = newui::RunLoop::kInvalidTimerHandle;
        }
    }

    void ScriptConsoleModel::shutdown()
    {
        closed_ = true;
        stopTimer();
        running_ = false;
        console_.reset();   // waits for the script's thread: nothing posts after this
        if (loop_ != nullptr)
        {
            loop_->cancelPosts(this);
            loop_ = nullptr;
        }
    }

    void ScriptConsoleModel::beforeDestruction()
    {
        shutdown();
        newui::Model::beforeDestruction();
    }
}
