// HoverTooltip with real windows: small ones, shown for a moment, that never take the focus.
#include "../extension/NativeEditControls/HoverTooltip.h"

#include "../3rdparty/newui/unittests/testowner.h"

#include <newui/rootview.h>
#include <newui/subview.h>
#include <newui/win32/nativehandles.h>

#include <gtest/gtest.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <string>
#include <vector>

using CodeToolsVsix::HoverTooltip;

namespace {

constexpr const wchar_t* kTipClass = L"ViewhoverTooltip";

// A top-level window, above the others, that nobody activates.
class HostWindow {
public:
    HostWindow() {
        window_ = ::CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"Static", L"", WS_POPUP, 100, 100, 500, 300, nullptr, nullptr,
                                    ::GetModuleHandleW(nullptr), nullptr);
        ::ShowWindow(window_, SW_SHOWNOACTIVATE);
    }
    HostWindow(const HostWindow&) = delete;
    HostWindow& operator=(const HostWindow&) = delete;
    ~HostWindow() { ::DestroyWindow(window_); }
    HWND handle() const { return window_; }

private:
    HWND window_ = nullptr;
};

std::vector<HWND> tips() {
    std::vector<HWND> found;
    ::EnumThreadWindows(::GetCurrentThreadId(), [](HWND window, LPARAM param) -> BOOL {
        wchar_t name[64] = {};
        ::GetClassNameW(window, name, 64);
        if (std::wstring(name) == kTipClass) {
            reinterpret_cast<std::vector<HWND>*>(param)->push_back(window);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&found));
    return found;
}

std::wstring textOf(HWND window) {
    wchar_t text[4096] = {};
    ::GetWindowTextW(window, text, 4096);
    return text;
}

RECT boundsOf(HWND window) {
    RECT bounds{};
    ::GetWindowRect(window, &bounds);
    return bounds;
}

class HoverTooltipTest : public ::testing::Test {
protected:
    void SetUp() override {
        root_ = owner_.make<newui::RootView>(newui::win32::toNativeHandle(host_.handle()), newui::win32::toNativeInstance(::GetModuleHandleW(nullptr)),
                                             newui::Rect(0.0f, 0.0f, 500.0f, 300.0f), "tooltipTestRoot");
        ASSERT_TRUE(root_->initialize());
        view_ = new newui::SubView();
        view_->setVisible(true);
        root_->addChild(view_);
        view_->setBounds(newui::Rect(0.0f, 0.0f, 500.0f, 300.0f));
        tip_ = view_->createOwned<HoverTooltip>();
    }

    HostWindow host_;
    TestOwner owner_;
    newui::RootView* root_ = nullptr;
    newui::SubView* view_ = nullptr;
    HoverTooltip* tip_ = nullptr;
};

} // namespace

TEST_F(HoverTooltipTest, ShowsAboveItsWindowAndLeavesTheMouseAndTheFocusAlone) {
    const HWND foreground = ::GetForegroundWindow();
    const HWND active = ::GetActiveWindow();
    const HWND focus = ::GetFocus();
    EXPECT_FALSE(tip_->visible());
    tip_->show(*view_, newui::Point(150.0f, 150.0f), "int total\nthe sum");
    ASSERT_EQ(tips().size(), 1u);
    const HWND window = tips().front();
    EXPECT_TRUE(tip_->visible());
    EXPECT_TRUE(::IsWindowVisible(window));
    EXPECT_EQ(textOf(window), L"int total\nthe sum");
    const RECT at = boundsOf(window);
    EXPECT_EQ(at.left, 150);
    EXPECT_EQ(at.top, 150);
    EXPECT_GT(at.right - at.left, 40);
    EXPECT_GT(at.bottom - at.top, 25);
    EXPECT_EQ(::WindowFromPoint(POINT{ at.left + 10, at.top + 10 }), newui::win32::toHWND(root_->windowHandle())) << "a click goes through it";
    EXPECT_EQ(::GetActiveWindow(), active);
    EXPECT_EQ(::GetFocus(), focus);
    EXPECT_EQ(::GetForegroundWindow(), foreground);

    tip_->hide();
    EXPECT_FALSE(tip_->visible());
    EXPECT_FALSE(::IsWindowVisible(window));
}

TEST_F(HoverTooltipTest, FollowsTheTextAndThePointerInOneWindow) {
    tip_->show(*view_, newui::Point(150.0f, 150.0f), "short");
    ASSERT_EQ(tips().size(), 1u);
    const HWND window = tips().front();
    const RECT narrow = boundsOf(window);
    std::string text;
    for (int i = 0; i < 60; ++i) {
        text += "a longer text ";
    }
    tip_->show(*view_, newui::Point(160.0f, 170.0f), text);
    ASSERT_EQ(tips(), std::vector<HWND>{ window });
    const RECT wide = boundsOf(window);
    EXPECT_EQ(wide.left, 160);
    EXPECT_EQ(wide.top, 170);
    const float scale = root_->displayMetrics().dpiScale();
    EXPECT_GT(wide.right - wide.left, narrow.right - narrow.left);
    EXPECT_LE(static_cast<float>(wide.right - wide.left), 420.0f * scale) << "wrapped";
    EXPECT_GT(wide.bottom - wide.top, 2 * (narrow.bottom - narrow.top));

    tip_->show(*view_, newui::Point(160.0f, 170.0f), "");
    EXPECT_FALSE(tip_->visible());
    EXPECT_FALSE(::IsWindowVisible(window));
    tip_->show(*view_, newui::Point(160.0f, 170.0f), "again");
    EXPECT_TRUE(::IsWindowVisible(window));
}

TEST_F(HoverTooltipTest, StaysOnTheMonitor) {
    MONITORINFO monitor{ sizeof(monitor) };
    ASSERT_TRUE(::GetMonitorInfoW(::MonitorFromWindow(host_.handle(), MONITOR_DEFAULTTONEAREST), &monitor));
    const RECT& work = monitor.rcWork;
    tip_->show(*view_, newui::Point(static_cast<float>(work.right - 3), static_cast<float>(work.bottom - 3)), "in the corner");
    ASSERT_EQ(tips().size(), 1u);
    const RECT at = boundsOf(tips().front());
    EXPECT_LE(at.right, work.right);
    EXPECT_LE(at.bottom, work.bottom);
    EXPECT_GE(at.left, work.left);
    EXPECT_GE(at.top, work.top);
}

TEST_F(HoverTooltipTest, GoesWithItsViewAndMovesToAnotherWindow) {
    HostWindow other;
    auto* second = owner_.make<newui::RootView>(newui::win32::toNativeHandle(other.handle()), newui::win32::toNativeInstance(::GetModuleHandleW(nullptr)),
                                                newui::Rect(0.0f, 0.0f, 500.0f, 300.0f), "tooltipTestRoot2");
    ASSERT_TRUE(second->initialize());
    auto* there = new newui::SubView();
    second->addChild(there);

    tip_->show(*view_, newui::Point(150.0f, 150.0f), "here");
    ASSERT_EQ(tips().size(), 1u);
    EXPECT_EQ(::GetWindow(tips().front(), GW_OWNER), host_.handle());
    tip_->show(*there, newui::Point(150.0f, 150.0f), "there");
    ASSERT_EQ(tips().size(), 1u) << "the first window is gone";
    EXPECT_EQ(::GetWindow(tips().front(), GW_OWNER), other.handle());

    view_->free();
    EXPECT_TRUE(tips().empty());
}
