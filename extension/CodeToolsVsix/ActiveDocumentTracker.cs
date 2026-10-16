using System;
using System.Threading.Tasks;
using Microsoft.VisualStudio;
using Microsoft.VisualStudio.Shell;
using Microsoft.VisualStudio.Shell.Interop;

namespace CodeToolsVsix
{
    /// <summary>Tells the native explorer which file is in the active editor tab, so its "This file" analyses
    /// follow the tab. Listens to the shell's document-frame selection element; focus moving to a tool window
    /// leaves that element alone, so the last document stays active.</summary>
    internal sealed class ActiveDocumentTracker : IVsSelectionEvents, IDisposable
    {
        private IVsMonitorSelection _selection;
        private uint _cookie;

        public static async Task<ActiveDocumentTracker> CreateAsync(AsyncPackage package)
        {
            await package.JoinableTaskFactory.SwitchToMainThreadAsync();

            var tracker = new ActiveDocumentTracker
            {
                _selection = await package.GetServiceAsync(typeof(SVsShellMonitorSelection)) as IVsMonitorSelection,
            };
            tracker._selection?.AdviseSelectionEvents(tracker, out tracker._cookie);
            return tracker;   // the first Push() is the caller's, when the UI thread is idle (it loads the native DLL)
        }

        public void Push()
        {
            ThreadHelper.ThrowIfNotOnUIThread();

            string path = string.Empty;
            if (_selection != null
                && ErrorHandler.Succeeded(_selection.GetCurrentElementValue((uint)VSConstants.VSSELELEMID.SEID_DocumentFrame, out object value))
                && value is IVsWindowFrame frame
                && ErrorHandler.Succeeded(frame.GetProperty((int)__VSFPROPID.VSFPROPID_pszMkDocument, out object doc))
                && doc is string name)
            {
                path = name;
            }

            try
            {
                NativeMethods.NativeEditControl_ActiveFileChanged(path);
            }
            catch (Exception ex) when (ex is DllNotFoundException || ex is EntryPointNotFoundException)
            {
                // The native DLL isn't loadable here; the explorer can't open anyway.
            }
        }

        public int OnElementValueChanged(uint elementid, object varValueOld, object varValueNew)
        {
            if (elementid == (uint)VSConstants.VSSELELEMID.SEID_DocumentFrame)
            {
                Push();
            }
            return VSConstants.S_OK;
        }

        public int OnSelectionChanged(IVsHierarchy pHierOld, uint itemidOld, IVsMultiItemSelect pMISOld, ISelectionContainer pSCOld,
            IVsHierarchy pHierNew, uint itemidNew, IVsMultiItemSelect pMISNew, ISelectionContainer pSCNew) => VSConstants.S_OK;

        public int OnCmdUIContextChanged(uint dwCmdUICookie, int fActive) => VSConstants.S_OK;

        public void Dispose()
        {
            ThreadHelper.ThrowIfNotOnUIThread();
            if (_cookie != 0 && _selection != null)
            {
                _selection.UnadviseSelectionEvents(_cookie);
                _cookie = 0;
            }
        }
    }
}
