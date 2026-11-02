#include "VsAutomation.h"

#ifdef CPPTOOLS_VS_AUTOMATION

#include "AutomationHook.h"
#include "NativeEditor.h"
#include "Settings.h"
#include "TextEncoding.h"

#include <newui/automation.h>

namespace CodeToolsVsix
{
    namespace
    {
        newui::Connection settingConnection;
        bool listening = false;

        void apply()
        {
            const std::string pipe = wideToUtf8(Settings::instance().getString(Settings::kAutomationPipe));
            if (listening) {
                newui::Automation::stop();
                listening = false;
            }
            if (!pipe.empty()) {
                listening = newui::Automation::start(pipe, *NativeEditManager::runLoop());
            }
        }

        newui::SyncReturn handleSetting(Settings&, std::string key)
        {
            if (key == Settings::kAutomationPipe.key) {
                apply();
            }
            return newui::SyncReturn::Handled;
        }
    }

    void VsAutomation::install()
    {
        NativeEditManager::startRunLoop();
        NativeEditManager::runLoop()->post([]() {
            AutomationHook::install([](newui::RootView& root) { newui::Automation::expose(root); });
            Settings::instance().setRunLoop(NativeEditManager::runLoop());
            settingConnection = Settings::instance().onChanged.add(&handleSetting);
            apply();
        });
    }
}

#else

namespace CodeToolsVsix
{
    void VsAutomation::install() {}
}

#endif
