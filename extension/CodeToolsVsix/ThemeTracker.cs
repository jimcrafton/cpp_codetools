using System;
using System.Linq;
using System.Threading;
using Microsoft.VisualStudio.PlatformUI;
using Microsoft.VisualStudio.Shell;

namespace CodeToolsVsix
{
    /// <summary>Tells the native UI whether VS is in a dark theme and what its colors are, so the explorer and editors
    /// follow VS rather than the Windows setting (the two differ whenever VS is set to its own theme). Dark is judged by
    /// the luminance of VS's tool-window background, which holds for the Blue and custom themes as well as Dark and
    /// Light.</summary>
    internal static class ThemeTracker
    {
        private static int _started;
        private static uint[] _last;
        private static int _lastDark = -1;
        private static System.Windows.Forms.Timer _settle;

        /// <summary>Raised on the UI thread, after the new palette is on its way to native, when VS's theme really
        /// changed (not for the repeated notifications one switch produces).</summary>
        public static event Action Changed;

        /// <summary>Pushes the current theme and follows later changes; once per process, from the UI thread. Called
        /// when the host connects, so it is always ahead of the first native window.</summary>
        public static void EnsureStarted()
        {
            if (Interlocked.Exchange(ref _started, 1) != 0)
            {
                return;
            }
            // One theme switch raises ThemeChanged several times while VS updates its resources; act once, when it
            // has been quiet for a moment, and only if the palette is not what native already has.
            _settle = new System.Windows.Forms.Timer { Interval = 200 };
            _settle.Tick += (s, e) =>
            {
                _settle.Stop();
                if (Apply())
                {
                    Changed?.Invoke();
                }
            };
            VSColorTheme.ThemeChanged += _ =>
            {
                _settle.Stop();
                _settle.Start();
            };
            Apply();
        }

        /// <summary>Pushes the palette if it differs from the last one pushed; true when it did.</summary>
        private static bool Apply()
        {
            // One color per newui::UIColorRole, in its order (see NativeEditControl_ThemeChanged): VS's own palette, so
            // the explorer looks like part of VS rather than a recoloring of Windows' light theme.
            uint[] colors =
            {
                Themed(EnvironmentColors.ToolWindowBackgroundColorKey),      // WindowBackground
                Themed(EnvironmentColors.ToolWindowTextColorKey),            // WindowText
                Themed(EnvironmentColors.ToolWindowBackgroundColorKey),      // ControlBackground
                Themed(EnvironmentColors.ToolWindowTextColorKey),            // ControlText
                Themed(EnvironmentColors.ToolWindowBorderColorKey),          // ControlBorder
                Themed(EnvironmentColors.SystemGrayTextColorKey),            // DisabledText
                Themed(EnvironmentColors.SystemHighlightColorKey),           // HighlightBackground
                Themed(EnvironmentColors.SystemHighlightTextColorKey),       // HighlightText
                Themed(EnvironmentColors.ControlLinkTextColorKey),           // LinkText
                Themed(EnvironmentColors.ControlLinkTextHoverColorKey),      // LinkHoverText
            };
            int dark = IsDark() ? 1 : 0;
            if (dark == _lastDark && _last != null && _last.SequenceEqual(colors))
            {
                return false;
            }
            _lastDark = dark;
            _last = colors;
            try
            {
                NativeMethods.NativeEditControl_ThemeChanged(dark, colors, colors.Length);
            }
            catch (Exception ex) when (ex is DllNotFoundException || ex is EntryPointNotFoundException)
            {
                // The native DLL isn't loadable here; there is no native UI to theme.
            }
            return true;
        }

        private static uint Themed(ThemeResourceKey key)
        {
            System.Drawing.Color color = VSColorTheme.GetThemedColor(key);
            return 0xFF000000u | ((uint)color.R << 16) | ((uint)color.G << 8) | color.B;   // opaque; 0 means "not given"
        }

        private static bool IsDark()
        {
            System.Drawing.Color background = VSColorTheme.GetThemedColor(EnvironmentColors.ToolWindowBackgroundColorKey);
            // Rec. 601 luma, 0..255
            double luma = 0.299 * background.R + 0.587 * background.G + 0.114 * background.B;
            return luma < 128;
        }
    }
}
