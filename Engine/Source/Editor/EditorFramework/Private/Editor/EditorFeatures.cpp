// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Editor/EditorFeatures.h"

#include "Async/Async.h"
#include "Containers/UnrealString.h"
#include "CoreGlobals.h"
#include "HAL/IConsoleManager.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/DelayedAutoRegister.h"
#include "Misc/Parse.h"

namespace UE::Editor::Features::Private
{
	static FSimpleMulticastDelegate& GetChangedDelegate()
	{
		static FSimpleMulticastDelegate Delegate;
		return Delegate;
	}

	static void HandleChanged(IConsoleVariable* /*Variable*/)
	{
		if (IsInGameThread())
		{
			GetChangedDelegate().Broadcast();
		}
		else
		{
			AsyncTask(ENamedThreads::GameThread, []() { GetChangedDelegate().Broadcast(); });
		}
	}

	// None of these are ECVF_ReadOnly: they can change live, and tests flip them in-process with FScopedCVar.
	// Editor.UE6 is combined with the flags when they are asked and never written to them, so turning it off needs no restore.
	static TAutoConsoleVariable<bool> CVarActorAuthoring(
		TEXT("Editor.Features.ActorAuthoring"),
		true,
		TEXT("Allow creating and restructuring actors and the actor-only authoring modes and tools. Existing actors stay editable. Has no effect while Editor.UE6 is on."),
		FConsoleVariableDelegate::CreateStatic(&HandleChanged),
		ECVF_Default);

	static TAutoConsoleVariable<bool> CVarBlueprintAuthoring(
		TEXT("Editor.Features.BlueprintAuthoring"),
		true,
		TEXT("Allow creating Blueprint-based content and the Blueprint tools. Existing Blueprints still open. Has no effect while Editor.UE6 is on."),
		FConsoleVariableDelegate::CreateStatic(&HandleChanged),
		ECVF_Default);

	static TAutoConsoleVariable<bool> CVarEditorUE6(
		TEXT("Editor.UE6"),
		false,
		TEXT("UE6 editor profile: actor and Blueprint authoring are off while it is on, whatever Editor.Features.ActorAuthoring and Editor.Features.BlueprintAuthoring say. Keeps the Verse and Scene Graph workflows. Also set by -ue6."),
		FConsoleVariableDelegate::CreateStatic(&HandleChanged),
		ECVF_Default);

	static void ApplyCommandLine()
	{
		if (FParse::Param(FCommandLine::Get(), TEXT("ue6")))
		{
			CVarEditorUE6->Set(true, ECVF_SetByCommandline);
		}
	}

	// Not called from FEditorFrameworkModule::StartupModule: the module starts from UEditorEngine::InitEditor, after
	// modules that already ask the flags during their own startup. This runs when the library is loaded, before any
	// module that links it starts. No module name is passed, so a host that holds registrations doesn't wait for it.
	static FDelayedAutoRegisterHelper ApplyCommandLineRegistration(EDelayedRegisterRunPhase::IniSystemReady, &ApplyCommandLine);
}

namespace UE::Editor::Features
{
	bool IsActorAuthoringEnabled()
	{
		return Private::CVarActorAuthoring.GetValueOnAnyThread() && !Private::CVarEditorUE6.GetValueOnAnyThread();
	}

	bool IsBlueprintAuthoringEnabled()
	{
		return Private::CVarBlueprintAuthoring.GetValueOnAnyThread() && !Private::CVarEditorUE6.GetValueOnAnyThread();
	}

	FSimpleMulticastDelegate& OnChanged()
	{
		return Private::GetChangedDelegate();
	}

	bool IsUE6ProfileRequested()
	{
		if (FParse::Param(FCommandLine::Get(), TEXT("ue6")))
		{
			return true;
		}

		bool bRequested = false;
		for (const FString* IniName : { &GEngineIni, &GEditorIni })
		{
			GConfig->GetBool(TEXT("ConsoleVariables"), TEXT("Editor.UE6"), bRequested, *IniName);
		}
		return bRequested;
	}
}
