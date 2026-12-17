// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "ShowFlags.h"
#include "Editor.h"
#include "LevelEditorViewport.h"

namespace FViewportTestHelper
{
	/**
	* Finds all of the available show flags and sets the test command and names.
	*/
	void GetViewportFlagTests(TArray<FString>& OutBeautifiedNames, TArray<FString>& OutTestCommands)
	{
		struct FFlagNameCollector
		{
			bool OnEngineShowFlag(uint32 InIndex, const FString& InName)
			{
				Names.Add(InName);
				return true;
			}

			bool OnCustomShowFlag(uint32 InIndex, const FString& InName)
			{
				return OnEngineShowFlag(InIndex, InName);
			}

			TArray<FString> Names;
		};

		FFlagNameCollector Collector;
		FEngineShowFlags::IterateAllFlags(Collector);

		for (const FString& AvailableFlag : Collector.Names)
		{
			FString GroupName;
			const EShowFlagGroup FlagGroup = FEngineShowFlags::FindShowFlagGroup(*AvailableFlag);

			switch (FlagGroup)
			{
			case SFG_Normal:
				GroupName = TEXT("Normal");
				break;
			case SFG_Advanced:
				GroupName = TEXT("Advanced");
				break;
			case SFG_PostProcess:
				GroupName = TEXT("Post Process");
				break;
			case SFG_CollisionModes:
				GroupName = TEXT("Collision Modes");
				break;
			case SFG_Developer:
				GroupName = TEXT("Developer");
				break;
			case SFG_Visualize:
				GroupName = TEXT("Visualize");
				break;
			case SFG_LightTypes:
				GroupName = TEXT("Light Types");
				break;
			case SFG_LightingComponents:
				GroupName = TEXT("Light Components");
				break;
			case SFG_LightingFeatures:
				GroupName = TEXT("Light Features");
				break;
			case SFG_Lumen:
				GroupName = TEXT("Lumen");
				break;
			case SFG_MegaLights:
				GroupName = TEXT("MegaLights");
				break;
			case SFG_Nanite:
				GroupName = TEXT("Nanite");
				break;
			case SFG_Hidden:
			case SFG_Transient:
				GroupName = TEXT("Hidden");
				break;
			case SFG_Max:
				break;
			case SFG_Custom:
				GroupName = TEXT("Custom");
				break;
			default:
				GroupName = TEXT("Post Process");
				break;
			}

			OutBeautifiedNames.Add(FString::Printf(TEXT("%s.%s"), *GroupName, *AvailableFlag));
			OutTestCommands.Add(AvailableFlag);
		}
	}

	FLevelEditorViewportClient* FindPerspectiveViewportClient()
	{
		for (FLevelEditorViewportClient* ViewportClient : GEditor->GetLevelViewportClients())
		{
			if (!ViewportClient->IsOrtho())
			{
				return ViewportClient;
			}
		}

		return nullptr;
	}

	bool SetFlagAndRestore(FAutomationTestBase& Test, const FString& FlagName, bool bIsEnabled)
	{
		const int32 FlagIndex = FEngineShowFlags::FindIndexByName(*FlagName);
		FLevelEditorViewportClient* ViewportClient = FindPerspectiveViewportClient();

		if (FlagIndex == INDEX_NONE || !ViewportClient)
		{
			Test.AddError(FString::Printf(TEXT("Show flag %s needs a registered flag and a perspective level viewport."), *FlagName));
			return false;
		}

		const bool bWasEnabled = ViewportClient->EngineShowFlags.GetSingleFlag(FlagIndex);
		ViewportClient->EngineShowFlags.SetSingleFlag(FlagIndex, bIsEnabled);
		Test.TestEqual(TEXT("Show flag state after the toggle"), ViewportClient->EngineShowFlags.GetSingleFlag(FlagIndex), bIsEnabled);
		ViewportClient->EngineShowFlags.SetSingleFlag(FlagIndex, bWasEnabled);

		return true;
	}
}

/**
* Unit test for enabling the view ports show flags
*/
IMPLEMENT_COMPLEX_AUTOMATION_TEST( FViewportShowflagsToggleOnTest, "Editor.Viewport.Showflags.Toggle On", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter );

void FViewportShowflagsToggleOnTest::GetTests(TArray<FString>& OutBeautifiedNames, TArray<FString>& OutTestCommands) const
{
	FViewportTestHelper::GetViewportFlagTests(OutBeautifiedNames, OutTestCommands);
}

bool FViewportShowflagsToggleOnTest::RunTest( const FString& Parameters )
{
	return FViewportTestHelper::SetFlagAndRestore(*this, Parameters, true /*bIsEnabled*/);
}

/**
* Unit test for disabling the view ports show flags
*/
IMPLEMENT_COMPLEX_AUTOMATION_TEST(FViewportShowflagsToggleOffTest, "Editor.Viewport.Showflags.Toggle Off", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

void FViewportShowflagsToggleOffTest::GetTests(TArray<FString>& OutBeautifiedNames, TArray<FString>& OutTestCommands) const
{
	FViewportTestHelper::GetViewportFlagTests(OutBeautifiedNames, OutTestCommands);
}

bool FViewportShowflagsToggleOffTest::RunTest(const FString& Parameters)
{
	return FViewportTestHelper::SetFlagAndRestore(*this, Parameters, false /*bIsEnabled*/);
}
