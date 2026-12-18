// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "HAL/Platform.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/StrongObjectPtr.h"

class IEditorFeatureRuleArea;
class UEditorFeatureRuleSet;

/** A group of rules applied together, while its condition holds. */
enum class EEditorFeatureRuleSet : uint8
{
	/** While Editor.Features.ActorAuthoring is off. */
	ActorAuthoring,
	/** While Editor.Features.BlueprintAuthoring is off. */
	BlueprintAuthoring,
	/** In an editor started with the UE6 profile. */
	Presentation,

	Num
};

EDITORFEATURERULES_API const TCHAR* LexToString(EEditorFeatureRuleSet RuleSet);

/**
 * Applies and removes the editor UI rules. The EditorFeatureRules module owns the only instance and calls Update once
 * when it starts. Inert while every feature is on and the UE6 profile was not requested. Game thread only.
 */
class FEditorFeatureRules
{
public:
	/** Owner used for every owner-scoped list entry the rules add. */
	static EDITORFEATURERULES_API const FName OwnerName;

	/** Rule data of one set (its ini section). */
	static EDITORFEATURERULES_API const UEditorFeatureRuleSet& GetRules(EEditorFeatureRuleSet RuleSet);

	/** The instance the EditorFeatureRules module owns. Null in commandlets and while the module is not loaded. */
	static EDITORFEATURERULES_API const FEditorFeatureRules* GetModuleInstance();

	EDITORFEATURERULES_API FEditorFeatureRules();

	/** Does not unapply: at engine exit the modules the rules write to may already be gone. Call UnapplyAll first when they are not. */
	EDITORFEATURERULES_API ~FEditorFeatureRules();

	/** Applies the rule sets whose condition holds and removes the others. Synchronous. */
	EDITORFEATURERULES_API void Update();

	/** Removes everything the rules added. Synchronous. */
	EDITORFEATURERULES_API void UnapplyAll();

	/** True if any rule set is applied. */
	EDITORFEATURERULES_API bool IsApplied() const;

	EDITORFEATURERULES_API bool IsApplied(EEditorFeatureRuleSet RuleSet) const;

	/** One line per central list that still holds an entry for OwnerName. Empty means nothing is registered. */
	EDITORFEATURERULES_API TArray<FString> FindOwnedEntries() const;

private:
	/** One bit per EEditorFeatureRuleSet. */
	using FRuleSetMask = uint8;

	/** The rule sets whose condition currently holds. */
	FRuleSetMask GetWantedSets() const;

	void SetActiveSets(FRuleSetMask WantedSets);

	/** Applied in this order, unapplied in reverse. */
	TArray<TUniquePtr<IEditorFeatureRuleArea>> RuleAreas;

	/** Per rule area, the rule sets whose merged rules it currently holds. */
	TArray<FRuleSetMask> AppliedSets;

	FRuleSetMask ActiveSets = 0;

	/** Scratch object for the merged rules given to an area. */
	TStrongObjectPtr<UEditorFeatureRuleSet> MergedRules;
};
