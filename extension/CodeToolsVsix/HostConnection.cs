using System;
using System.Runtime.InteropServices;
using System.Threading;

namespace CodeToolsVsix
{
    /// <summary>The one place this host tells NativeEditControls.dll what it can do for it: builds the
    /// HostServices table from each capability's callback and registers it with a single call
    /// (NativeEditControl_SetHost). A new capability is one more member of the table (appended in
    /// HostServices.h and NativeMethods.HostServices) and one more line here - not another export.
    ///
    /// Every callback runs on native's edit thread and returns at once, doing the real work on the UI
    /// thread (see HostDocumentEditor / HostDocumentOpener).</summary>
    internal static class HostConnection
    {
        private static int _registered;

        /// <summary>Registers the table, once per process.</summary>
        public static void EnsureRegistered()
        {
            if (Interlocked.Exchange(ref _registered, 1) != 0)
            {
                return;
            }

            ThemeTracker.EnsureStarted();   // before any native window is made: they take their colors when built

            var services = new HostServices
            {
                Size = (uint)Marshal.SizeOf<HostServices>(),

                LogSink = Marshal.GetFunctionPointerForDelegate(OutputWindowLogger.LogCallback),

                GetText = Marshal.GetFunctionPointerForDelegate(HostDocumentEditor.GetTextCallback),
                ApplyEdits = Marshal.GetFunctionPointerForDelegate(HostDocumentEditor.ApplyEditsCallback),
                OpenLocation = Marshal.GetFunctionPointerForDelegate(HostDocumentOpener.OpenLocationCallback),
                OpenRange = Marshal.GetFunctionPointerForDelegate(HostDocumentOpener.OpenRangeCallback),
            };
            NativeMethods.NativeEditControl_SetHost(ref services);

            // The options go over once the DLL is connected; changes follow from OptionsStorage.
            CodeToolsPackage.Options?.PushAll();
        }
    }
}
