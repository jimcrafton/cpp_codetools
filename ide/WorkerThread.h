#pragma once

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace codetools
{
    // One thread that runs jobs in order, started by the first. Not a component: a controller's own member; its owner calls
    // stop() in shutdown(), after telling the running job to end (a cancel flag of its own).
    class WorkerThread
    {
    public:
        WorkerThread() = default;
        WorkerThread(const WorkerThread&) = delete;
        WorkerThread& operator=(const WorkerThread&) = delete;
        ~WorkerThread() { stop(); }

        // Dropped after stop().
        void add(std::function<void()> job)
        {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (stopping_)
                {
                    return;
                }
                jobs_.push_back(std::move(job));
                if (!thread_.joinable())
                {
                    thread_ = std::thread([this]() { run(); });
                }
            }
            wake_.notify_one();
        }

        // Drops what hasn't started and waits for what has.
        void stop()
        {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                stopping_ = true;
                jobs_.clear();
            }
            wake_.notify_one();
            if (thread_.joinable())
            {
                thread_.join();
            }
        }

    private:
        void run()
        {
            std::unique_lock<std::mutex> lock(mutex_);
            while (true)
            {
                wake_.wait(lock, [this]() { return stopping_ || !jobs_.empty(); });
                if (stopping_)
                {
                    return;
                }
                const std::function<void()> job = std::move(jobs_.front());
                jobs_.pop_front();
                lock.unlock();
                job();
                lock.lock();
            }
        }

        std::mutex mutex_;
        std::condition_variable wake_;
        std::deque<std::function<void()>> jobs_;
        bool stopping_ = false;
        std::thread thread_;
    };
}
