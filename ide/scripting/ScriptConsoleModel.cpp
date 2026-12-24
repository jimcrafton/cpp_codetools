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
            this->started();
        }
        refresh();
        return running_;
    }

    void ScriptConsoleModel::started()
    {
        running_ = true;
        cancelling_ = false;
        timer_ = loop_->postDelayed(this, kRefresh, [this]() {
            refresh();
            return false;   // repeats
        });
    }

    unsigned long long ScriptConsoleModel::runFile(const std::string& source, const scripting::ScriptContext& context)
    {
        if (running_)
        {
            return 0;
        }
        const bool ready = start();
        std::string line = "run " + context.file;
        for (const std::string& argument : context.arguments)
        {
            line += " " + argument;
        }
        append(line + "\n");
        if (ready && console_->runInBackground(source, context))
        {
            const unsigned long long id = fileRun_.id + 1;
            fileRun_ = scripting::ScriptRun();
            fileRun_.id = id;
            fileRun_.file = context.file;
            fileRun_.running = true;
            started();
        }
        refresh();
        return running_ ? fileRun_.id : 0;
    }

    std::optional<scripting::ScriptRun> ScriptConsoleModel::fileRun(unsigned long long id) const
    {
        if (id == 0 || id != fileRun_.id)
        {
            return std::nullopt;
        }
        scripting::ScriptRun run = fileRun_;
        if (run.running)
        {
            run.output = console_->outputSoFar();
        }
        return run;
    }

    void ScriptConsoleModel::raise(const scripting::ScriptEvent& event)
    {
        if (console_ == nullptr || closed_ || !scripting::scriptListensTo(event.name))
        {
            return;
        }
        waiting_.push_back(event);
        if (waiting_.size() > kMaxWaiting)
        {
            waiting_.pop_front();
        }
        postNextEvent();
    }

    void ScriptConsoleModel::postNextEvent()
    {
        if (running_ || waiting_.empty())
        {
            return;   // scriptFinished() comes here again
        }
        loop_->post(this, [this]() {
            while (!running_ && !waiting_.empty())
            {
                const scripting::ScriptEvent event = std::move(waiting_.front());
                waiting_.pop_front();
                if (scripting::scriptListensTo(event.name) && console_->handleInBackground(event))
                {
                    handling_ = event.name;
                    started();
                }
            }
        });
    }

    void ScriptConsoleModel::removeHandlers(const std::function<bool(const scripting::ScriptHandler&)>& which)
    {
        scripting::removeScriptHandlers(which);
        refresh();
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
        const unsigned long long handlers = scripting::scriptHandlersVersion();
        if (now != shown_ || handlers != handlersShown_)
        {
            shown_ = std::move(now);
            handlersShown_ = handlers;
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
        if (!handling_.empty())
        {
            // Handlers that say nothing leave no trace.
            text = text.empty() ? text : "on " + handling_ + "\n" + text;
            handling_.clear();
        }
        if (fileRun_.running)
        {
            fileRun_.running = false;
            fileRun_.succeeded = result.ok;
            fileRun_.cancelled = result.cancelled;
            fileRun_.output = result.output;
            fileRun_.error = result.error;
        }
        if (!text.empty() && text.back() != '\n')
        {
            text += '\n';
        }
        append(text);
        shown_ = finished_;
        handlersShown_ = scripting::scriptHandlersVersion();
        onChanged(*this);
        onFinished(*this, result);
        postNextEvent();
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
        fileRun_ = scripting::ScriptRun();
        waiting_.clear();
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
