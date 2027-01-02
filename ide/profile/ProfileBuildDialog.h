#pragma once

#include <newui/controls.h>
#include <newui/dialogs.h>

#include <string>

namespace codetools
{
    // Asked before a build is profiled that would mislead: use a preset made for it, record anyway, or don't. The chrome is
    // Resources/profilebuild.newui.
    class ProfileBuildDialog : public newui::Dialog
    {
    public:
        enum class Answer { Cancel, Preset, Anyway };

        ProfileBuildDialog();

        // Before showModal(). `usePreset`: the button's text; empty: there is no preset to use.
        void setContext(const std::string& problem, const std::string& advice, const std::string& usePreset);
        Answer answer() const { return answer_; }

    private:
        void wire(const char* button, Answer answer);

        Answer answer_ = Answer::Cancel;
    };
}
