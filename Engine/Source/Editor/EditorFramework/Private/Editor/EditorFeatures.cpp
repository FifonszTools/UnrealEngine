// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Editor/EditorFeatures.h"

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreGlobals.h"
#include "HAL/IConsoleManager.h"
#include "Interfaces/IPluginManager.h"
#include "Interfaces/IProjectManager.h"
#include "Logging/LogMacros.h"
#include "Misc/Char.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/CString.h"
#include "Misc/DelayedAutoRegister.h"
#include "Misc/Parse.h"
#include "ModuleDescriptor.h"
#include "PluginReferenceDescriptor.h"
#include "ProjectDescriptor.h"

DEFINE_LOG_CATEGORY_STATIC(LogEditorFeatures, Log, All);

namespace UE::Editor::Features::Private
{
	// Both flags are ECVF_ReadOnly. The UE6-only plugins are enabled or disabled when the editor starts, and without
	// them an editor with actor authoring off has nothing to author with; Blueprint authoring follows so that both are
	// startup settings. Nothing listens for a change: code that reads a flag once at startup stays correct.
	// Turning actor authoring off in [ConsoleVariables] without the UE6 profile does not bring the UE6-only plugins back.
	static TAutoConsoleVariable<bool> CVarActorAuthoring(
		TEXT("Editor.Features.ActorAuthoring"),
		true,
		TEXT("Allow creating and restructuring actors and the actor-only authoring modes and tools. Existing actors stay editable. Set at startup: in [ConsoleVariables], or turned off by -ue6."),
		ECVF_ReadOnly);

	static TAutoConsoleVariable<bool> CVarBlueprintAuthoring(
		TEXT("Editor.Features.BlueprintAuthoring"),
		true,
		TEXT("Allow creating Blueprint-based content and the Blueprint tools. Existing Blueprints still open. Set at startup: in [ConsoleVariables], or turned off by -ue6."),
		ECVF_ReadOnly);

	/**
	 * Adds the UE6-only plugins to -DisablePlugins=, which the plugin manager applies before the plugins that are
	 * enabled by default, unless the UE6 profile is requested. It has to run before the plugin manager first
	 * resolves the enabled plugins, which happens in the launch step that follows the one running the IniSystemReady
	 * callbacks.
	 */
	static void DisableUE6OnlyPlugins()
	{
		// Commandlets and -game keep the plugins: a cook has to match the cooked game, where they are always enabled.
		if (!GIsEditor || IsRunningCommandlet() || IsUE6ProfileRequested())
		{
			return;
		}

		// The plugins are enabled by default so that every target builds and cooks them; the editor only keeps them for
		// the UE6 profile, or for a project that asks for them. Read from the editor ini of the engine and the project:
		// the config of the plugins themselves is not loaded this early.
		TArray<FString> UE6OnlyPluginNames;
		GConfig->GetArray(TEXT("EditorFeatures"), TEXT("UE6OnlyPlugins"), UE6OnlyPluginNames, GEditorIni);

		FString CommandLine = FCommandLine::Get();

		// The plugin manager reads only the first -DisablePlugins=, so the names live in the list that is already there.
		static const TCHAR* const DisablePluginsSwitch = TEXT("DisablePlugins=");
		int32 SwitchBeginIndex = CommandLine.Find(DisablePluginsSwitch, ESearchCase::IgnoreCase);
		int32 SwitchEndIndex = SwitchBeginIndex;
		bool bQuoted = false;
		TArray<FString> DisabledPluginNames;
		if (SwitchBeginIndex != INDEX_NONE)
		{
			int32 ValueBeginIndex = SwitchBeginIndex + FCString::Strlen(DisablePluginsSwitch);
			bQuoted = CommandLine.IsValidIndex(ValueBeginIndex) && CommandLine[ValueBeginIndex] == TEXT('"');
			if (bQuoted)
			{
				++ValueBeginIndex;
			}

			int32 ValueEndIndex = ValueBeginIndex;
			while (CommandLine.IsValidIndex(ValueEndIndex)
				&& (bQuoted ? CommandLine[ValueEndIndex] != TEXT('"') : !FChar::IsWhitespace(CommandLine[ValueEndIndex])))
			{
				++ValueEndIndex;
			}

			CommandLine.Mid(ValueBeginIndex, ValueEndIndex - ValueBeginIndex).ParseIntoArray(DisabledPluginNames, TEXT(","));
			SwitchEndIndex = (bQuoted && CommandLine.IsValidIndex(ValueEndIndex)) ? ValueEndIndex + 1 : ValueEndIndex;
			if (SwitchBeginIndex > 0 && CommandLine[SwitchBeginIndex - 1] == TEXT('-'))
			{
				--SwitchBeginIndex;
			}
		}

		TArray<FString> EnabledPluginNames;
		FString EnabledPluginList;
		FParse::Value(*CommandLine, TEXT("EnablePlugins="), EnabledPluginList, false);
		EnabledPluginList.ParseIntoArray(EnabledPluginNames, TEXT(","));

		FString AddedPluginNames;
		const FProjectDescriptor* const Project = IProjectManager::Get().GetCurrentProject();
		for (const FString& PluginName : UE6OnlyPluginNames)
		{
			// The command line wins over the project file, so a plugin that the project lists is left to the project.
			const bool bListedByProject = Project && Project->Plugins.ContainsByPredicate(
				[&PluginName](const FPluginReferenceDescriptor& Reference)
				{
					return Reference.Name == PluginName;
				});
			// -EnablePlugins= wins over -DisablePlugins=.
			if (bListedByProject || EnabledPluginNames.Contains(PluginName) || DisabledPluginNames.Contains(PluginName))
			{
				continue;
			}

			DisabledPluginNames.Add(PluginName);
			if (!AddedPluginNames.IsEmpty())
			{
				AddedPluginNames += TEXT(",");
			}
			AddedPluginNames += PluginName;
		}

		if (AddedPluginNames.IsEmpty())
		{
			return;
		}

		if (IPluginManager::Get().GetLastCompletedLoadingPhase() != ELoadingPhase::None)
		{
			UE_LOGF(LogEditorFeatures, Error, "Plugins were already resolved, the UE6-only plugins stay as the command line had them.");
			return;
		}

		const TCHAR* const Quote = bQuoted ? TEXT("\"") : TEXT("");
		const FString NewSwitch = FString::Printf(TEXT("-DisablePlugins=%s%s%s"), Quote, *FString::Join(DisabledPluginNames, TEXT(",")), Quote);
		if (SwitchBeginIndex != INDEX_NONE)
		{
			CommandLine.RemoveAt(SwitchBeginIndex, SwitchEndIndex - SwitchBeginIndex);
			CommandLine.InsertAt(SwitchBeginIndex, NewSwitch);
		}
		else
		{
			CommandLine += TEXT(" ") + NewSwitch;
		}

		// Not FCommandLine::Append: it leaves the copy of the command line that is logged as it was.
		FCommandLine::Set(*CommandLine);

		UE_LOGF(LogEditorFeatures, Log, "The UE6 profile is not requested: added '%ls' to -DisablePlugins.", *AddedPluginNames);
	}

	static void ApplyCommandLine()
	{
		if (IsUE6ProfileRequested())
		{
			// ECVF_SetByCommandline for the ini request too: [ConsoleVariables] is applied later and must not turn them back on.
			CVarActorAuthoring->Set(false, ECVF_SetByCommandline);
			CVarBlueprintAuthoring->Set(false, ECVF_SetByCommandline);
		}

		DisableUE6OnlyPlugins();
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
		return Private::CVarActorAuthoring.GetValueOnAnyThread();
	}

	bool IsBlueprintAuthoringEnabled()
	{
		return Private::CVarBlueprintAuthoring.GetValueOnAnyThread();
	}

	bool IsUE6ProfileRequested()
	{
		if (FParse::Param(FCommandLine::Get(), TEXT("ue6")))
		{
			return true;
		}

		bool bRequested = false;
		GConfig->GetBool(TEXT("EditorFeatures"), TEXT("bUE6Profile"), bRequested, GEditorIni);
		return bRequested;
	}
}
