#pragma once

// A file a class edit changed without opening it (CL-3c): its text and the edits made to it, no window. It publishes its
// unsaved text like an editor, so the index, the class model and the checks see it. Opening the file makes a real
// editor from it (DocumentTabs), the edits replayed as that editor's undo steps.

#include "NativeEditor.h"
#include "ProblemList.h"

#include <map>
#include <string>
#include <vector>

namespace CodeToolsVsix
{
    // Not a view: owned by DocumentTabs like any tab's editor (Tab::editor).
    class HiddenBuffer : public NativeEditor
    {
    public:
        HiddenBuffer() = default;
        ~HiddenBuffer() override;

        bool load(const wchar_t* filePath, std::size_t filePathLength) override;
        bool save(const wchar_t* filePath, std::size_t filePathLength) override;
        bool isDirty() const override { return text_ != saved_; }
        bool execCommand(EditorCommand, std::uint32_t, const EditorCommandArgs*) override { return false; }
        std::wstring currentPath() const override { return path_; }
        bool documentText(std::wstring& out) const override;
        bool replaceDocumentText(std::size_t offset, std::size_t length, const std::wstring& text) override;
        bool replaceDocumentEdits(const std::vector<TextEdit>& edits) override;
        // Kept, by source, and given to the editor the file opens in (replayInto).
        void showBuildProblems(const std::string& source, std::uint64_t run, const std::vector<BuildProblem>& problems) override;

        // The text as loaded or last saved, and each change since, in order: what a real editor replays.
        const std::wstring& savedText() const { return saved_; }
        const std::vector<std::vector<TextEdit>>& history() const { return history_; }
        // Gives `editor` (loaded from the same file) this buffer's text: the edits one undo step each when its text is
        // what this one started from, else the whole text in one step; then the marks it was given. False when the editor
        // refused.
        bool replayInto(NativeEditor& editor) const;
        // An editor took over the file: going away no longer clears its published text.
        void handOver() { path_.clear(); }

    private:
        void publish() const;
        bool replayText(NativeEditor& editor) const;

        std::wstring path_;
        std::wstring text_;
        std::wstring saved_;
        std::vector<std::vector<TextEdit>> history_;
        struct Marks
        {
            std::uint64_t run = 0;
            std::vector<BuildProblem> problems;
        };
        std::map<std::string, Marks> marks_;
    };
}
