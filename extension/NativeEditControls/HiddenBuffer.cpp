#include "HiddenBuffer.h"

#include "DocumentEditService.h"
#include "TextEncoding.h"
#include "WorkspaceInfo.h"

#include <cpptools/projectindex.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>

namespace CodeToolsVsix
{
    HiddenBuffer::~HiddenBuffer()
    {
        if (!path_.empty()) {
            WorkspaceInfo::instance().setUnsavedText(cpptools::ProjectIndex::normalizePath(std::filesystem::path(path_).generic_u8string()),
                                                     nullptr);
        }
    }

    bool HiddenBuffer::load(const wchar_t* filePath, std::size_t filePathLength)
    {
        const std::wstring path(filePath, filePathLength);
        std::ifstream in(std::filesystem::path(path), std::ios::binary);
        if (!in) {
            return false;
        }
        const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        path_ = path;
        text_ = utf8ToWide(bytes);
        saved_ = text_;
        history_.clear();
        publish();
        notifyStateChanged();
        return true;
    }

    bool HiddenBuffer::save(const wchar_t* filePath, std::size_t filePathLength)
    {
        const std::wstring path(filePath, filePathLength);
        {
            std::ofstream out(std::filesystem::path(path), std::ios::binary | std::ios::trunc);
            out << wideToUtf8(text_);
            if (!out) {
                return false;
            }
        }
        path_ = path;
        saved_ = text_;
        publish();   // saved: the disk has it now
        notifyStateChanged();
        return true;
    }

    bool HiddenBuffer::documentText(std::wstring& out) const
    {
        out = text_;
        return true;
    }

    bool HiddenBuffer::replaceDocumentText(std::size_t offset, std::size_t length, const std::wstring& text)
    {
        return replaceDocumentEdits({ TextEdit{ offset, length, text } });
    }

    bool HiddenBuffer::replaceDocumentEdits(const std::vector<TextEdit>& edits)
    {
        std::wstring changed = text_;
        if (!applyTextEdits(changed, edits)) {
            return false;
        }
        const bool wasDirty = isDirty();
        text_ = std::move(changed);
        history_.push_back(edits);
        publish();
        if (wasDirty != isDirty()) {
            notifyStateChanged();
        }
        return true;
    }

    void HiddenBuffer::showBuildProblems(const std::string& source, std::uint64_t run, const std::vector<BuildProblem>& problems)
    {
        marks_[source] = Marks{ run, problems };
    }

    bool HiddenBuffer::replayInto(NativeEditor& editor) const
    {
        if (!replayText(editor)) {
            return false;
        }
        for (const auto& [source, marks] : marks_) {
            editor.showBuildProblems(source, marks.run, marks.problems);
        }
        return true;
    }

    bool HiddenBuffer::replayText(NativeEditor& editor) const
    {
        std::wstring now;
        if (!editor.documentText(now)) {
            return false;
        }
        if (now == text_) {
            return true;
        }
        if (now == saved_) {
            for (const std::vector<TextEdit>& step : history_) {
                if (!editor.replaceDocumentEdits(step)) {
                    return false;
                }
            }
            editor.documentText(now);
            if (now == text_) {
                return true;
            }
        }
        // Read differently (or the replay drifted): the whole text in one step.
        return editor.replaceDocumentText(0, now.size(), text_);
    }

    void HiddenBuffer::publish() const
    {
        if (path_.empty()) {
            return;
        }
        std::shared_ptr<const std::string> text;
        if (isDirty()) {
            text = std::make_shared<const std::string>(wideToUtf8(text_));
        }
        WorkspaceInfo::instance().setUnsavedText(cpptools::ProjectIndex::normalizePath(std::filesystem::path(path_).generic_u8string()),
                                                 std::move(text));
    }
}
