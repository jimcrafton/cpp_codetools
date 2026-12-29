#pragma once

#include "cpptools/parser.h"

#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace cpptools {

// One file's translation unit kept only for code completion: Session's parse options plus libclang's completion cache.
// The cache makes a completion about 10x faster and a reparse about 4x slower (docs/benchmarks.md), so it is kept apart
// from the Session that diagnoses the file. It has its own CXIndex: units that share one must not be used from two
// threads at once, and the Session's is busy on other threads.
//
// Any thread, one call at a time (calls are serialized): a completion waits for a parse that is running.
class CompletionSession {
public:
    CompletionSession();

    // Parses `content` as filePath: from scratch the first time and for another file or other flags, else a reparse.
    // Nothing is done when the unit was already parsed from exactly this. Not needed after each edit: completeAt() takes
    // the text as it is now. False when libclang gives no unit. (Parsing from scratch includes the one reparse that fills
    // the cache; it isn't in reparseCount().)
    bool refresh(const std::string& filePath, const std::string& content,
                 const std::vector<std::string>& compileArgs = defaultCompileArgs());
    // Frees the unit; the next refresh() parses from scratch.
    void drop();

    // Whether there is a unit, and it is for this file and these flags.
    bool isFor(const std::string& filePath, const std::vector<std::string>& compileArgs) const;

    // As Session::completeAt() and Session::signaturesAt(). Empty before refresh().
    std::vector<Completion> completeAt(const std::string& content, std::size_t offset) const;
    std::vector<Signature> signaturesAt(const std::string& content, std::size_t offset) const;

    std::size_t parseCount() const;
    std::size_t reparseCount() const;

private:
    mutable std::mutex mutex_;
    ClangIndex index_;
    mutable std::unique_ptr<CXTranslationUnitImpl, TranslationUnitDeleter> unit_;   // after index_: freed before it. A crash drops it
    std::string path_;
    std::vector<std::string> args_;
    std::string parsed_;   // the text of the last parse
    std::size_t parses_ = 0;
    std::size_t reparses_ = 0;
};

} // namespace cpptools
