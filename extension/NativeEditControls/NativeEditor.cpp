#include "NativeEditor.h"
#include "AutomationHook.h"
#include "Logging.h"
#include "TextEncoding.h"

#include <cpptools/version.h>
#include <newui/version.h>


#include "CppEditor.h"
#include "DesignerEditor.h"
#include "HostLocationOpener.h"
#include "PropertyEditor.h"

// Defined in the reflectgen-generated .cpp (compiled into the `newui`
// target, global namespace) - self-guarding at the source (only actually
// registers once per process, however many places call it - see its own
// comment in reflectgen.py's generate()), so every call site can just
// call it directly.
extern void registerReflectionData();

namespace CodeToolsVsix
{
    // Every real newui example app calls registerReflectionData() once at
    // startup; nothing in this DLL (or testharness.cpp, which also goes
    // through NativeEditManager::instance() before ever constructing a
    // DesignerEditor/Workspace/Toolbox) ever did. Real gap found via
    // CodeToolsVsix::ToolboxRegistry's reflection-driven category scan
    // coming back empty against a never-populated ReflectionRegistry.
    //
    // PropertyEditorRegistry::instance().registerBuiltinEditors() has the
    // exact same gap - only ever called from test code (test_property_
    // editor.cpp), never from here - found while wiring up the real
    // Properties panel (designer-plan.md 6.1 item 5), which would
    // otherwise resolve zero editors for every property. Unlike
    // registerReflectionData(), that one wasn't self-guarding at all
    // (calling it twice would duplicate every entries_ registration) -
    // fixed directly on PropertyEditorRegistry (a builtinsRegistered_
    // instance flag, not a global magic static, since registerBuiltinEditors()
    // is also called on local, non-singleton instances in tests - see its
    // own comment).
    NativeEditManager::NativeEditManager()
    {
        registerReflectionData();

        newui::setDefaultPresentBackend(newui::PresentBackend::Dxgi);
        newui::setDefaultRepaintMode(newui::RepaintMode::Dirty);   // Full to rule Dirty out
        newui::setDefaultVerifyRepaint(false);

        PropertyEditorRegistry::instance().registerBuiltinEditors();
        ComponentEditorRegistry::instance().registerBuiltinEditors();
    }   

	void NativeEditManager::startRunLoop()
	{
		auto& instance = NativeEditManager::instance();
        if (nullptr == instance.runLoop_) {
            auto [runLoopPtr, loopThread] = newui::RunLoop::runThreaded();
            instance.runLoop_ = runLoopPtr;
            instance.runLoopThread_ = std::move(loopThread);
            instance.runLoop_->waitForStart();
        }
	}

    void NativeEditManager::shutdown()
    {
        auto& instance = NativeEditManager::instance();
        if (!instance.runLoopThread_.joinable())
        {
            return;
        }

        instance.runLoop_->quit();
        instance.runLoopThread_.join();
    }

    NativeEditor* NativeEditManager::createEditor(newui::RootView* rootView, DocumentType documentType,
        newui::SubView* contentHost)
    {
        auto& instance = NativeEditManager::instance();

        NativeEditor* result = nullptr;

        std::unique_ptr<NativeEditor> editor;
        switch (documentType)
        {
            case DocumentType::Designer:
                editor = std::make_unique<DesignerEditor>(rootView, contentHost);
                static_cast<DesignerEditor*>(editor.get())->installDialogPrompts();
                break;
            case DocumentType::CppSource:
            default:
                editor = std::make_unique<CppEditor>(rootView, contentHost);
                break;
        }
    

        auto hwnd = editor->windowHandle();

        if (!hwnd)
        {
            return nullptr;
        }

        result = editor.get();

        instance.controlMap_.emplace(hwnd, std::move(editor));
    
    

        return result;
    }

    NativeEditor* NativeEditManager::createEditor(HWND hwndParent, int x, int y, int width, int height, DocumentType documentType)
    {
        auto& instance = NativeEditManager::instance();

        instance.startRunLoop();

        logToDebugOut(L"NativeEditManager::createEditor");

        NativeEditor* result = nullptr;

        result = runOnEditThread([&]() -> NativeEditor* {

            logToDebugOut(L"edit thread: creating editor");

            std::unique_ptr<NativeEditor> editor;
            switch (documentType)
            {
            case DocumentType::Designer:
                editor = std::make_unique<DesignerEditor>(hwndParent, x, y, width, height);
                static_cast<DesignerEditor*>(editor.get())->installDialogPrompts();
                // A problem in the controller's header opens it in the host's own editor, at the line
                // (false when no host is connected: the Designer then reports the position instead).
                static_cast<DesignerEditor*>(editor.get())->setOpenLocationHandler(
                    [](const std::wstring& path, std::size_t line, std::size_t column) {
                        return HostLocationOpener::instance().open(path, line, column);
                    });
                break;
            case DocumentType::CppSource:
            default:
                editor = std::make_unique<CppEditor>(hwndParent, x, y, width, height);
                break;
            }

			auto hwnd = editor->windowHandle();

            if (!hwnd)
            {
                return nullptr;
            }
			auto editorPtr = editor.get();
            if (newui::RootView* root = editor->automationRootView()) {
                AutomationHook::expose(*root);
            }

            instance.controlMap_.emplace(hwnd, std::move(editor));
            return editorPtr;
            });

        return result;
    }

}