// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Async/Future.h"
#include "Containers/Map.h"
#include "Misc/AutomationTest.h"
#include "Templates/ValueOrError.h"
#include "ToolsetRegistry/Toolset.h"
#include "ToolsetRegistry/ToolsetRegistry.h"
#include "UObject/Class.h"
#include "UObject/UObjectGlobals.h"
#include "EditorFeatureRules.h"
#include "EditorFeatureRulesSettings.h"
#include "FeatureRulesTestState.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::EditorFeatureRulesTests::Toolsets
{
	// Starts with the blocked BlueprintToolset.Create row, so it is hidden if that row is matched as a substring.
	static const TCHAR* const UnblockedTool = TEXT("BlueprintToolsets.BlueprintToolset.CreateNode");

	// The registry only lists a toolset while at least one of its tools is enabled.
	TMap<FString, const UE::ToolsetRegistry::FToolset*> CollectToolsets(const UE::ToolsetRegistry::FToolsetRegistry& Registry)
	{
		TMap<FString, const UE::ToolsetRegistry::FToolset*> Toolsets;
		Registry.ForEachToolset([&Toolsets](const FString& Name, const UE::ToolsetRegistry::FToolset& Toolset)
		{
			Toolsets.Add(Name, &Toolset);
		});
		return Toolsets;
	}

	// The registry gives no way to tell a toolset it does not have from one whose tools are all blocked, and logs an error when asked to run a tool of the former.
	bool IsToolsetClassLoaded(const FString& ToolsetName)
	{
		FString ModuleName;
		FString ClassName;
		return ToolsetName.Split(TEXT("."), &ModuleName, &ClassName)
			&& FindObject<UClass>(nullptr, *FString::Printf(TEXT("/Script/%s.%s"), *ModuleName, *ClassName)) != nullptr;
	}

	bool IsToolRuled(const FString& ToolName)
	{
		return IsRuledAtLaunch([&ToolName](const UEditorFeatureRuleSet& Rules) { return Rules.BlockedToolNames.Contains(ToolName); });
	}
}

BEGIN_DEFINE_SPEC(FFeatureRulesToolsetsSpec, "Editor.FeatureRules.Toolsets", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FFeatureRulesToolsetsSpec)

void FFeatureRulesToolsetsSpec::Define()
{
	using namespace UE::EditorFeatureRulesTests;
	using namespace UE::EditorFeatureRulesTests::Toolsets;

	It(TEXT("blocks the agent tools of the rule sets applied at launch and no other tool"), [this]()
	{
		UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
		if (!TestNotNull(TEXT("Toolset registry"), Registry))
		{
			return;
		}
		const TMap<FString, const UE::ToolsetRegistry::FToolset*> Toolsets = CollectToolsets(*Registry);

		const UEditorFeatureRuleSet& AllRules = GetAllRules();
		TestFalse(TEXT("BlockedToolNames is empty"), AllRules.BlockedToolNames.IsEmpty());

		for (const FString& ToolName : AllRules.BlockedToolNames)
		{
			const TValueOrError<UE::ToolsetRegistry::FToolDescriptor, FString> Descriptor = UE::ToolsetRegistry::FToolDescriptor::FromString(ToolName);
			if (!TestTrue(FString::Printf(TEXT("%s is a Toolset.Tool name"), *ToolName), Descriptor.HasValue()))
			{
				continue;
			}

			const FString& ToolsetName = Descriptor.GetValue().ToolsetName;
			const bool bRuled = IsToolRuled(ToolName);
			const UE::ToolsetRegistry::FToolset* const* Toolset = Toolsets.Find(ToolsetName);
			if (Toolset)
			{
				// A renamed or removed tool leaves a row that blocks nothing.
				TestTrue(FString::Printf(TEXT("%s names a tool of its toolset"), *ToolName), (*Toolset)->ListToolNames().Contains(ToolName));
				TestRuled(*this, FString::Printf(TEXT("%s is enabled"), *ToolName), bRuled, (*Toolset)->IsToolEnabled(ToolName));
			}
			else
			{
				// Its plugin is not enabled in this editor, a host hides it, or every tool of it is blocked.
				AddInfo(FString::Printf(TEXT("%s: toolset not listed, tool name not checked"), *ToolName));
			}

			if (bRuled && (Toolset || IsToolsetClassLoaded(ToolsetName)))
			{
				const TFuture<TValueOrError<FString, FString>> Result = Registry->ExecuteTool(ToolName, TEXT("{}"));
				if (TestTrue(FString::Printf(TEXT("%s is answered at once"), *ToolName), Result.IsReady()))
				{
					TestTrue(FString::Printf(TEXT("%s is refused"), *ToolName), Result.Get().HasError());
				}
			}
		}

		const UE::ToolsetRegistry::FToolset* const* BlueprintToolset = Toolsets.Find(TEXT("BlueprintToolsets.BlueprintToolset"));
		if (BlueprintToolset)
		{
			TestTrue(FString::Printf(TEXT("%s is enabled"), UnblockedTool), (*BlueprintToolset)->IsToolEnabled(UnblockedTool));
		}

		const bool bOwnsEntries = GetFeatureRules().FindOwnedEntries().ContainsByPredicate([](const FString& Entry) { return Entry.StartsWith(TEXT("ToolsetRules")); });
		TestEqual(TEXT("ToolsetRules owns entries"), bOwnsEntries, IsRuledAtLaunch([](const UEditorFeatureRuleSet& Rules) { return !Rules.BlockedToolNames.IsEmpty(); }));
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
