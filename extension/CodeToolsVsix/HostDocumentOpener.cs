using System;
using System.Runtime.InteropServices;
using System.Threading;
using Microsoft.VisualStudio;
using Microsoft.VisualStudio.Shell;
using Microsoft.VisualStudio.Shell.Interop;
using Microsoft.VisualStudio.TextManager.Interop;

namespace CodeToolsVsix
{
    /// <summary>Mirrors HostLocationOpener.h's HostOpenLocationCallback. path is valid only during the
    /// call; line and column are 1-based and the column counts UTF-16 units.</summary>
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    internal delegate void HostOpenLocationCallback(IntPtr path, UIntPtr pathLength, ulong line, ulong column);

    /// <summary>Mirrors HostLocationOpener.h's HostOpenRangeCallback: the same, and something is to be highlighted -
    /// per mark, the lines line..endLine (1-based, inclusive) or the exact text line:column..endLine:endColumn
    /// (1-based, the end just past the last character).</summary>
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    internal delegate void HostOpenRangeCallback(IntPtr path, UIntPtr pathLength, ulong line, ulong column, ulong endLine, ulong endColumn, ulong mark);

    /// <summary>Answers NativeEditControls.dll's "open this file in an editor, at this line" request -
    /// what the Designer's Open in editor does for a problem in its controller's header. Opens the file
    /// the way VS opens any file (its default editor, an already-open document is just brought to the
    /// front) and moves the caret to the line.
    ///
    /// A fire-and-forget request, like every call from native's edit thread out to the host: the
    /// callback runs on that thread, copies the path and returns at once, and the real work hops to the
    /// UI thread (see HostDocumentEditor for why the edit thread must never wait on VS). There is no
    /// reply - if the file can't be opened VS shows its own error, and native has nothing more to do.</summary>
    internal static class HostDocumentOpener
    {
        // Native keeps this function pointer (HostConnection puts it in the HostServices table), so the
        // delegate must stay alive for good.
        internal static readonly HostOpenLocationCallback OpenLocationCallback = OnOpenLocation;

        // TEMPORARY hang diagnostic: one line per step, appended to a file at once (the Output pane would need the UI
        // thread, which is the one that stalls). %TEMP%\codetools_open.log
        private static void Trace(string text)
        {
            try
            {
                System.IO.File.AppendAllText(System.IO.Path.Combine(System.IO.Path.GetTempPath(), "codetools_open.log"),
                    DateTime.Now.ToString("HH:mm:ss.fff") + " [t" + Thread.CurrentThread.ManagedThreadId + "] " + text + Environment.NewLine);
            }
            catch (Exception)
            {
                // a diagnostic must never be the failure
            }
        }

        internal static readonly HostOpenRangeCallback OpenRangeCallback = OnOpenRange;

        private static void OnOpenLocation(IntPtr path, UIntPtr pathLength, ulong line, ulong column)
        {
            OnOpenRange(path, pathLength, line, column, 0, 0, 0);
        }

        private const ulong MarkLines = 1;   // HostMark::Lines
        private const ulong MarkSpan = 2;    // HostMark::Span

        private static void OnOpenRange(IntPtr path, UIntPtr pathLength, ulong line, ulong column, ulong endLine, ulong endColumn, ulong mark)
        {
            string filePath = Marshal.PtrToStringUni(path, (int)pathLength);  // copy before returning
            int line0 = line > 0 ? (int)line - 1 : 0;       // VS counts from 0
            int column0 = column > 0 ? (int)column - 1 : 0;
            Trace("native asked to open " + filePath + " line " + line + " column " + column + " end " + endLine + ":" + endColumn + " mark " + mark);

            // The highlight, in our editor's own 1-based terms; null for none.
            Highlight highlight = null;
            if (mark == MarkLines && endLine >= line && line > 0)
            {
                highlight = new Highlight { Line = (int)line, EndLine = (int)endLine };
            }
            else if (mark == MarkSpan && endLine >= line && line > 0 && column > 0 && endColumn > 0)
            {
                highlight = new Highlight { Line = (int)line, Column = (int)column, EndLine = (int)endLine, EndColumn = (int)endColumn };
            }

            ThreadHelper.JoinableTaskFactory.RunAsync(async () =>
            {
                await ThreadHelper.JoinableTaskFactory.SwitchToMainThreadAsync();
                OpenAt(filePath, line0, column0, highlight);
            }).Task.FileAndForget("codetools/hostopener");
        }

        /// <summary>What to tint once a file is open: whole lines (Column 0), or the exact text.</summary>
        private sealed class Highlight
        {
            public int Line, Column, EndLine, EndColumn;   // 1-based
        }

        /// <summary>Opens filePath and puts the caret at (line, column), both 0-based, scrolled into view, then
        /// tints `highlight` where the editor can show one.</summary>
        private static void OpenAt(string filePath, int line, int column, Highlight highlight)
        {
            ThreadHelper.ThrowIfNotOnUIThread();

            // Guid.Empty: the file's default view, in whichever editor VS picks for it.
            Trace("UI thread: OpenDocument " + filePath);
            VsShellUtilities.OpenDocument(ServiceProvider.GlobalProvider, filePath, Guid.Empty,
                out _, out _, out IVsWindowFrame frame);
            Trace("UI thread: OpenDocument returned, frame " + (frame == null ? "null" : "ok"));
            if (frame == null)
            {
                return;
            }
            frame.Show();
            Trace("UI thread: frame shown");

            // A text editor has a text view; a document open in one of our own designers does not, and
            // there is no line to go to in it.
            IVsTextView view = VsShellUtilities.GetTextView(frame);
            Trace("UI thread: text view " + (view == null ? "null" : "ok"));
            if (view == null)
            {
                // A document held by one of our own editors has no VS text view, but the editor can go to a line
                // itself (its own Go to line).
                bool ours = frame.GetProperty((int)__VSFPROPID.VSFPROPID_DocView, out object docView) == VSConstants.S_OK
                            && docView is CodeToolsEditorPane;
                Trace("UI thread: document view " + (docView == null ? "none" : docView.GetType().Name) + (ours ? " (ours)" : ""));
                if (ours)
                {
                    bool moved = ((CodeToolsEditorPane)docView).GoTo(line + 1, column + 1);   // ours counts from 1
                    Trace("UI thread: our editor went to " + (line + 1) + ":" + (column + 1) + " -> " + moved);
                    if (highlight != null && highlight.Column > 0)
                    {
                        ((CodeToolsEditorPane)docView).HighlightSpan(highlight.Line, highlight.Column, highlight.EndLine, highlight.EndColumn);
                    }
                    else if (highlight != null)
                    {
                        ((CodeToolsEditorPane)docView).HighlightLines(highlight.Line, highlight.EndLine);
                    }
                }
                return;
            }
            view.SetCaretPos(line, column);
            view.CenterLines(line, 1);
            Trace("UI thread: caret placed at " + line + "," + column);
        }
    }
}
