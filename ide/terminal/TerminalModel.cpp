#include "TerminalModel.h"

#include <newui/runloop.h>

#include <utility>

namespace codetools
{
    TerminalModel::TerminalModel() : grid_(std::make_unique<TerminalGrid>(TerminalSize()))
    {
    }

    bool TerminalModel::start(const PtyOptions& options, std::string& error)
    {
        if (running_)
        {
            error = "the terminal is running already";
            return false;
        }
        loop_ = &newui::RunLoop::current();
        std::unique_ptr<TerminalGrid> fresh = std::make_unique<TerminalGrid>(options.size);
        running_ = session_.start(options, [this](std::string_view bytes, bool) { receive(bytes); }, [this](int code) { ended(code); }, error);
        if (!running_)
        {
            return false;
        }
        grid_ = std::move(fresh);   // what has been read so far waits for the run loop
        onStarted(*this);
        onChanged(*this);
        return true;
    }

    void TerminalModel::close()
    {
        if (!running_)
        {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            closing_ = true;
        }
        room_.notify_all();   // a reader waiting for room would keep the session from ending
        session_.close();
        loop_->cancelPosts(this);
        {
            std::lock_guard<std::mutex> lock(mutex_);   // the session's threads are done
            pending_.clear();
            exitCode_.reset();
            posted_ = false;
            closing_ = false;
        }
        running_ = false;
        onChanged(*this);
        onEnded(*this, build::Process::kKilledExitCode);
    }

    void TerminalModel::beforeDestruction()
    {
        close();
        newui::Model::beforeDestruction();
    }

    void TerminalModel::resize(TerminalSize size)
    {
        const TerminalSize now = grid_->size();
        if (size.columns == now.columns && size.rows == now.rows)
        {
            return;
        }
        grid_->resize(size);
        if (running_)
        {
            std::string ignored;   // the shell may have just ended
            session_.resize(size, ignored);
        }
        onChanged(*this);
    }

    void TerminalModel::send(const std::string& bytes)
    {
        if (running_ && !bytes.empty())
        {
            session_.write(bytes);
        }
    }

    void TerminalModel::receive(std::string_view bytes)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        room_.wait(lock, [this]() { return closing_ || pending_.size() < kMaxPending; });
        if (!closing_)
        {
            pending_ += bytes;
            post();
        }
    }

    void TerminalModel::ended(int exitCode)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!closing_)
        {
            exitCode_ = exitCode;
            post();
        }
    }

    void TerminalModel::post()
    {
        if (!posted_)
        {
            posted_ = true;
            loop_->post(this, [this]() { takePart(); });
        }
    }

    void TerminalModel::takePart()
    {
        std::string part;
        std::optional<int> exitCode;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            posted_ = false;
            if (pending_.size() <= kPartBytes)
            {
                part.swap(pending_);
                exitCode = std::exchange(exitCode_, std::nullopt);
            }
            else
            {
                part = pending_.substr(0, kPartBytes);
                pending_.erase(0, kPartBytes);
                post();
            }
        }
        room_.notify_all();
        grid_->write(part);
        send(grid_->takeReplies());
        if (exitCode)
        {
            running_ = false;
        }
        onChanged(*this);
        if (exitCode)
        {
            onEnded(*this, *exitCode);
        }
    }
}
