#pragma once

#include <newui/runloop.h>
#include <newui/piecetree.h>

#include <cpptools/parser.h>

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <vector>

namespace CodeToolsVsix
{
    class CppDocument;

    enum class CompletionQuestion
    {
        Names,        // what fits at the offset
        Signatures    // the overloads of the call whose argument starts there
    };

    struct CompletionAnswer
    {
        std::vector<cpptools::Completion> names;
        std::vector<cpptools::Signature> signatures;
    };

    // The answer from the document's own session, the one that diagnoses it: reparsed first when it doesn't hold `text`.
    // `offset` is UTF-16. For a worker thread; waits for whatever else uses that session.
    CompletionAnswer completionFromSession(CppDocument& document, const std::wstring& text, std::size_t offset, CompletionQuestion question);

    // One document's completion translation unit (cpptools::CompletionSession) and the worker thread that uses it, so a
    // reparse or a hover in the document's session never delays a completion.
    //
    // The unit is parsed after the first question, which the document's session answers. While it parses, ask() says no and
    // the caller asks the session instead. A question newer than one still waiting replaces it. A change of the
    // document's path or flags drops the unit; the next question starts over.
    //
    // Used from the thread of `loop`. Destroying it doesn't wait for a parse that is running: the worker keeps what it
    // needs and ends after it, and no answer arrives any more.
    class CompletionUnit
    {
    public:
        using Done = std::function<void(CompletionAnswer)>;

        CompletionUnit(std::shared_ptr<CppDocument> document, newui::RunLoop& loop);
        ~CompletionUnit();
        CompletionUnit(const CompletionUnit&) = delete;
        CompletionUnit& operator=(const CompletionUnit&) = delete;

        // Answers on the loop, with `done`, for `text` as it is now. False while the unit is being parsed.
        bool ask(CompletionQuestion question, newui::text::PieceTree text, std::size_t offset, Done done);
        // Parses the unit again from `text`: once typing is idle, so new declarations are in its cache.
        void refresh(newui::text::PieceTree text);
        // Whether the unit is parsed and not being parsed again.
        bool ready() const;

    private:
        struct Shared;
        static void run(const std::shared_ptr<Shared>& shared);
        std::shared_ptr<Shared> shared_;
    };

    // The completion units of the C++ documents completed in last: at most Settings::kCompletionUnits of them, each dropped
    // when its editor closes or after kUnused without a question. UI thread.
    class CompletionUnits
    {
    public:
        static constexpr std::chrono::minutes kUnused{ 10 };

        static CompletionUnits& instance();

        // The document's unit, made if it has none, now the last one used; the least recently used beyond the limit go.
        CompletionUnit& use(const std::shared_ptr<CppDocument>& document, newui::RunLoop& loop);
        // The document's unit, or null. Doesn't count as a use.
        CompletionUnit* find(const CppDocument* document);
        void drop(const CppDocument* document);
        // Drops the units last used before `now` - kUnused.
        void dropUnused(std::chrono::steady_clock::time_point now);
        std::size_t count() const { return entries_.size(); }

    private:
        static constexpr std::chrono::minutes kUnusedCheck{ 1 };

        struct Entry
        {
            std::shared_ptr<CppDocument> document;
            std::unique_ptr<CompletionUnit> unit;
            std::chrono::steady_clock::time_point used;
        };
        void stopTimerIfEmpty();

        std::vector<Entry> entries_;   // the last used last
        newui::RunLoop* loop_ = nullptr;   // the one the check's timer runs on; null: no timer
    };
}
