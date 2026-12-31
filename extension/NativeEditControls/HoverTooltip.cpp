#include "HoverTooltip.h"

#include <newui/application.h>
#include <newui/displayunit.h>
#include <newui/fontmanager.h>
#include <newui/popuptool.h>
#include <newui/rootview.h>
#include <newui/text.h>
#include <newui/uicolormanager.h>
#include <newui/utils.h>
#include <newui/win32/nativehandles.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cmath>
#include <stdexcept>

namespace CodeToolsVsix
{
    namespace
    {
        using Role = newui::UIColorRole;

        // At 96 dpi.
        constexpr float kWidest = 400.0f;
        constexpr float kPadX = 8.0f;
        constexpr float kPadY = 5.0f;
        constexpr double kCorner = 4.0;

        // All the window shows: a newui::SubView, owned by the TooltipWindow it fills.
        class TooltipText : public newui::SubView
        {
        public:
            TooltipText()
            {
                setName("tooltipText");
                setVisible(true);
            }

            void setText(const std::string& text) { storage_.setText(newui::utf8ToUtf16(text)); }

            // The size it needs at that scale.
            newui::Size fit(float scale)
            {
                scale_ = scale;
                constexpr float kAnyHeight = 100000.0f;
                layout_.update(storage_, newui::FontManager::uiFont(), kWidest * scale, kAnyHeight);
                return newui::Size(std::ceil(layout_.contentWidth()) + 2.0f * std::round(kPadX * scale),
                                   std::ceil(layout_.contentHeight()) + 2.0f * std::round(kPadY * scale));
            }

            void paint(BLContext& ctx) override
            {
                const newui::Size size = bounds().size();
                const BLRoundRect card(0.5, 0.5, size.width - 1.0, size.height - 1.0, kCorner * scale_);
                ctx.fill_round_rect(card, newui::UIColorManager::colorFor(Role::ControlBackground).toBLRgba32());
                ctx.set_stroke_width(1.0);
                ctx.stroke_round_rect(card, newui::UIColorManager::colorFor(Role::ControlBorder).toBLRgba32());
                const float x = std::round(kPadX * scale_);
                const float y = std::round(kPadY * scale_);
                ctx.save();
                ctx.translate(x, y);
                renderer_.render(ctx, static_cast<int>(size.width - x), static_cast<int>(size.height - y), layout_,
                                 newui::UIColorManager::colorFor(Role::ControlText));
                ctx.restore();
            }

        private:
            newui::text::TextStorage storage_;
            newui::text::TextLayoutEngine layout_;
            newui::text::TextRenderer renderer_;
            float scale_ = 1.0f;
        };
    }

    // A newui::PopupTool, owned by the HoverTooltip that shows it.
    class TooltipWindow : public newui::PopupTool
    {
    public:
        explicit TooltipWindow(newui::NativeWindowHandle over)
            : newui::PopupTool(over, newui::Application::instance().instanceHandle(), newui::Rect(0.0f, 0.0f, 1.0f, 1.0f), "hoverTooltip"),
              over_(over)
        {
            setDismissOnFocusLost(false);
            text_ = new TooltipText();
            addChild(text_);
        }

        newui::NativeWindowHandle over() const { return over_; }

        void preCreateHints(size_t& classFlags, size_t& styleFlags, size_t& exStyleFlags) override
        {
            newui::PopupTool::preCreateHints(classFlags, styleFlags, exStyleFlags);
            // Layered and transparent: Windows looks through it for the mouse, and so does WindowFromPoint().
            exStyleFlags |= WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
        }

        void postCreate() override
        {
            newui::PopupTool::postCreate();
            // Before initialize() does it in a way that would activate it.
            ::ShowWindow(newui::win32::toHWND(windowHandle()), SW_SHOWNOACTIVATE);
        }

        void show(const newui::Point& screen, const std::string& text)
        {
            const HWND window = newui::win32::toHWND(windowHandle());
            text_->setText(text);
            ::SetWindowTextW(window, newui::utf8ToWide(text).c_str());   // for screen readers and the GUI tests
            // Going to a monitor with another scale changes the size it needs, once it is there.
            for (int attempt = 0; attempt < 2; ++attempt) {
                const float scale = displayMetrics().dpiScale();
                place(screen, text_->fit(scale));
                if (displayMetrics().dpiScale() == scale) {
                    break;
                }
            }
            repaintNow();
            ::ShowWindow(window, SW_SHOWNOACTIVATE);
        }

        void hide() { ::ShowWindow(newui::win32::toHWND(windowHandle()), SW_HIDE); }

    private:
        void place(const newui::Point& screen, const newui::Size& size)
        {
            MONITORINFO monitor{ sizeof(monitor) };
            ::GetMonitorInfoW(::MonitorFromPoint(POINT{ static_cast<LONG>(screen.x), static_cast<LONG>(screen.y) }, MONITOR_DEFAULTTONEAREST), &monitor);
            const RECT& work = monitor.rcWork;
            const auto within = [](float at, float length, LONG from, LONG to) {
                const float last = static_cast<float>(to) - length;
                const float first = static_cast<float>(from);
                at = at < last ? at : last;
                return std::floor(at > first ? at : first);
            };
            text_->setBounds(newui::Rect(0.0f, 0.0f, size.width, size.height));
            setBounds(newui::Rect(within(screen.x, size.width, work.left, work.right), within(screen.y, size.height, work.top, work.bottom),
                                  size.width, size.height));
        }

        newui::NativeWindowHandle over_;
        TooltipText* text_ = nullptr;   // our child
    };

    void HoverTooltip::show(const newui::SubView& over, const newui::Point& screen, const std::string& text)
    {
        const newui::RootView* root = over.rootView();
        if (text.empty() || root == nullptr || root->windowHandle() == nullptr) {
            hide();
            return;
        }
        if (window_ != nullptr && window_->over() != root->windowHandle()) {
            window_->free();
            window_ = nullptr;
        }
        if (window_ == nullptr) {
            window_ = createOwned<TooltipWindow>(root->windowHandle());
            if (!window_->initialize()) {
                throw std::runtime_error("HoverTooltip::show: no window");
            }
        }
        window_->show(screen, text);
        visible_ = true;
    }

    void HoverTooltip::hide()
    {
        if (visible_) {
            window_->hide();
        }
        visible_ = false;
    }
}
