#include "CompletionUnit.h"

#include "CppDiagnostics.h"
#include "Settings.h"
#include "TextEncoding.h"

#include <cpptools/completionsession.h>

#include <newui/utils.h>

#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace CodeToolsVsix
{
    CompletionAnswer completionFromSession(CppDocument& document, const std::wstring& text, std::size_t offset, CompletionQuestion question)
    {
        const std::string utf8 = wideToUtf8(text);
        const std::size_t byte = utf8LengthOf(text, offset);
        cpptools::Session& session = document.session();
        if (!session.holds(utf8)) {
            session.update(document.path(), utf8, document.flags().args);   // needs a parse to complete in
        }
        CompletionAnswer answer;
        if (question == CompletionQuestion::Names) {
            answer.names = session.completeAt(utf8, byte);
        }
        else {
            answer.signatures = session.signaturesAt(utf8, byte);
        }
        return answer;
    }

    // What the worker and the unit share. The worker holds it until it ends, which may be after the unit is gone.
    struct CompletionUnit::Shared
    {
        struct Request
        {
            newui::text::PieceTree text;
            std::size_t offset = 0;
            Done done;
        };

        std::shared_ptr<CppDocument> document;
        newui::RunLoop* loop = nullptr;   // only used under the mutex while !stopped

        mutable std::mutex mutex;
        std::condition_variable wake;
        bool stopped = false;
        bool parsing = false;
        bool parsed = false;
        std::optional<Request> names;        // the newest of each kind not started yet
        std::optional<Request> signatures;
        std::optional<newui::text::PieceTree> refreshText;

        cpptools::CompletionSession session;   // the worker's
    };

    CompletionUnit::CompletionUnit(std::shared_ptr<CppDocument> document, newui::RunLoop& loop)
        : shared_(std::make_shared<Shared>())
    {
        shared_->document = std::move(document);
        shared_->loop = &loop;
        std::thread([shared = shared_]() { run(shared); }).detach();
    }

    CompletionUnit::~CompletionUnit()
    {
        newui::RunLoop* loop = nullptr;
        {
            std::lock_guard<std::mutex> lock(shared_->mutex);
            shared_->stopped = true;   // the worker posts under this lock, and no more after it
            loop = shared_->loop;
        }
        shared_->wake.notify_all();
        loop->cancelPosts(shared_.get());
    }

    bool CompletionUnit::ask(CompletionQuestion question, newui::text::PieceTree text, std::size_t offset, Done done)
    {
        {
            std::lock_guard<std::mutex> lock(shared_->mutex);
            if (shared_->parsing) {
                return false;
            }
            std::optional<Shared::Request>& slot = question == CompletionQuestion::Names ? shared_->names : shared_->signatures;
            slot = Shared::Request{ std::move(text), offset, std::move(done) };
        }
        shared_->wake.notify_all();
        return true;
    }

    void CompletionUnit::refresh(newui::text::PieceTree text)
    {
        {
            std::lock_guard<std::mutex> lock(shared_->mutex);
            shared_->refreshText = std::move(text);
        }
        shared_->wake.notify_all();
    }

    bool CompletionUnit::ready() const
    {
        std::lock_guard<std::mutex> lock(shared_->mutex);
        return shared_->parsed && !shared_->parsing;
    }

    void CompletionUnit::run(const std::shared_ptr<Shared>& shared)
    {
        CppDocument& document = *shared->document;
        cpptools::CompletionSession& session = shared->session;
        // The text to parse the unit from, after a question it couldn't answer.
        std::optional<std::wstring> wanted;

        std::unique_lock<std::mutex> lock(shared->mutex);
        while (true) {
            shared->wake.wait(lock, [&]() {
                return shared->stopped || shared->names || shared->signatures || shared->refreshText || wanted;
            });
            if (shared->stopped) {
                return;
            }
            // Questions first, then parsing.
            if (shared->names || shared->signatures) {
                const CompletionQuestion question = shared->signatures ? CompletionQuestion::Signatures : CompletionQuestion::Names;
                std::optional<Shared::Request>& slot = question == CompletionQuestion::Names ? shared->names : shared->signatures;
                Shared::Request request = std::move(*slot);
                slot.reset();
                lock.unlock();
                std::optional<CompletionAnswer> answer;
                try {
                    const std::wstring text = newui::toWideString(request.text.str());
                    if (session.isFor(document.path(), document.flags().args)) {
                        const std::string utf8 = wideToUtf8(text);
                        const std::size_t byte = utf8LengthOf(text, request.offset);
                        answer.emplace();
                        if (question == CompletionQuestion::Names) {
                            answer->names = session.completeAt(utf8, byte);
                        }
                        else {
                            answer->signatures = session.signaturesAt(utf8, byte);
                        }
                    }
                    else {
                        session.drop();   // none yet, or a configure changed the flags
                        wanted = text;
                        answer = completionFromSession(document, text, request.offset, question);
                    }
                }
                catch (...) {
                    answer.reset();   // no list this time
                }
                lock.lock();
                if (shared->stopped) {
                    return;
                }
                if (answer) {
                    // Handed over, not copied: it may hold 60,000 names.
                    shared->loop->post(shared.get(), [done = std::move(request.done),
                                                      found = std::make_shared<CompletionAnswer>(std::move(*answer))]() { done(std::move(*found)); });
                }
                continue;
            }

            std::optional<newui::text::PieceTree> idle = std::move(shared->refreshText);
            shared->refreshText.reset();
            shared->parsing = true;
            lock.unlock();
            bool parsed = false;
            try {
                const std::string path = document.path();
                const std::vector<std::string> args = document.flags().args;
                if (wanted || session.isFor(path, args)) {
                    const std::wstring text = idle ? newui::toWideString(idle->str()) : *wanted;
                    parsed = session.refresh(path, wideToUtf8(text), args);
                }
                else {
                    session.drop();   // the flags changed: parsed again when there is a question
                }
            }
            catch (...) {
                session.drop();
            }
            wanted.reset();
            lock.lock();
            shared->parsing = false;
            shared->parsed = parsed;
        }
    }

    CompletionUnits& CompletionUnits::instance()
    {
        static CompletionUnits units;
        return units;
    }

    CompletionUnit& CompletionUnits::use(const std::shared_ptr<CppDocument>& document, newui::RunLoop& loop)
    {
        const auto now = std::chrono::steady_clock::now();
        const auto found = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& entry) { return entry.document == document; });
        if (found != entries_.end()) {
            found->used = now;
            std::rotate(found, found + 1, entries_.end());
        }
        else {
            entries_.push_back(Entry{ document, std::make_unique<CompletionUnit>(document, loop), now });
        }
        const std::size_t most = static_cast<std::size_t>(Settings::instance().getInt(Settings::kCompletionUnits, 1, 8));
        if (entries_.size() > most) {
            entries_.erase(entries_.begin(), entries_.end() - static_cast<std::ptrdiff_t>(most));
        }
        if (loop_ == nullptr) {
            loop_ = &loop;
            loop.postDelayed(this, kUnusedCheck, [this]() {
                dropUnused(std::chrono::steady_clock::now());
                return false;   // repeats, until stopTimerIfEmpty()
            });
        }
        return *entries_.back().unit;
    }

    CompletionUnit* CompletionUnits::find(const CppDocument* document)
    {
        for (const Entry& entry : entries_) {
            if (entry.document.get() == document) {
                return entry.unit.get();
            }
        }
        return nullptr;
    }

    void CompletionUnits::drop(const CppDocument* document)
    {
        entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
            [&](const Entry& entry) { return entry.document.get() == document; }), entries_.end());
        stopTimerIfEmpty();
    }

    void CompletionUnits::dropUnused(std::chrono::steady_clock::time_point now)
    {
        entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
            [&](const Entry& entry) { return now - entry.used >= kUnused; }), entries_.end());
        stopTimerIfEmpty();
    }

    void CompletionUnits::stopTimerIfEmpty()
    {
        if (entries_.empty() && loop_ != nullptr) {
            loop_->cancelPosts(this);
            loop_ = nullptr;
        }
    }
}
