#include "ProfilePaint.h"

#include <newui/rootview.h>
#include <newui/utils.h>
#include <newui/win32/nativehandles.h>

#include <array>

namespace codetools::profilepaint
{
    using Role = newui::UIColorRole;

    namespace
    {
        constexpr double kFillPart = 0.3;
    }

    BLRgba32 colorOf(Role role)
    {
        return newui::UIColorManager::colorFor(role).toBLRgba32();
    }

    BLRgba32 mixed(BLRgba32 color, BLRgba32 under, double part)
    {
        const auto one = [part](std::uint32_t a, std::uint32_t b) { return static_cast<std::uint32_t>(a * part + b * (1.0 - part) + 0.5); };
        return BLRgba32(one(color.r(), under.r()), one(color.g(), under.g()), one(color.b(), under.b()));
    }

    BLRgba32 moduleColor(std::size_t slot)
    {
        constexpr std::array<Role, 3> kRoles = { Role::SeriesColor1, Role::SeriesColor5, Role::SeriesColor7 };
        return colorOf(slot < kRoles.size() ? kRoles[slot] : Role::MutedText);
    }

    BLRgba32 moduleFill(std::size_t slot)
    {
        return mixed(moduleColor(slot), colorOf(Role::ControlBackground), kFillPart);
    }

    void drawText(BLContext& ctx, const newui::Font& font, double x, double top, const std::string& text, BLRgba32 color)
    {
        const BLFont* face = font.blFont();
        if (face != nullptr && face->is_valid() && !text.empty())
        {
            ctx.set_fill_style(color);
            newui::fillText(ctx, newui::pixelSnappedText(ctx, BLPoint(x, top + face->metrics().ascent)), *face, text);
        }
    }

    std::string fitted(const newui::Font& font, const std::string& text, double width)
    {
        const char* const dots = "\xE2\x80\xA6";
        if (width < font.measureText("mmm").width)
        {
            return {};
        }
        if (font.measureText(text).width <= width)
        {
            return text;
        }
        std::size_t fits = 0;
        std::size_t tooLong = text.size();
        while (fits + 1 < tooLong)
        {
            const std::size_t middle = (fits + tooLong) / 2;
            (font.measureText(text.substr(0, middle) + dots).width <= width ? fits : tooLong) = middle;
        }
        while (fits != 0 && (static_cast<unsigned char>(text[fits]) & 0xC0) == 0x80)
        {
            --fits;   // not inside a character
        }
        return text.substr(0, fits) + dots;
    }
}

namespace codetools
{
    namespace
    {
        constexpr float kTipBelow = 20.0f;   // the pointer
    }

    void ProfileTip::over(const newui::SubView& view, const newui::Point& at, const std::string& text)
    {
        const newui::Point screen = view.localToScreen(at);
        if (screen.x == at_.x && screen.y == at_.y)
        {
            return;   // Windows says so again when windows change, after a click for one
        }
        at_ = screen;
        text_ = view.rootView() != nullptr ? text : std::string();
        if (text_.empty())
        {
            hide();
            return;
        }
        view_ = &view;
        if (tip_->visible())
        {
            show();
            return;
        }
        hide();   // it hasn't rested: from the start
        timer_ = newui::RunLoop::current().postDelayed(this, kRest, [this]() { return tick(); });
    }

    void ProfileTip::show()
    {
        tip_->show(*view_, newui::Point(at_.x, at_.y + kTipBelow), text_);
    }

    void ProfileTip::hide()
    {
        tip_->hide();
        if (timer_ != newui::RunLoop::kInvalidTimerHandle && newui::RunLoop::current())
        {
            newui::RunLoop::current().cancelDelayed(timer_);
        }
        timer_ = newui::RunLoop::kInvalidTimerHandle;
    }

    void ProfileTip::beforeDestruction()
    {
        hide();
        newui::Controller::beforeDestruction();
    }

    bool ProfileTip::pointerIsThere() const
    {
        const newui::RootView* root = view_->rootView();
        const HWND window = root != nullptr ? newui::win32::toHWND(root->windowHandle()) : nullptr;
        POINT pointer{};
        return ::IsWindowVisible(window) && ::GetCursorPos(&pointer) && ::WindowFromPoint(pointer) == window;
    }

    bool ProfileTip::tick()
    {
        if (!pointerIsThere())
        {
            tip_->hide();
            timer_ = newui::RunLoop::kInvalidTimerHandle;   // ends with this return
            return true;
        }
        if (!tip_->visible())
        {
            show();
        }
        return false;
    }
}
