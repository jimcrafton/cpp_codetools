#include "ChangePeek.h"

#include <CalloutPlacement.h>

#include <newui/application.h>
#ifdef CPPTOOLS_GUI_AUTOMATION
#include <newui/automation.h>
#endif
#include <newui/bundle.h>
#include <newui/controls.h>
#include <newui/fontmanager.h>
#include <newui/frame.h>
#include <newui/keyboard_constants.h>
#include <newui/layout.h>
#include <newui/popuptool.h>
#include <newui/rootview.h>
#include <newui/uicolormanager.h>
#include <newui/utils.h>

#include <algorithm>
#include <memory>
#include <stdexcept>

namespace codetools
{
    ChangePeek* ChangePeek::show(newui::Frame& frame, const newui::Rect& anchor, const Content& content)
    {
        newui::RootView& root = frame.rootView();
        std::size_t lines = 1 + static_cast<std::size_t>(std::count(content.oldText.begin(), content.oldText.end(), L'\n'));
        lines = lines < 2 ? 2 : lines > kMostLines ? kMostLines : lines;
        const newui::Size size(kWidth, kChrome + kLineHeight * static_cast<float>(lines + 1));
        const newui::Rect at = CodeToolsVsix::placeCallout(anchor, size, CodeToolsVsix::designerWindowScreenRect(&root)).bounds;
        auto* popup = new newui::PopupTool(frame.frameHandle(), newui::Application::instance().instanceHandle(), at, "changePeekPopup");
        if (!popup->initialize())
        {
            popup->free();
            return nullptr;
        }
#ifdef CPPTOOLS_GUI_AUTOMATION
        newui::Automation::expose(*popup);
#endif
        auto* peek = new ChangePeek(*popup, content);
        popup->addChild(peek);
        peek->setBounds(newui::Rect(0.0f, 0.0f, at.width(), at.height()));
        popup->present();
        return peek;
    }

    ChangePeek::ChangePeek(newui::PopupTool& popup, const Content& content) : popup_(&popup)
    {
        setName("changePeek");
        setVisible(true);
        setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
        auto* loaded = dynamic_cast<newui::SubView*>(newui::Bundle::instance().loadView("changepeek"));
        if (loaded == nullptr)
        {
            throw std::runtime_error("ChangePeek: changepeek.newui cannot be loaded");
        }
        loaded->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        addChild(loaded);
        auto* title = findView<newui::Label>("changePeekTitle");
        auto* text = findView<newui::TextControl>("changePeekText");
        if (title == nullptr || text == nullptr)
        {
            throw std::runtime_error("ChangePeek: changepeek.newui lacks a view");
        }
        title->setText(content.title);
        text->setFont(newui::FontManager::monospaceFont(12.0f));
        text->setWordWrap(false);
        text->setText(newui::fromWide(content.oldText.empty() ? L"(only lines were added: Revert takes them out)" : content.oldText));
        if (!content.oldText.empty())
        {
            std::vector<newui::text::LineAnnotation> tints;
            for (std::size_t at = 0; at < content.oldText.size();)
            {
                newui::text::LineAnnotation tint;
                tint.offset = at;
                tint.lineBackground = newui::UIColorManager::colorFor(newui::UIColorRole::DiffRemovedBackground);
                tints.push_back(tint);
                const std::size_t end = content.oldText.find(L'\n', at);
                at = end == std::wstring::npos ? content.oldText.size() : end + 1;
            }
            text->setLineAnnotations(std::move(tints));
        }
        text->controller().inputTraits().setReadOnly(true);
        for (const auto& [name, action] : { std::pair<const char*, Action>{ "changePeekRevert", Action::Revert },
                                            { "changePeekStage", Action::Stage },
                                            { "changePeekDiff", Action::Diff },
                                            { "changePeekNext", Action::Next },
                                            { "changePeekPrevious", Action::Previous } })
        {
            auto* button = findView<newui::Button>(name);
            if (button == nullptr)
            {
                throw std::runtime_error(std::string("ChangePeek: changepeek.newui has no ") + name);
            }
            button->setEnabled(content.several || (action != Action::Next && action != Action::Previous));
            connect(button->onClick, [this, action = action](newui::Control&) {
                act(action);
                return newui::SyncReturn::Handled;
            });
        }
    }

    void ChangePeek::act(Action action)
    {
        onAction(*this, action);
        close();
    }

    void ChangePeek::close()
    {
        popup_->dismiss();   // posted: it goes after this event, with this view
    }
}
