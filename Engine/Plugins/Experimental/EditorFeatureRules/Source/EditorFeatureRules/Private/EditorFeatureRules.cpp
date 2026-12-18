// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EditorFeatureRules.h"

#include "Editor/EditorFeatures.h"
#include "Rules/EditorFeatureRuleAreas.h"
#include "EditorFeatureRulesLog.h"
#include "EditorFeatureRulesSettings.h"
#include "UObject/Package.h"

DEFINE_LOG_CATEGORY(LogEditorFeatureRules);

const FName FEditorFeatureRules::OwnerName(TEXT("EditorFeatureRules"));

void UEditorFeatureRuleSet::Reset()
{
	DeniedAssetClasses.Reset();
	bFilterBlueprintClasses = false;
	ClassPickerBlueprintAllowList.Reset();
	bHideAddScriptButton = false;
	DeniedGlobalTabs.Reset();
	DeniedLevelEditorTabs.Reset();
	DeniedMenuEntries.Reset();
	HiddenMenuSections.Reset();
	DeniedEditorModes.Reset();
	DisabledLevelEditorCommands.Reset();
	DeniedPlacementCategories.Reset();
	PlacementFactoryAllowList.Reset();
	BlockedToolNames.Reset();
}

void UEditorFeatureRuleSet::Append(const UEditorFeatureRuleSet& Other)
{
	DeniedAssetClasses.Append(Other.DeniedAssetClasses);
	bFilterBlueprintClasses |= Other.bFilterBlueprintClasses;
	ClassPickerBlueprintAllowList.Append(Other.ClassPickerBlueprintAllowList);
	bHideAddScriptButton |= Other.bHideAddScriptButton;
	DeniedGlobalTabs.Append(Other.DeniedGlobalTabs);
	DeniedLevelEditorTabs.Append(Other.DeniedLevelEditorTabs);
	DeniedMenuEntries.Append(Other.DeniedMenuEntries);
	HiddenMenuSections.Append(Other.HiddenMenuSections);
	DeniedEditorModes.Append(Other.DeniedEditorModes);
	DisabledLevelEditorCommands.Append(Other.DisabledLevelEditorCommands);
	DeniedPlacementCategories.Append(Other.DeniedPlacementCategories);
	PlacementFactoryAllowList.Append(Other.PlacementFactoryAllowList);
	BlockedToolNames.Append(Other.BlockedToolNames);
}

const TCHAR* LexToString(EEditorFeatureRuleSet RuleSet)
{
	switch (RuleSet)
	{
	case EEditorFeatureRuleSet::ActorAuthoring:
		return TEXT("ActorAuthoring");
	case EEditorFeatureRuleSet::BlueprintAuthoring:
		return TEXT("BlueprintAuthoring");
	case EEditorFeatureRuleSet::Presentation:
		return TEXT("Presentation");
	default:
		return TEXT("Invalid");
	}
}

const UEditorFeatureRuleSet& FEditorFeatureRules::GetRules(EEditorFeatureRuleSet RuleSet)
{
	switch (RuleSet)
	{
	case EEditorFeatureRuleSet::ActorAuthoring:
		return *GetDefault<UActorAuthoringFeatureRules>();
	case EEditorFeatureRuleSet::BlueprintAuthoring:
		return *GetDefault<UBlueprintAuthoringFeatureRules>();
	case EEditorFeatureRuleSet::Presentation:
		return *GetDefault<UUE6PresentationRules>();
	default:
		checkNoEntry();
		return *GetDefault<UEditorFeatureRuleSet>();
	}
}

FEditorFeatureRules::FEditorFeatureRules()
	: MergedRules(NewObject<UEditorFeatureRuleSet>(GetTransientPackage(), NAME_None, RF_Transient))
{
	static_assert((int32)EEditorFeatureRuleSet::Num <= sizeof(FRuleSetMask) * 8);

	using namespace UE::EditorFeatureRules;
	RuleAreas.Add(MakeAssetRules());
	RuleAreas.Add(MakeClassFilterRules());
	RuleAreas.Add(MakeScsRules());
	RuleAreas.Add(MakeTabRules());
	RuleAreas.Add(MakeLevelEditorTabRules());
	RuleAreas.Add(MakeMenuRules());
	RuleAreas.Add(MakePlacementRules());
	RuleAreas.Add(MakeActorCommandRules());
	RuleAreas.Add(MakeToolsetRules());
	AppliedSets.SetNumZeroed(RuleAreas.Num());
}

FEditorFeatureRules::~FEditorFeatureRules() = default;

void FEditorFeatureRules::Update()
{
	SetActiveSets(GetWantedSets());
}

void FEditorFeatureRules::UnapplyAll()
{
	SetActiveSets(0);
}

bool FEditorFeatureRules::IsApplied() const
{
	return ActiveSets != 0;
}

bool FEditorFeatureRules::IsApplied(EEditorFeatureRuleSet RuleSet) const
{
	return (ActiveSets & FRuleSetMask(1u << (uint32)RuleSet)) != 0;
}

TArray<FString> FEditorFeatureRules::FindOwnedEntries() const
{
	TArray<FString> Entries;
	for (const TUniquePtr<IEditorFeatureRuleArea>& Area : RuleAreas)
	{
		TArray<FString> AreaEntries;
		Area->CollectOwnedEntries(AreaEntries);
		for (const FString& Entry : AreaEntries)
		{
			Entries.Add(FString::Printf(TEXT("%s: %s"), Area->GetName(), *Entry));
		}
	}
	return Entries;
}

FEditorFeatureRules::FRuleSetMask FEditorFeatureRules::GetWantedSets() const
{
	FRuleSetMask Mask = 0;
	if (!UE::Editor::Features::IsActorAuthoringEnabled())
	{
		Mask |= FRuleSetMask(1u << (uint32)EEditorFeatureRuleSet::ActorAuthoring);
	}
	if (!UE::Editor::Features::IsBlueprintAuthoringEnabled())
	{
		Mask |= FRuleSetMask(1u << (uint32)EEditorFeatureRuleSet::BlueprintAuthoring);
	}
	if (UE::Editor::Features::IsUE6ProfileRequested())
	{
		Mask |= FRuleSetMask(1u << (uint32)EEditorFeatureRuleSet::Presentation);
	}
	return Mask;
}

// An area is only re-applied when the sets that feed it change: areas only other sets feed are left alone,
// areas they share (assets, tabs, menus) are unapplied and re-applied with the new merged rules.
void FEditorFeatureRules::SetActiveSets(const FRuleSetMask WantedSets)
{
	check(IsInGameThread());

	TArray<FRuleSetMask, TInlineAllocator<16>> NewAppliedSets;
	NewAppliedSets.SetNumZeroed(RuleAreas.Num());
	for (int32 Index = 0; Index < RuleAreas.Num(); ++Index)
	{
		for (int32 Set = 0; Set < (int32)EEditorFeatureRuleSet::Num; ++Set)
		{
			const FRuleSetMask SetMask = FRuleSetMask(1u << Set);
			if ((WantedSets & SetMask) && RuleAreas[Index]->HasRules(GetRules((EEditorFeatureRuleSet)Set)))
			{
				NewAppliedSets[Index] |= SetMask;
			}
		}
	}

	for (int32 Index = RuleAreas.Num() - 1; Index >= 0; --Index)
	{
		if (AppliedSets[Index] && AppliedSets[Index] != NewAppliedSets[Index])
		{
			RuleAreas[Index]->Unapply();
			AppliedSets[Index] = 0;
		}
	}

	for (int32 Index = 0; Index < RuleAreas.Num(); ++Index)
	{
		if (NewAppliedSets[Index] && AppliedSets[Index] != NewAppliedSets[Index])
		{
			MergedRules->Reset();
			for (int32 Set = 0; Set < (int32)EEditorFeatureRuleSet::Num; ++Set)
			{
				if (NewAppliedSets[Index] & FRuleSetMask(1u << Set))
				{
					MergedRules->Append(GetRules((EEditorFeatureRuleSet)Set));
				}
			}
			RuleAreas[Index]->Apply(*MergedRules);
			AppliedSets[Index] = NewAppliedSets[Index];
		}
	}

	if (ActiveSets != WantedSets)
	{
		ActiveSets = WantedSets;
		TArray<FString> Names;
		for (int32 Set = 0; Set < (int32)EEditorFeatureRuleSet::Num; ++Set)
		{
			if (WantedSets & FRuleSetMask(1u << Set))
			{
				Names.Add(LexToString((EEditorFeatureRuleSet)Set));
			}
		}
		UE_LOGF(LogEditorFeatureRules, Display, "EditorFeatureRules: rule sets applied: %ls.", Names.IsEmpty() ? TEXT("none") : *FString::Join(Names, TEXT(", ")));
	}
}
