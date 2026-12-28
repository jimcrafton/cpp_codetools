#include "DesignerEditor.h"
#include "Logging.h"
#include <newui/utils.h>

namespace CodeToolsVsix
{
    DesignerEditor::DesignerEditor(HWND hwndParent, int x, int y, int width, int height, bool ownBar)
    {
        auto root = std::make_unique<newui::RootView>(
            hwndParent, NativeEditManager::moduleHandle(),
            newui::Rect(static_cast<float>(x), static_cast<float>(y), static_cast<float>(width), static_cast<float>(height)),
            "designerEditorRoot");
        attach(*root, nullptr, ownBar);
        if (designer_ == nullptr || !root->initialize()) {
            logToDebugOut(L"DesignerEditor: the root failed to initialize");
            return;   // the base's RootView stays null: windowHandle() reports the failure
        }
        setRootView(std::move(root));
    }

    DesignerEditor::DesignerEditor(newui::RootView* rootView, newui::SubView* contentHost)
    {
        rootViewOwned_ = true;
        attach(*rootView, contentHost, true);
        setRootView(std::unique_ptr<newui::RootView>(rootView));
    }

    DesignerEditor::~DesignerEditor() = default;

    void DesignerEditor::attach(newui::RootView& root, newui::SubView* contentHost, bool ownBar)
    {
        designer_ = DesignerView::create(root, contentHost, ownBar);
        if (designer_ == nullptr) {
            return;
        }
        freeingConnection_ = designer_->onFreeing().add([this](newui::Component&) {
            designer_ = nullptr;
            return newui::SyncReturn::Handled;
        });
        stateConnection_ = designer_->onStateChanged.add([this](DesignerView&) {
            notifyStateChanged();
            return newui::SyncReturn::Handled;
        });
        openLocationConnection_ = designer_->onOpenLocation.add(
            [this](DesignerView&, const std::wstring& path, std::size_t line, std::size_t column, bool& opened) {
                if (openLocationHandler_) {
                    opened = openLocationHandler_(path, line, column);
                }
                return newui::SyncReturn::Handled;
            });
    }

    void DesignerEditor::installDialogPrompts()
    {
        if (designer_ != nullptr) {
            designer_->installDialogPrompts();
        }
    }

    bool DesignerEditor::load(const wchar_t* filePath, std::size_t filePathLength)
    {
        return designer_ != nullptr && designer_->load(filePath, filePathLength);
    }

    bool DesignerEditor::save(const wchar_t* filePath, std::size_t filePathLength)
    {
        return designer_ != nullptr && designer_->save(filePath, filePathLength);
    }

    bool DesignerEditor::isDirty() const
    {
        return designer_ != nullptr && designer_->isDirty();
    }

    bool DesignerEditor::documentText(std::wstring& out) const
    {
        if (designer_ == nullptr) {
            return false;
        }
        out = newui::utf8ToWide(designer_->documentText());
        return true;
    }

    bool DesignerEditor::replaceDocumentText(std::size_t offset, std::size_t length, const std::wstring& text)
    {
        std::wstring now;
        if (!documentText(now) || offset > now.size() || length > now.size() - offset) {
            return false;
        }
        now.replace(offset, length, text);
        return designer_->applyDocumentText(newui::wideToUtf8(now), nullptr);
    }

    bool DesignerEditor::execCommand(EditorCommand command, std::uint32_t flags, const EditorCommandArgs* args)
    {
        return designer_ != nullptr && designer_->execCommand(command, flags, args);
    }

    bool DesignerEditor::canUndo() const
    {
        return designer_ != nullptr && designer_->canUndo();
    }

    bool DesignerEditor::canRedo() const
    {
        return designer_ != nullptr && designer_->canRedo();
    }

    std::wstring DesignerEditor::currentPath() const
    {
        return designer_ != nullptr ? designer_->currentPath() : std::wstring();
    }

    void DesignerEditor::markDirty()
    {
        if (designer_ != nullptr) {
            designer_->markDirty();
        }
    }
}
