#pragma once
#include "../extension/NativeEditControls/DesignerView.h"

#include <filesystem>
#include <functional>
#include <optional>
#include <string>

// Makes a DesignerView in a test's stack RootView and frees it before the root goes: a stack RootView never tears its
// tree down itself, so its owned designer would otherwise be freed after the root's own members are gone.
class TestDesigner
{
public:
    explicit TestDesigner(newui::RootView& root, newui::SubView* contentHost = nullptr, bool ownBar = true)
        : view_(CodeToolsVsix::DesignerView::create(root, contentHost, ownBar)) {}
    ~TestDesigner()
    {
        if (view_ != nullptr) {
            view_->free();
        }
    }
    TestDesigner(const TestDesigner&) = delete;
    TestDesigner& operator=(const TestDesigner&) = delete;

    CodeToolsVsix::DesignerView& view() { return *view_; }
    // For a test that frees the view itself.
    CodeToolsVsix::DesignerView* release()
    {
        CodeToolsVsix::DesignerView* view = view_;
        view_ = nullptr;
        return view;
    }

private:
    CodeToolsVsix::DesignerView* view_;
};

// Answers the designer's query delegates as a host would.
inline void answerOpenLocation(CodeToolsVsix::DesignerView& view,
                               std::function<bool(const std::wstring&, std::size_t, std::size_t)> answer)
{
    view.onOpenLocation.add([answer](CodeToolsVsix::DesignerView&, const std::wstring& path, std::size_t line,
                                     std::size_t column, bool& opened) {
        opened = answer(path, line, column);
        return newui::SyncReturn::Handled;
    });
}

inline void answerNewControllerPrompt(
    CodeToolsVsix::DesignerView& view,
    std::function<std::optional<CodeToolsVsix::ControllerRef>(const std::filesystem::path&, const std::string&, const std::string&)> answer)
{
    view.onNewControllerPrompt.add([answer](CodeToolsVsix::DesignerView&, const std::filesystem::path& document,
                                            const std::string& className, const std::string& header,
                                            std::optional<CodeToolsVsix::ControllerRef>& choice) {
        choice = answer(document, className, header);
        return newui::SyncReturn::Handled;
    });
}
