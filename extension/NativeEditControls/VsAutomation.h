#pragma once

namespace CodeToolsVsix
{
    // GUI test automation inside VS. Built only with CPPTOOLS_VS_AUTOMATION (off by default, never in a
    // shipped VSIX); even then it listens only while the CodeTools.automation.pipe option names a pipe.
    // The pipe is newui's automation server (see 3rdparty/newui/automation.md): every editor and tool
    // window the DLL creates is exposed to it.
    class VsAutomation
    {
    public:
        // Hooks window creation and follows the option. Called once, from NativeEditControl_SetHost.
        static void install();
    };
}
