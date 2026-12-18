// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Templates/UniquePtr.h"
#include "UObject/Class.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/WeakObjectPtrTemplates.h"

class UEditorFeatureRuleSet;

/**
 * The rules written to one engine seam (a permission list, a customization, ...). One class and one .cpp per area.
 * Game thread only.
 */
class IEditorFeatureRuleArea
{
public:
	virtual ~IEditorFeatureRuleArea() = default;

	/** Name used in logs and in FEditorFeatureRules::FindOwnedEntries. */
	virtual const TCHAR* GetName() const = 0;

	/** True if Rules has rules for this area. */
	virtual bool HasRules(const UEditorFeatureRuleSet& Rules) const = 0;

	/**
	 * Adds entries with FEditorFeatureRules::OwnerName. Rules is the merge of the active rule sets that have rules for this area.
	 * Never called twice without an Unapply in between.
	 */
	virtual void Apply(const UEditorFeatureRuleSet& Rules) = 0;

	/** Removes everything Apply added. */
	virtual void Unapply() = 0;

	/** Appends one line per central list that still holds an OwnerName entry (leak check). */
	virtual void CollectOwnedEntries(TArray<FString>& OutEntries) const = 0;
};

namespace UE::EditorFeatureRules
{
	/** CreateAsset denies. */
	TUniquePtr<IEditorFeatureRuleArea> MakeAssetRules();

	/** Global class viewer filter (Blueprint-generated classes in class pickers). */
	TUniquePtr<IEditorFeatureRuleArea> MakeClassFilterRules();

	/** Actor details SCS customization (Add Script button). */
	TUniquePtr<IEditorFeatureRuleArea> MakeScsRules();

	/** Global tab denies. */
	TUniquePtr<IEditorFeatureRuleArea> MakeTabRules();

	/** Level editor tab denies. */
	TUniquePtr<IEditorFeatureRuleArea> MakeLevelEditorTabRules();

	/** Every DeniedMenuEntries and HiddenMenuSections row. */
	TUniquePtr<IEditorFeatureRuleArea> MakeMenuRules();

	/** Placement category denies, placeable item restriction. */
	TUniquePtr<IEditorFeatureRuleArea> MakePlacementRules();

	/** Editor mode denies, disabled level editor commands. */
	TUniquePtr<IEditorFeatureRuleArea> MakeActorCommandRules();

	/** Agent tools blocked on the toolset registry. */
	TUniquePtr<IEditorFeatureRuleArea> MakeToolsetRules();

	/** Allow-list classes, resolved on first use and cached (the module that owns a class may load after Apply). */
	class FResolvedClassList
	{
	public:
		explicit FResolvedClassList(const TArray<FSoftClassPath>& InPaths)
			: Paths(InPaths)
		{
			Classes.SetNum(Paths.Num());
		}

		bool IsChildOfAny(const UClass* Class)
		{
			for (int32 Index = 0; Class && Index < Paths.Num(); ++Index)
			{
				if (!Classes[Index].IsValid())
				{
					Classes[Index] = Paths[Index].ResolveClass();
				}
				if (const UClass* Allowed = Classes[Index].Get(); Allowed && Class->IsChildOf(Allowed))
				{
					return true;
				}
			}
			return false;
		}

	private:
		TArray<FSoftClassPath> Paths;
		TArray<TWeakObjectPtr<const UClass>> Classes;
	};
}
