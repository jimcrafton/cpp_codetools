#include "ProfileBuildDialog.h"

#include <newui/bundle.h>

namespace codetools
{
    ProfileBuildDialog::ProfileBuildDialog()
    {
        setName("profilebuild");
        newui::Bundle::instance().loadDialog(*this);
        wire("profilePreset", Answer::Preset);
        wire("profileAnyway", Answer::Anyway);
        wire("profileCancel", Answer::Cancel);
    }

    void ProfileBuildDialog::wire(const char* button, Answer answer)
    {
        if (auto* found = rootView().findView<newui::Button>(button))
        {
            found->onClick.add([this, answer](newui::Control&) {
                answer_ = answer;
                close(answer == Answer::Cancel ? newui::DialogResult::Cancel : newui::DialogResult::Ok);
                return newui::SyncReturn::Handled;
            });
        }
    }

    void ProfileBuildDialog::setContext(const std::string& problem, const std::string& advice, const std::string& usePreset)
    {
        if (auto* label = rootView().findView<newui::Label>("profileProblem"))
        {
            label->setText(problem);
        }
        if (auto* label = rootView().findView<newui::Label>("profileAdvice"))
        {
            label->setText(advice);
        }
        if (auto* button = rootView().findView<newui::Button>("profilePreset"))
        {
            button->setText(usePreset);
            button->setVisible(!usePreset.empty());
        }
    }
}
