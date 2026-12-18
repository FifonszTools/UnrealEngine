// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UIVerseClassViewExtension.h"
#include "IVerseCodeModelDebuggerModule.h"
#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"

class FA2UIVerseDebuggerPanelModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		// The surface's provider is looked up when a class is shown: at editor start A2UIVerse registers it once the
		// engine has started, which is after this.
		IVerseCodeModelDebuggerModule::Get().RegisterClassViewExtension(UE::A2UI::MakeVerseLayoutClassViewExtension());
	}

	virtual void ShutdownModule() override
	{
		// The debugger module may already be gone at editor teardown, and its registrations with it: Get() would load it back.
		if (IVerseCodeModelDebuggerModule* VerseCodeModelDebugger = FModuleManager::Get().GetModulePtr<IVerseCodeModelDebuggerModule>("VerseCodeModelDebugger"))
		{
			VerseCodeModelDebugger->UnregisterClassViewExtension(UE::A2UI::GetVerseLayoutClassViewExtensionName());
		}
	}
};

IMPLEMENT_MODULE(FA2UIVerseDebuggerPanelModule, A2UIVerseDebuggerPanel)
