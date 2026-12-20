#pragma once

#include <newui/controls.h>
#include <newui/dialogs.h>

#include <cstddef>
#include <string>
#include <vector>

namespace codetools
{
    // The files a class edit changed in hidden buffers, each with its diff (docs/class-view-plan.md CL-3c). Modal, on the
    // stack; the chrome is Resources/classeditreview.newui. chosen() is the file to open in a tab ("" none).
    // @ui role=dialog: a modal dialog on the stack that wires the controls its .newui loaded
    class ClassEditReviewDialog : public newui::Dialog
    {
    public:
        struct File
        {
            std::wstring path;
            std::wstring before;   // the file on disk
            std::wstring after;    // the buffer
        };

        ClassEditReviewDialog();

        void setFiles(const std::string& title, std::vector<File> files);
        const std::wstring& chosen() const { return chosen_; }

        // The diff as the dialog shows it: changed lines with "+ " / "- ", three lines around them, "@@ line N" between.
        static std::wstring diffText(const std::wstring& before, const std::wstring& after);

    private:
        void showSelected();

        std::vector<File> files_;
        std::wstring chosen_;
        // Owned by the dialog's view tree.
        newui::Label* title_ = nullptr;
        newui::ListView* list_ = nullptr;
        newui::TextControl* diff_ = nullptr;
    };
}
