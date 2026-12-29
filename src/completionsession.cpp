#include "cpptools/completionsession.h"
#include "cpptools/log.h"
#include "clangunit.h"

namespace cpptools {

CompletionSession::CompletionSession() = default;

bool CompletionSession::refresh(const std::string& filePath, const std::string& content,
                                const std::vector<std::string>& compileArgs) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (unit_ && path_ == filePath && args_ == compileArgs) {
        if (parsed_ == content) {
            return true;
        }
        const CXErrorCode error = detail::reparseUnit(unit_.get(), "completion reparse", filePath, content, compileArgs);
        if (error == CXError_Success) {
            parsed_ = content;
            ++reparses_;
            return true;
        }
    }
    unit_.reset();   // another file or flags, or a failed reparse, which leaves the unit unusable
    CXErrorCode error = CXError_Success;
    unit_ = detail::parseFresh(index_.get(), filePath, content, compileArgs,
                               detail::sessionParseOptions() | CXTranslationUnit_CacheCompletionResults, &error, "completion parse");
    if (!unit_ && error == CXError_Crashed) {
        return false;   // said by the quarantine
    }
    if (!unit_) {
        log(Severity::Error, "completion: failed to parse (libclang error code " + std::to_string(static_cast<int>(error)) +
                                 ") [" + filePath + "]");
        return false;
    }
    // libclang fills the completion cache on a reparse only, never on the first parse: without this, completions stay
    // uncached (10x slower) until the text changes.
    if (detail::reparseUnit(unit_.get(), "completion reparse", filePath, content, compileArgs) != CXError_Success) {
        unit_.reset();
        log(Severity::Error, "completion: failed to fill the cache [" + filePath + "]");
        return false;
    }
    path_ = filePath;
    args_ = compileArgs;
    parsed_ = content;
    ++parses_;
    return true;
}

void CompletionSession::drop() {
    std::lock_guard<std::mutex> lock(mutex_);
    unit_.reset();
    parsed_ = std::string();
}

bool CompletionSession::isFor(const std::string& filePath, const std::vector<std::string>& compileArgs) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return unit_ != nullptr && path_ == filePath && args_ == compileArgs;
}

std::vector<Completion> CompletionSession::completeAt(const std::string& content, std::size_t offset) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return unit_ ? detail::completionsAt(unit_, path_, content, args_, offset) : std::vector<Completion>();
}

std::vector<Signature> CompletionSession::signaturesAt(const std::string& content, std::size_t offset) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return unit_ ? detail::signaturesAt(unit_, path_, content, args_, offset) : std::vector<Signature>();
}

std::size_t CompletionSession::parseCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return parses_;
}

std::size_t CompletionSession::reparseCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return reparses_;
}

} // namespace cpptools
