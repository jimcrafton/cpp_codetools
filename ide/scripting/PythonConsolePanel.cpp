#include "PythonConsolePanel.h"

#include "ScriptConsoleModel.h"
#include "ScriptHandlersView.h"

#include <newui/bundle.h>
#include <newui/controls.h>
#include <newui/fontmanager.h>
#include <newui/keyboard_constants.h>
#include <newui/layout.h>
#include <newui/rootview.h>
#include <newui/utils.h>

#include <stdexcept>

namespace codetools
{
    template <typename T>
    T* PythonConsolePanel::need(const char* name)
    {
        T* view = findView<T>(name);
        if (view == nullptr)
        {
            throw std::runtime_error(std::string("PythonConsolePanel: pythonconsole.newui has no view named \"") + name + "\"");
        }
        return view;
    }

    PythonConsolePanel::PythonConsolePanel(ScriptConsoleModel& model) : model_(&model)
    {
        setName("pythonConsolePanel");
        setVisible(true);
        setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
        auto* content = dynamic_cast<newui::SubView*>(newui::Bundle::instance().loadView("pythonconsole"));
        if (content == nullptr)
        {
            throw std::runtime_error("PythonConsolePanel: pythonconsole.newui cannot be loaded");
        }
        content->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        addChild(content);
        handlers_ = new ScriptHandlersView(model);
        addChild(handlers_);
        output_ = need<newui::TextControl>("pythonConsoleOutput");
        input_ = need<newui::TextField>("pythonConsoleInput");
        cancel_ = need<newui::Button>("pythonConsoleCancel");
        handlersButton_ = need<newui::Button>("pythonConsoleHandlers");

        auto* scroll = need<newui::ScrollView>("pythonConsoleScroll");
        scroll->vBar()->useFluentStyle(true);
        scroll->hBar()->useFluentStyle(true);
        output_->setFont(newui::FontManager::monospaceFont(12.0f));
        output_->inputTraits().setReadOnly(true);
        input_->setFont(newui::FontManager::monospaceFont(12.0f));
        input_->setPlaceholder("Python: Enter runs, Up and Down recall");

        connect(model.onChanged, [this](newui::Model&) {
            refresh();
            return newui::SyncReturn::Ignored;
        });
        connect(model.onFreeing(), [this](newui::Component&) {
            model_ = nullptr;
            return newui::SyncReturn::Ignored;
        });
        connect(input_->onReturnPressed, [this](newui::TextField&) {
            if (model_ != nullptr && !model_->running())
            {
                const std::string code = newui::utf16ToUtf8(input_->text());
                input_->setText(u"");
                model_->execute(code);
            }
            return newui::SyncReturn::Handled;
        });
        connect(input_->onKeyPreview, [this](newui::TextField&, std::uint32_t keyMask, int, int, std::uint32_t key) {
            if ((keyMask & (newui::kmCtrl | newui::kmAlt | newui::kmShift)) != 0)
            {
                return newui::SyncReturn::Ignored;
            }
            if (key == newui::vkUpArrow || key == newui::vkDownArrow)
            {
                recall(key == newui::vkUpArrow ? -1 : 1);
                return newui::SyncReturn::Handled;
            }
            if (key == newui::vkEscape && model_ != nullptr && model_->running())
            {
                model_->cancel();
                return newui::SyncReturn::Handled;
            }
            return newui::SyncReturn::Ignored;
        });
        connect(output_->onKeyDownFirst, [this](newui::TextControl&, std::uint32_t, std::uint32_t key) {
            if (key == newui::vkEscape && model_ != nullptr && model_->running())
            {
                model_->cancel();
                return newui::SyncReturn::Handled;
            }
            return newui::SyncReturn::Ignored;
        });
        connect(handlersButton_->onClick, [this](newui::Control&) {
            handlers_->setVisible(!handlers_->isVisible());
            updateLayout();
            takeFocus();   // back from the button
            return newui::SyncReturn::Handled;
        });
        connect(cancel_->onClick, [this](newui::Control&) {
            if (model_ != nullptr)
            {
                model_->cancel();
            }
            return newui::SyncReturn::Handled;
        });
        refresh();
    }

    void PythonConsolePanel::takeFocus()
    {
        if (newui::RootView* root = rootView())
        {
            root->setFocusedSubView(input_);
        }
    }

    void PythonConsolePanel::refresh()
    {
        if (model_ == nullptr)
        {
            return;
        }
        const std::u16string text = newui::utf8ToUtf16(model_->text());
        output_->inputTraits().setReadOnly(false);   // read-only refuses every change, this one included
        output_->setText(text);
        output_->inputTraits().setReadOnly(true);
        output_->caret().setPosition(newui::text::TextPosition(text.size()));   // the end in view
        const std::size_t count = model_->handlers().size();
        handlersButton_->setText(count == 0 ? "Handlers" : "Handlers (" + std::to_string(count) + ")");
        if (cancel_->isEnabled() != model_->running())
        {
            cancel_->setEnabled(model_->running());
        }
    }

    void PythonConsolePanel::recall(int direction)
    {
        const std::optional<std::string> line = model_ != nullptr ? model_->recall(direction) : std::nullopt;
        if (line)
        {
            const std::u16string text = newui::utf8ToUtf16(*line);
            input_->setText(text);
            input_->caret().setPosition(newui::text::TextPosition(text.size()));
        }
    }
}
