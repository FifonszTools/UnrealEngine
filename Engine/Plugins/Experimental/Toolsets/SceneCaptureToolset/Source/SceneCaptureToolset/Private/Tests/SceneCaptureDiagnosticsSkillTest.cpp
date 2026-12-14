// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "HAL/IConsoleManager.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "ToolsetRegistry/AgentSkill.h"
#include "UObject/Class.h"
#include "UObject/UObjectGlobals.h"

#if WITH_DEV_AUTOMATION_TESTS

// The file checks hold whether or not the Markdown skill provider is enabled; registry discovery is checked only when it is.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneCaptureDiagnosticsSkillTest, "AIAssistant.Toolsets.SceneCaptureToolset.SkillDiscovery",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSceneCaptureDiagnosticsSkillTest::RunTest(const FString& Parameters)
{
	TestNull(TEXT("SceneDiagnostics_NoClassBackedSkill"),
		FindObject<UClass>(nullptr, TEXT("/Script/SceneCaptureToolset.SceneCaptureDiagnosticsSkill")));

	const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("SceneCaptureToolset"));
	if (!TestTrue(TEXT("SceneDiagnostics_PluginFound"), Plugin.IsValid()))
	{
		return false;
	}

	const FString SkillFile = FPaths::Combine(Plugin->GetBaseDir(), TEXT("Skills"), TEXT("scene-capture-diagnostics"), TEXT("SKILL.md"));
	FString Contents;
	if (!TestTrue(TEXT("SceneDiagnostics_BundleExists"), FFileHelper::LoadFileToString(Contents, *SkillFile)))
	{
		return false;
	}

	TestTrue(TEXT("SceneDiagnostics_NamedAfterDirectory"), Contents.Contains(TEXT("\nname: scene-capture-diagnostics")));
	const FString DescriptionPrefix = TEXT("\ndescription: \"");
	const int32 DescriptionStart = Contents.Find(DescriptionPrefix);
	TestTrue(TEXT("SceneDiagnostics_HasDescription"),
		DescriptionStart != INDEX_NONE && Contents.Mid(DescriptionStart + DescriptionPrefix.Len(), 1) != TEXT("\""));
	TestTrue(TEXT("SceneDiagnostics_UsesLiveModeDiscovery"), Contents.Contains(TEXT("ListModes")));
	TestTrue(TEXT("SceneDiagnostics_UsesLiveInterpretation"), Contents.Contains(TEXT("DescribeMode")));

	const IConsoleVariable* ProviderEnabled = IConsoleManager::Get().FindConsoleVariable(TEXT("AgentMarkdownSkills.Enabled"));
	if (ProviderEnabled && ProviderEnabled->GetBool())
	{
		const FString SkillId = TEXT("skill://SceneCaptureToolset/scene-capture-diagnostics");
		const TMap<FString, FString> Summaries = UAgentSkillToolset::ListSkills();
		const FString* Description = Summaries.Find(SkillId);
		if (!TestNotNull(TEXT("SceneDiagnostics_Discoverable"), Description))
		{
			return false;
		}
		TestFalse(TEXT("SceneDiagnostics_ListedDescriptionNotEmpty"), Description->IsEmpty());

		const TMap<FString, FAgentSkillDetails> Skills = UAgentSkillToolset::GetSkills({ SkillId });
		const FAgentSkillDetails* Details = Skills.Find(SkillId);
		if (!TestNotNull(TEXT("SceneDiagnostics_Loadable"), Details))
		{
			return false;
		}
		TestFalse(TEXT("SceneDiagnostics_HasInstructions"), Details->Instructions.IsEmpty());
		TestTrue(TEXT("SceneDiagnostics_ListedUsesLiveModeDiscovery"), Details->Instructions.Contains(TEXT("ListModes")));
		TestTrue(TEXT("SceneDiagnostics_ListedUsesLiveInterpretation"), Details->Instructions.Contains(TEXT("DescribeMode")));
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
