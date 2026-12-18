// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "FeatureRulesTestState.h"

#include "Editor/EditorFeatures.h"
#include "UObject/Class.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"

namespace UE::EditorFeatureRulesTests
{
	const FEditorFeatureRules& GetFeatureRules()
	{
		const FEditorFeatureRules* Rules = FEditorFeatureRules::GetModuleInstance();
		check(Rules);
		return *Rules;
	}

	bool IsRuleSetApplied(EEditorFeatureRuleSet RuleSet)
	{
		switch (RuleSet)
		{
		case EEditorFeatureRuleSet::ActorAuthoring:
			return !UE::Editor::Features::IsActorAuthoringEnabled();
		case EEditorFeatureRuleSet::BlueprintAuthoring:
			return !UE::Editor::Features::IsBlueprintAuthoringEnabled();
		case EEditorFeatureRuleSet::Presentation:
			return UE::Editor::Features::IsUE6ProfileRequested();
		default:
			return false;
		}
	}

	bool IsRuledAtLaunch(TFunctionRef<bool(const UEditorFeatureRuleSet&)> HasRow)
	{
		for (int32 Set = 0; Set < (int32)EEditorFeatureRuleSet::Num; ++Set)
		{
			const EEditorFeatureRuleSet RuleSet = (EEditorFeatureRuleSet)Set;
			if (IsRuleSetApplied(RuleSet) && HasRow(FEditorFeatureRules::GetRules(RuleSet)))
			{
				return true;
			}
		}
		return false;
	}

	bool HasMenuRule(const TArray<FEditorFeatureMenuRule>& Rules, FName Menu, FName Name)
	{
		return Rules.ContainsByPredicate([Menu, Name](const FEditorFeatureMenuRule& Rule) { return Rule.Menu == Menu && Rule.Name == Name; });
	}

	bool IsMenuEntryRuled(FName Menu, FName Name)
	{
		return IsRuledAtLaunch([Menu, Name](const UEditorFeatureRuleSet& Rules) { return HasMenuRule(Rules.DeniedMenuEntries, Menu, Name); });
	}

	bool IsMenuSectionRuled(FName Menu, FName Name)
	{
		return IsRuledAtLaunch([Menu, Name](const UEditorFeatureRuleSet& Rules) { return HasMenuRule(Rules.HiddenMenuSections, Menu, Name); });
	}

	bool HasEntityPlugins()
	{
		// By path so the tests do not link EntityFramework.
		return FindObject<UClass>(nullptr, TEXT("/Script/Entity.EntityPrefab")) != nullptr;
	}

	const UEditorFeatureRuleSet& GetAllRules()
	{
		static TStrongObjectPtr<UEditorFeatureRuleSet> AllRules;
		if (!AllRules.IsValid())
		{
			AllRules.Reset(NewObject<UEditorFeatureRuleSet>(GetTransientPackage(), NAME_None, RF_Transient));
			for (int32 Set = 0; Set < (int32)EEditorFeatureRuleSet::Num; ++Set)
			{
				AllRules->Append(FEditorFeatureRules::GetRules((EEditorFeatureRuleSet)Set));
			}
		}
		return *AllRules;
	}

	void TestRuled(FAutomationTestBase& Test, const FString& Key, bool bRuled, bool bNow)
	{
		if (bRuled)
		{
			Test.TestFalse(FString::Printf(TEXT("%s (a rule set applied at launch hides it)"), *Key), bNow);
		}
		else
		{
			Test.TestTrue(FString::Printf(TEXT("%s (no rule set applied at launch hides it)"), *Key), bNow);
		}
	}
}
