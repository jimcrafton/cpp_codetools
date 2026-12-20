#pragma once

// Change Signature for a method (CL-3c): add, remove and reorder its parameters. Loaded from changesignature.newui.

#include "ClassEditBackend.h"

#include <newui/dialogs.h>

#include <string>
#include <vector>

namespace newui
{
    class Button;
    class Label;
    class ListView;
    class TextField;
}

namespace CodeToolsVsix
{
    // Modal, on the caller's stack.
    // @ui role=dialog: runs the dialog on the stack and wires the controls its .newui loaded while open
    class ChangeSignatureDialog : public newui::Dialog
    {
    public:
        // `parameters`: as written now, one each ("int dy = 0").
        ChangeSignatureDialog(const std::string& methodName, const std::vector<std::string>& parameters);

        // The new list, once showModal() returned Ok.
        const std::vector<MemberEditParameter>& parameters() const { return rows_; }

        // "int dy = 0" -> ("int dy", "0").
        static MemberEditParameter split(const std::string& parameter, int from);
        // A row as the list shows it.
        static std::string rowText(const MemberEditParameter& row);

    private:
        void refreshList();
        void loadSelected();
        void storeField();
        void refreshPreview();
        void move(int step);

        std::string methodName_;
        std::vector<MemberEditParameter> rows_;
        bool loading_ = false;   // filling the fields from a row: their changes aren't edits
        newui::ListView* list_ = nullptr;
        newui::TextField* declaration_ = nullptr;
        newui::TextField* defaultValue_ = nullptr;
        newui::TextField* valueAtCalls_ = nullptr;
        newui::Button* remove_ = nullptr;
        newui::Button* up_ = nullptr;
        newui::Button* down_ = nullptr;
        newui::Label* preview_ = nullptr;
    };
}
