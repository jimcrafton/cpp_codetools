#include "ClassDiagramEditor.h"

#include "Logging.h"

#include <newui/rootview.h>
#include <newui/utils.h>

namespace CodeToolsVsix
{
    ClassDiagramEditor::ClassDiagramEditor(HWND hwndParent, int x, int y, int width, int height)
    {
        auto root = std::make_unique<newui::RootView>(
            hwndParent, NativeEditManager::moduleHandle(),
            newui::Rect(static_cast<float>(x), static_cast<float>(y), static_cast<float>(width), static_cast<float>(height)),
            "classDiagramRoot");
        ClassDiagramView* view = ClassDiagramView::create(*root);
        if (view == nullptr || !root->initialize()) {
            logToDebugOut(L"ClassDiagramEditor: the diagram view failed to load");
            return;   // no RootView: windowHandle() reports the failure
        }
        // The view goes with the root, which this editor owns: the subscription can't outlive it.
        view->onStateChanged.add([this](ClassDiagramView&) {
            notifyStateChanged();
            return newui::SyncReturn::Handled;
        });
        setRootView(std::move(root));
    }

    ClassDiagramView* ClassDiagramEditor::view() const
    {
        newui::RootView* root = getRootView();
        return root != nullptr ? dynamic_cast<ClassDiagramView*>(root->findView("classDiagramView")) : nullptr;
    }

    ClassDiagramEditor::~ClassDiagramEditor() = default;

    bool ClassDiagramEditor::load(const wchar_t* filePath, std::size_t filePathLength)
    {
        std::string error;
        if (view() == nullptr || !view()->load(std::wstring(filePath, filePathLength), error)) {
            logToDebugOut(L"ClassDiagramEditor: " + newui::utf8ToWide(error));
            return false;
        }
        return true;
    }

    bool ClassDiagramEditor::save(const wchar_t* filePath, std::size_t filePathLength)
    {
        std::string error;
        if (view() == nullptr || !view()->save(std::wstring(filePath, filePathLength), error)) {
            logToDebugOut(L"ClassDiagramEditor: " + newui::utf8ToWide(error));
            return false;
        }
        notifyStateChanged();
        return true;
    }

    bool ClassDiagramEditor::isDirty() const
    {
        ClassDiagramView* v = view();
        return v != nullptr && v->model().isDirty();
    }

    bool ClassDiagramEditor::execCommand(EditorCommand, std::uint32_t, const EditorCommandArgs*)
    {
        return false;   // no text commands; CL-3 adds the editing ones
    }

    bool ClassDiagramEditor::isNewDocument() const
    {
        ClassDiagramView* v = view();
        return v != nullptr && v->isNew();
    }

    bool ClassDiagramEditor::isUntouchedNewDocument() const
    {
        ClassDiagramView* v = view();
        return v != nullptr && v->isUntouchedNew();
    }

    bool ClassDiagramEditor::loadNew(const std::wstring& path, const std::string& text)
    {
        std::string error;
        ClassDiagramView* v = view();
        if (v == nullptr || !v->loadNew(path, text, error)) {
            logToDebugOut(L"ClassDiagramEditor: " + newui::utf8ToWide(error));
            return false;
        }
        notifyStateChanged();
        return true;
    }

    std::wstring ClassDiagramEditor::currentPath() const
    {
        ClassDiagramView* v = view();
        return v != nullptr ? v->path() : std::wstring();
    }

    bool ClassDiagramEditor::replaceDocumentText(std::size_t offset, std::size_t length, const std::wstring& text)
    {
        std::wstring now;
        if (!documentText(now) || offset > now.size() || length > now.size() - offset) {
            return false;
        }
        now.replace(offset, length, text);
        std::string error;
        return view()->model().restoreText(newui::wideToUtf8(now), error);
    }

    bool ClassDiagramEditor::documentText(std::wstring& out) const
    {
        ClassDiagramView* v = view();
        if (v == nullptr) {
            return false;
        }
        out = newui::utf8ToWide(v->model().text());
        return true;
    }
}
