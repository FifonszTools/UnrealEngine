// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Misc/Build.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Algo/StableSort.h"
#include "Assets/AssetTypes.h"
#include "Entity.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "MetaData/Record/EntityMetaDataAssetPaths.h"
#include "MeshEntityComponent.h"
#include "TransformEntityComponent.h"
#include "UObject/OverridableManager.h"
#include "UObject/PropertyVisitor.h"
#include "UObject/UnrealType.h"
#include "VerseVM/VVMNames.h"

/**
 * The axes, cases and oracle of the entity metadata combination matrix (EntityMetaDataCombinationMatrixTest.cpp).
 *
 * A case is a chain of inheritance levels, a list of edits made at those levels, a children layout and a timing. The names the matrix
 * uses: the base prefab is the truck prefab (MakeTruckPrefab); P is a prefab derived from the base prefab; Q is a prefab made from a root
 * whose only child is an instance of P; I is the instance level, in the map.
 * - chain Flat: the base prefab -> P -> an instance of P placed in the map (the subject entity);
 * - chain Nested: the base prefab -> P -> Q's nested child (the instance of P in Q's template) -> the nested child of an instance of Q
 *   placed in the map (the subject entity);
 * - edits at P, Q or the instance: a value, a struct member, a material slot replaced, a component added, removed or
 *   replaced by another class (under a name of its own, or under the replaced one's name), a child added or removed, the translation,
 *   the template child overridden (a child added under it); at the instance only, the Components array overridden whole
 *   (FOverridableManager::OverrideProperty of the entity's Components, which the override system records as Replace);
 * - the slot replaced four ways: as the details panel picker does it (SlotReplace), by a bare NewObject of the generated material
 *   class (SlotReplaceRaw), by a base material wrapper given its path the way the C++ helpers do, SetAssetPath without recording the
 *   override (SlotReplaceBaseSetPath), and by the base wrapper the picker makes for a material that has no generated class
 *   (SlotReplaceBasePicked);
 * - children inline or saved as external files at the level that edits them; an instance's template child removal can also be made
 *   after the first save, so that only its removal placeholder is saved, not its owner;
 * - with or without a later edit of P, made after every other level exists, after which only P is saved again; in the later edit, P
 *   either edits its mesh or removes it, which leaves the derived levels that modified it with the overrides of a component that is gone,
 *   or replaces its own mesh by one of another class under the same name, which leaves them with the overrides of a component whose class
 *   changed;
 * - a component added at a level under a name its parent only takes later (P adds rotate_self back in its later edit), which loading
 *   renames out of the way;
 * - an inherited template child that a derived level overrides (the derived level adds a child under the template child, ChildOverride),
 *   then removed in a later edit by a level the overriding level inherits from (P, or Q on the nested chain), inline or saved as external
 *   files (a removal placeholder), after which only the removing prefab is saved again: the overriding level's package still holds its
 *   export of the template child, which loading does not create (KEB_InheritedChildNeedsTemplateChild), and neither may the metadata.
 *
 * The oracle (ExpectCombo) derives what loading produces from the override semantics alone, so it pins loading: a change
 * in loading fails the matrix even when the metadata follows it.
 */
namespace UE::EntityMetaData::Tests::CombinationMatrix
{

enum class EComboChain : uint8 { Flat, Nested };
enum class EComboLevel : uint8 { Prefab = 1, NestingPrefab = 2, Instance = 3 };
enum class EComboEdit : uint8 { Value, StructMember, SlotReplace, SlotReplaceRaw, SlotReplaceBaseSetPath, SlotReplaceBasePicked, ComponentAdd, ComponentRemove, ComponentReplace, ComponentReplaceSameName, ComponentAddNameTakenLater, ChildAdd, ChildRemove, Transform, ChildOverride, ComponentsOverriddenWhole };

/**
 * Every edit kind but ChildOverride and ComponentsOverriddenWhole, one single-edit group each; ChildOverride is the LateRemoveChild group's
 * (MakeLateRemoveChildCases), ComponentsOverriddenWhole the LateRemoveMesh group's (MakeLateRemoveMeshCases).
 */
inline const EComboEdit AllComboEdits[] = { EComboEdit::Value, EComboEdit::StructMember, EComboEdit::SlotReplace, EComboEdit::SlotReplaceRaw, EComboEdit::SlotReplaceBaseSetPath, EComboEdit::SlotReplaceBasePicked, EComboEdit::ComponentAdd, EComboEdit::ComponentRemove, EComboEdit::ComponentReplace, EComboEdit::ComponentReplaceSameName, EComboEdit::ComponentAddNameTakenLater, EComboEdit::ChildAdd, EComboEdit::ChildRemove, EComboEdit::Transform };

/**
 * The edit kinds of the pairwise groups: the base wrapper replacements only differ from the others by the wrapper they put in the slot, and
 * the replacement under the same name from ComponentReplace by the name, so they have single-edit groups and smoke cases only; so has the
 * add under a name P takes later, which needs P's later edit and a P without its mesh.
 */
inline const EComboEdit PairComboEdits[] = { EComboEdit::Value, EComboEdit::StructMember, EComboEdit::SlotReplace, EComboEdit::SlotReplaceRaw, EComboEdit::ComponentAdd, EComboEdit::ComponentRemove, EComboEdit::ComponentReplace, EComboEdit::ChildAdd, EComboEdit::ChildRemove, EComboEdit::Transform };

inline const TCHAR* ComboEditName(EComboEdit InEdit)
{
	switch (InEdit)
	{
	case EComboEdit::Value: return TEXT("Value");
	case EComboEdit::StructMember: return TEXT("StructMember");
	case EComboEdit::SlotReplace: return TEXT("SlotReplace");
	case EComboEdit::SlotReplaceRaw: return TEXT("SlotReplaceRaw");
	case EComboEdit::SlotReplaceBaseSetPath: return TEXT("SlotReplaceBaseSetPath");
	case EComboEdit::SlotReplaceBasePicked: return TEXT("SlotReplaceBasePicked");
	case EComboEdit::ComponentAdd: return TEXT("ComponentAdd");
	case EComboEdit::ComponentRemove: return TEXT("ComponentRemove");
	case EComboEdit::ComponentReplace: return TEXT("ComponentReplace");
	case EComboEdit::ComponentReplaceSameName: return TEXT("ComponentReplaceSameName");
	case EComboEdit::ComponentAddNameTakenLater: return TEXT("ComponentAddNameTakenLater");
	case EComboEdit::ChildAdd: return TEXT("ChildAdd");
	case EComboEdit::ChildRemove: return TEXT("ChildRemove");
	case EComboEdit::Transform: return TEXT("Transform");
	case EComboEdit::ChildOverride: return TEXT("ChildOverride");
	case EComboEdit::ComponentsOverriddenWhole: return TEXT("ComponentsOverriddenWhole");
	}
	return TEXT("?");
}

inline const TCHAR* ComboLevelName(EComboLevel InLevel)
{
	return InLevel == EComboLevel::Prefab ? TEXT("P") : InLevel == EComboLevel::NestingPrefab ? TEXT("Q") : TEXT("I");
}

inline bool IsChildEdit(EComboEdit InEdit)
{
	return InEdit == EComboEdit::ChildAdd || InEdit == EComboEdit::ChildRemove || InEdit == EComboEdit::ChildOverride;
}

/** The child a ChildOverride edit adds under the inherited template child. */
inline const TCHAR* ComboOverrideGrandChildName()
{
	return TEXT("OverrideGrandChild");
}

/**
 * Whether a slot replacement puts a wrapper of the generated material class (which has the Roughness parameter) in the slot; the base wrappers have
 * no parameters.
 */
inline bool IsSlotReplaceWithParameters(EComboEdit InEdit)
{
	return InEdit == EComboEdit::SlotReplace || InEdit == EComboEdit::SlotReplaceRaw;
}

struct FComboEditAt
{
	EComboLevel Level = EComboLevel::Instance;
	EComboEdit Edit = EComboEdit::Value;
};

struct FComboCase
{
	EComboChain Chain = EComboChain::Flat;

	/** Applied level by level (P, Q, instance), in list order within a level. */
	TArray<FComboEditAt> Edits;

	/** The entities with a child edit save their children as external files. */
	bool bExternal = false;

	/** P is edited again after the instance exists, and only P is saved again. */
	bool bLate = false;

	/** With bLate: P's later edit removes P's mesh (when it still has the template's) instead of editing it. */
	bool bLateRemoveMesh = false;

	/**
	 * With bLate: P's later edit replaces P's own mesh (one P added, of another class than the template's) by one of the template's mesh
	 * class under the same name, so that the derived levels that modified it hold overrides of a component whose class changed.
	 */
	bool bLateReclassMesh = false;

	/**
	 * With bLate and a component added under a name P takes later: the level adds its mesh under a name no prefab has
	 * (ComboTakenLaterName), and P takes it later with a mesh of the other mesh class (P has no mesh then), so that the level's component
	 * and P's share recorded properties (the mesh's). Not rotate_self's name: P's compile would instance the base prefab's rotate_self
	 * again under it, undoing P's mesh.
	 */
	bool bLateNameTakenByMesh = false;

	/**
	 * With bLateNameTakenByMesh: P's later mesh goes under another name than the level's (ComboLaterMeshName), so that the two meshes are
	 * duplicates of one key type under two names (KEB_OneComponentPerKeyTypeAfterLoad) instead of a name conflict.
	 */
	bool bLateMeshOtherName = false;

	/**
	 * The instance level's template child removal (externalized) is made after the first save, and only the dirty packages are saved
	 * again: the removal placeholder is then the only saved trace of the removal, the owner's package keeps its first save.
	 */
	bool bPostSave = false;

	/**
	 * A later edit of LateRemoveChildAt (P, with bLate; or Q on the nested chain, without bLate) removes the inherited template child after
	 * every other level exists, and only that prefab is saved again: a level derived from that prefab that overrode the child (ChildOverride)
	 * keeps its export of the child.
	 */
	bool bLateRemoveChild = false;
	EComboLevel LateRemoveChildAt = EComboLevel::Prefab;

	/** With bLateRemoveChild: the removing prefab saves its children as external files first, so that the removal is a removal placeholder. */
	bool bLateRemoveChildExternal = false;

	bool HasEdit(EComboEdit InEdit) const
	{
		return Edits.ContainsByPredicate([InEdit](const FComboEditAt& EditAt) { return EditAt.Edit == InEdit; });
	}

	bool HasEditAt(EComboLevel InLevel) const
	{
		return Edits.ContainsByPredicate([InLevel](const FComboEditAt& EditAt) { return EditAt.Level == InLevel; });
	}

	/** The edits in application order: by level, list order within a level. */
	TArray<FComboEditAt> Ordered() const
	{
		TArray<FComboEditAt> Result = Edits;
		Algo::StableSortBy(Result, [](const FComboEditAt& EditAt) { return static_cast<int32>(EditAt.Level); });
		return Result;
	}

	FString Name() const
	{
		FString Text = Chain == EComboChain::Flat ? TEXT("Flat") : TEXT("Nest");
		for (const FComboEditAt& EditAt : Edits)
		{
			Text += FString::Printf(TEXT("_%s_%s"), ComboLevelName(EditAt.Level), ComboEditName(EditAt.Edit));
		}
		// One append per flag, not one expression: the code fixup check (UnrealCodeFixup) throws on an empty string literal after the tenth of a line
		if (bExternal)
		{
			Text += TEXT("_Ext");
		}
		if (bPostSave)
		{
			Text += TEXT("_PostSave");
		}
		if (bLate)
		{
			Text += TEXT("_Late");
		}
		if (bLateRemoveMesh)
		{
			Text += TEXT("RemoveMesh");
		}
		if (bLateReclassMesh)
		{
			Text += TEXT("ReclassMesh");
		}
		if (bLateNameTakenByMesh)
		{
			Text += TEXT("ByMesh");
		}
		if (bLateMeshOtherName)
		{
			Text += TEXT("OtherName");
		}
		if (bLateRemoveChild)
		{
			Text += FString::Printf(TEXT("_LateRemoveChildAt%s%s"), ComboLevelName(LateRemoveChildAt), bLateRemoveChildExternal ? TEXT("Ext") : TEXT(""));
		}
		return Text;
	}
};

/** The instance-level template child removals made after the first save (externalized), on both chains, with and without P's later edit. */
inline TArray<FComboCase> MakePostSaveCases()
{
	TArray<FComboCase> Cases;
	for (EComboChain Chain : { EComboChain::Flat, EComboChain::Nested })
	{
		for (bool bLate : { false, true })
		{
			FComboCase& Case = Cases.AddDefaulted_GetRef();
			Case.Chain = Chain;
			Case.Edits.Add({ EComboLevel::Instance, EComboEdit::ChildRemove });
			Case.bExternal = true;
			Case.bPostSave = true;
			Case.bLate = bLate;
		}
	}
	return Cases;
}

/**
 * P's later edit removing its mesh, under each mesh edit of a level derived from it (and under none), on both chains: a level that modified the
 * mesh keeps overrides of a component that no longer exists, which loading drops; one that replaced it keeps its own; an instance whose
 * Components array is overridden whole keeps the mesh, which loading creates from the array.
 */
inline TArray<FComboCase> MakeLateRemoveMeshCases()
{
	TArray<FComboCase> Cases;
	for (EComboChain Chain : { EComboChain::Flat, EComboChain::Nested })
	{
		FComboCase& Case = Cases.AddDefaulted_GetRef();
		Case.Chain = Chain;
		Case.bLate = true;
		Case.bLateRemoveMesh = true;
	}
	const TPair<EComboChain, EComboLevel> Lower[] = { { EComboChain::Flat, EComboLevel::Instance }, { EComboChain::Nested, EComboLevel::NestingPrefab }, { EComboChain::Nested, EComboLevel::Instance } };
	for (const TPair<EComboChain, EComboLevel>& At : Lower)
	{
		for (EComboEdit Edit : { EComboEdit::Value, EComboEdit::StructMember, EComboEdit::SlotReplace, EComboEdit::ComponentRemove, EComboEdit::ComponentReplace, EComboEdit::ComponentReplaceSameName, EComboEdit::Transform })
		{
			FComboCase& Case = Cases.AddDefaulted_GetRef();
			Case.Chain = At.Key;
			Case.Edits.Add({ At.Value, Edit });
			Case.bLate = true;
			Case.bLateRemoveMesh = true;
		}
	}
	// An instance whose Components array is overridden whole: loading creates every element of the array, the mesh P removes later included
	for (EComboChain Chain : { EComboChain::Flat, EComboChain::Nested })
	{
		FComboCase& Case = Cases.AddDefaulted_GetRef();
		Case.Chain = Chain;
		Case.Edits.Add({ EComboLevel::Instance, EComboEdit::ComponentsOverriddenWhole });
		Case.bLate = true;
		Case.bLateRemoveMesh = true;
	}
	return Cases;
}

/**
 * P's later edit changing the class of its own mesh (P replaced the template's mesh first), under a mesh value set at a derived level (and
 * under none), on both chains: a level that modified the mesh holds overrides of a component whose class changed since it was saved.
 */
inline TArray<FComboCase> MakeLateReclassMeshCases()
{
	TArray<FComboCase> Cases;
	const TPair<EComboChain, TArray<FComboEditAt>> Edits[] = {
		{ EComboChain::Flat, { { EComboLevel::Prefab, EComboEdit::ComponentReplace } } },
		{ EComboChain::Flat, { { EComboLevel::Prefab, EComboEdit::ComponentReplace }, { EComboLevel::Instance, EComboEdit::Value } } },
		{ EComboChain::Flat, { { EComboLevel::Prefab, EComboEdit::ComponentReplace }, { EComboLevel::Instance, EComboEdit::Transform } } },
		{ EComboChain::Nested, { { EComboLevel::Prefab, EComboEdit::ComponentReplace }, { EComboLevel::NestingPrefab, EComboEdit::Value } } },
		{ EComboChain::Nested, { { EComboLevel::Prefab, EComboEdit::ComponentReplace }, { EComboLevel::Instance, EComboEdit::Value } } },
	};
	for (const TPair<EComboChain, TArray<FComboEditAt>>& Edit : Edits)
	{
		FComboCase& Case = Cases.AddDefaulted_GetRef();
		Case.Chain = Edit.Key;
		Case.Edits = Edit.Value;
		Case.bLate = true;
		Case.bLateReclassMesh = true;
	}
	return Cases;
}

/**
 * A level that an overriding level inherits from removes the inherited template child in a later edit: every level that can override the
 * template child (the flat instance, Q, the nested instance), with every level it inherits from that can remove the child later (P; Q too for
 * the nested instance), each overriding layout (inline, or the overriding level's children saved as external files, which gives the
 * template child a package of its own) with each removing layout (inline, or a removal placeholder). With the overrides alone (no later
 * removal) as controls, and the later removals with no override. The base prefab (the truck prefab) is not edited by the matrix.
 */
inline TArray<FComboCase> MakeLateRemoveChildCases()
{
	struct FOverrideAndRemoval
	{
		EComboChain Chain;
		EComboLevel Overrides;
		EComboLevel Removes;
	};
	const FOverrideAndRemoval Combinations[] = { { EComboChain::Flat, EComboLevel::Instance, EComboLevel::Prefab }, { EComboChain::Nested, EComboLevel::NestingPrefab, EComboLevel::Prefab }, { EComboChain::Nested, EComboLevel::Instance, EComboLevel::Prefab }, { EComboChain::Nested, EComboLevel::Instance, EComboLevel::NestingPrefab } };
	TArray<FComboCase> Cases;
	for (const FOverrideAndRemoval& Combination : Combinations)
	{
		for (bool bOverrideExternal : { false, true })
		{
			FComboCase Control;
			Control.Chain = Combination.Chain;
			Control.Edits.Add({ Combination.Overrides, EComboEdit::ChildOverride });
			Control.bExternal = bOverrideExternal;
			if (Combination.Removes == EComboLevel::Prefab)
			{
				Cases.Add(Control);
			}
			for (bool bRemovalExternal : { false, true })
			{
				FComboCase& Case = Cases.Add_GetRef(Control);
				Case.bLate = Combination.Removes == EComboLevel::Prefab;
				Case.bLateRemoveChild = true;
				Case.LateRemoveChildAt = Combination.Removes;
				Case.bLateRemoveChildExternal = bRemovalExternal;
			}
		}
	}
	const TPair<EComboChain, EComboLevel> RemovalsAlone[] = { { EComboChain::Flat, EComboLevel::Prefab }, { EComboChain::Nested, EComboLevel::NestingPrefab } };
	for (const TPair<EComboChain, EComboLevel>& Removal : RemovalsAlone)
	{
		FComboCase& Case = Cases.AddDefaulted_GetRef();
		Case.Chain = Removal.Key;
		Case.bLate = Removal.Value == EComboLevel::Prefab;
		Case.bLateRemoveChild = true;
		Case.LateRemoveChildAt = Removal.Value;
	}
	return Cases;
}

/** The name a level adds its mesh under when P takes that name later with a mesh (FComboCase::bLateNameTakenByMesh). */
inline FName ComboTakenLaterName()
{
	return FName(TEXT("ComboTakenLater"));
}

/** The name P's later mesh goes under when it is not the level's (FComboCase::bLateMeshOtherName). */
inline FName ComboLaterMeshName()
{
	return FName(TEXT("ComboLaterMesh"));
}

/**
 * A component added under a name P takes later, at the instance (both chains) and at Q, P taking it with a mesh of the other mesh class:
 * the two components share the mesh's recorded properties. And the same with P's later mesh under another name: two meshes of one key
 * type under two names.
 */
inline TArray<FComboCase> MakeLateNameTakenByMeshCases()
{
	TArray<FComboCase> Cases;
	const TPair<EComboChain, EComboLevel> Lower[] = { { EComboChain::Flat, EComboLevel::Instance }, { EComboChain::Nested, EComboLevel::NestingPrefab }, { EComboChain::Nested, EComboLevel::Instance } };
	for (bool bOtherName : { false, true })
	{
		for (const TPair<EComboChain, EComboLevel>& At : Lower)
		{
			FComboCase& Case = Cases.AddDefaulted_GetRef();
			Case.Chain = At.Key;
			Case.Edits.Add({ At.Value, EComboEdit::ComponentAddNameTakenLater });
			Case.bLate = true;
			Case.bLateNameTakenByMesh = true;
			Case.bLateMeshOtherName = bOtherName;
		}
	}
	return Cases;
}

/**
 * Every case of one edit kind: (chain, level) pairs x layout (child edits) x timing. A component add needs a level derived from P (P removes it
 * first). The child removal group also has the removals made after the first save (MakePostSaveCases), the group of a component added under
 * a name P takes later the cases where P takes it with a mesh (MakeLateNameTakenByMeshCases).
 */
inline TArray<FComboCase> MakeComboCases(EComboEdit InEdit)
{
	TArray<FComboCase> Cases;
	const TPair<EComboChain, EComboLevel> Pairs[] = { { EComboChain::Flat, EComboLevel::Prefab }, { EComboChain::Flat, EComboLevel::Instance }, { EComboChain::Nested, EComboLevel::Prefab }, { EComboChain::Nested, EComboLevel::NestingPrefab }, { EComboChain::Nested, EComboLevel::Instance } };
	for (const TPair<EComboChain, EComboLevel>& Pair : Pairs)
	{
		if ((InEdit == EComboEdit::ComponentAdd || InEdit == EComboEdit::ComponentAddNameTakenLater) && Pair.Value == EComboLevel::Prefab)
		{
			continue;
		}
		for (bool bExternal : { false, true })
		{
			if (bExternal && !IsChildEdit(InEdit))
			{
				continue;
			}
			for (bool bLate : { false, true })
			{
				FComboCase& Case = Cases.AddDefaulted_GetRef();
				Case.Chain = Pair.Key;
				Case.Edits.Add({ Pair.Value, InEdit });
				Case.bExternal = bExternal;
				Case.bLate = bLate;
			}
		}
	}
	if (InEdit == EComboEdit::ChildRemove)
	{
		Cases.Append(MakePostSaveCases());
	}
	if (InEdit == EComboEdit::ComponentAddNameTakenLater)
	{
		Cases.Append(MakeLateNameTakenByMeshCases());
	}
	return Cases;
}

/**
 * Whether a list of edits can be applied in order: each edit needs what it edits (a mesh of the template's class for its Tan slot, a mesh for
 * its sort priority, the template child for its removal, no rotate_self for its add; P removes rotate_self first when a level adds it).
 */
inline bool CanApplyCombo(const FComboCase& InCase)
{
	enum class EMesh : uint8 { None, Template, Other };
	// A level adding a component under the name P takes later needs P without its rotate_self and its mesh (P removes both first)
	const bool bNameTakenLater = InCase.HasEdit(EComboEdit::ComponentAddNameTakenLater);
	EMesh Mesh = bNameTakenLater ? EMesh::None : EMesh::Template;
	bool bTanReplaced = false;
	bool bRotateSelf = !InCase.HasEdit(EComboEdit::ComponentAdd) && !bNameTakenLater;
	bool bTemplateChild = true;
	if (bNameTakenLater && (InCase.Edits.Num() != 1 || InCase.HasEdit(EComboEdit::ComponentAdd)))
	{
		return false;
	}
	if (InCase.bLateReclassMesh && (!InCase.bLate || InCase.bLateRemoveMesh))
	{
		return false;
	}
	if (InCase.bLateNameTakenByMesh && (!InCase.bLate || !bNameTakenLater || InCase.bLateRemoveMesh || InCase.bLateReclassMesh))
	{
		return false;
	}
	if (InCase.bLateMeshOtherName && !InCase.bLateNameTakenByMesh)
	{
		return false;
	}
	if (InCase.bLateRemoveChild)
	{
		// P removes in its later edit, Q in one of its own on the nested chain (P's later edit is then not made); every other edit is an
		// override of the template child at a level derived from the removing one
		const bool bAtP = InCase.LateRemoveChildAt == EComboLevel::Prefab;
		const bool bAtQ = InCase.LateRemoveChildAt == EComboLevel::NestingPrefab && InCase.Chain == EComboChain::Nested;
		if ((!bAtP && !bAtQ) || InCase.bLate != bAtP || InCase.bLateRemoveMesh || InCase.bLateReclassMesh || InCase.bLateNameTakenByMesh || InCase.bPostSave)
		{
			return false;
		}
		for (const FComboEditAt& EditAt : InCase.Edits)
		{
			if (EditAt.Edit != EComboEdit::ChildOverride || static_cast<int32>(EditAt.Level) <= static_cast<int32>(InCase.LateRemoveChildAt))
			{
				return false;
			}
		}
	}
	else if (InCase.bLateRemoveChildExternal)
	{
		return false;
	}
	for (const FComboEditAt& EditAt : InCase.Ordered())
	{
		if (EditAt.Level == EComboLevel::NestingPrefab && InCase.Chain != EComboChain::Nested)
		{
			return false;
		}
		switch (EditAt.Edit)
		{
		case EComboEdit::Value:
			if (Mesh == EMesh::None)
			{
				return false;
			}
			break;
		case EComboEdit::StructMember:
			if (Mesh != EMesh::Template || bTanReplaced)
			{
				return false;
			}
			break;
		case EComboEdit::SlotReplace:
		case EComboEdit::SlotReplaceRaw:
		case EComboEdit::SlotReplaceBaseSetPath:
		case EComboEdit::SlotReplaceBasePicked:
			if (Mesh != EMesh::Template)
			{
				return false;
			}
			bTanReplaced = true;
			break;
		case EComboEdit::ComponentAdd:
			if (bRotateSelf || EditAt.Level == EComboLevel::Prefab)
			{
				return false;
			}
			bRotateSelf = true;
			break;
		case EComboEdit::ComponentRemove:
			if (Mesh == EMesh::None)
			{
				return false;
			}
			Mesh = EMesh::None;
			break;
		case EComboEdit::ComponentReplace:
		case EComboEdit::ComponentReplaceSameName:
			if (Mesh != EMesh::Template)
			{
				return false;
			}
			Mesh = EMesh::Other;
			break;
		case EComboEdit::ComponentAddNameTakenLater:
			if (EditAt.Level == EComboLevel::Prefab || Mesh != EMesh::None)
			{
				return false;
			}
			// The level's own mesh, of the template's mesh class
			Mesh = EMesh::Template;
			break;
		case EComboEdit::ChildAdd:
		case EComboEdit::Transform:
			break;
		case EComboEdit::ChildRemove:
			if (!bTemplateChild)
			{
				return false;
			}
			bTemplateChild = false;
			break;
		case EComboEdit::ChildOverride:
			if (!bTemplateChild)
			{
				return false;
			}
			break;
		case EComboEdit::ComponentsOverriddenWhole:
			// The prefab levels' compile builds their components again from their archetype: an instance's edit only
			if (EditAt.Level != EComboLevel::Instance)
			{
				return false;
			}
			break;
		}
	}
	return true;
}

/**
 * Pairwise cases for two edit levels InX <= InY: every ordered pair (A at InX, B at InY) that can be applied (A != B at one level), with and without
 * P's later edit. Pairs involving Q use the nested chain; the others alternate between the flat and the nested chain.
 */
inline TArray<FComboCase> MakePairCases(EComboLevel InX, EComboLevel InY)
{
	TArray<FComboCase> Cases;
	int32 Parity = 0;
	for (EComboEdit A : PairComboEdits)
	{
		for (EComboEdit B : PairComboEdits)
		{
			if (InX == InY && A == B)
			{
				continue;
			}
			FComboCase Case;
			Case.Chain = InX == EComboLevel::NestingPrefab || InY == EComboLevel::NestingPrefab || (Parity % 2) == 1 ? EComboChain::Nested : EComboChain::Flat;
			Case.Edits = { { InX, A }, { InY, B } };
			if (!CanApplyCombo(Case))
			{
				continue;
			}
			++Parity;
			for (bool bLate : { false, true })
			{
				Case.bLate = bLate;
				Cases.Add(Case);
			}
		}
	}
	return Cases;
}

/**
 * The iterating tier: 139 cases covering every edit kind, every level, both chains, both layouts, both timings, same-field winners at every
 * level pair, a class change under a later override, the four ways of replacing a slot, the removals only a placeholder records, a component
 * replaced under its name, a Components array overridden whole, the overrides of a mesh P removes later or whose class P changes later, a
 * component added under a name P takes later (with its rotate_self, or with a mesh sharing the component's properties), and an overridden
 * template child that a level the overriding level inherits from removes later.
 */
inline TArray<FComboCase> MakeSmokeCases()
{
	using enum EComboChain;
	using enum EComboLevel;
	using enum EComboEdit;

	TArray<FComboCase> Cases;
	auto Add = [&Cases](EComboChain Chain, TArray<FComboEditAt> Edits, bool bExternal, bool bLate)
	{
		FComboCase& Case = Cases.AddDefaulted_GetRef();
		Case.Chain = Chain;
		Case.Edits = MoveTemp(Edits);
		Case.bExternal = bExternal;
		Case.bLate = bLate;
	};

	const EComboEdit ValueKinds[] = { Value, StructMember, SlotReplace, SlotReplaceRaw, SlotReplaceBaseSetPath, SlotReplaceBasePicked, ComponentRemove, ComponentReplace, ComponentReplaceSameName, Transform };
	const TPair<EComboChain, EComboLevel> Lower[] = { { Flat, Instance }, { Nested, NestingPrefab } };

	// Every single-edit kind at Flat-I and Nest-Q, both timings
	for (const TPair<EComboChain, EComboLevel>& At : Lower)
	{
		for (bool bLate : { false, true })
		{
			for (EComboEdit Edit : ValueKinds)
			{
				Add(At.Key, { { At.Value, Edit } }, false, bLate);
			}
			Add(At.Key, { { At.Value, ComponentAdd } }, false, bLate);
			for (EComboEdit Edit : { ChildAdd, ChildRemove })
			{
				for (bool bExternal : { false, true })
				{
					Add(At.Key, { { At.Value, Edit } }, bExternal, bLate);
				}
			}
		}
	}

	// Every single-edit kind at Flat-P with the late edit
	for (EComboEdit Edit : ValueKinds)
	{
		Add(Flat, { { Prefab, Edit } }, false, true);
	}
	for (EComboEdit Edit : { ChildAdd, ChildRemove })
	{
		for (bool bExternal : { false, true })
		{
			Add(Flat, { { Prefab, Edit } }, bExternal, true);
		}
	}

	// Nest-P and Nest-I with the late edit
	for (EComboLevel Level : { Prefab, Instance })
	{
		Add(Nested, { { Level, Value } }, false, true);
		Add(Nested, { { Level, SlotReplace } }, false, true);
		Add(Nested, { { Level, SlotReplaceRaw } }, false, true);
		Add(Nested, { { Level, ChildRemove } }, true, true);
	}

	// The removals only a placeholder records
	Cases.Append(MakePostSaveCases());

	// P's later edit removing its mesh: under nothing, a value at the instance, a slot replaced at the instance, a value at Q, a component
	// replaced at the instance, a component replaced under the same name at the nested instance, and the instance's Components array
	// overridden whole
	auto AddLateRemoveMesh = [&Cases](EComboChain Chain, TArray<FComboEditAt> Edits)
	{
		FComboCase& Case = Cases.AddDefaulted_GetRef();
		Case.Chain = Chain;
		Case.Edits = MoveTemp(Edits);
		Case.bLate = true;
		Case.bLateRemoveMesh = true;
	};
	AddLateRemoveMesh(Flat, {});
	AddLateRemoveMesh(Flat, { { Instance, Value } });
	AddLateRemoveMesh(Flat, { { Instance, SlotReplace } });
	AddLateRemoveMesh(Nested, { { NestingPrefab, Value } });
	AddLateRemoveMesh(Flat, { { Instance, ComponentReplace } });
	AddLateRemoveMesh(Nested, { { Instance, ComponentReplaceSameName } });
	// The instance's Components array overridden whole: with P's later edit of its mesh's values, and with P's later removal of its mesh
	Add(Flat, { { Instance, ComponentsOverriddenWhole } }, false, true);
	AddLateRemoveMesh(Flat, { { Instance, ComponentsOverriddenWhole } });

	// The replacement under the same name at P
	Add(Flat, { { Prefab, ComponentReplaceSameName } }, false, false);
	Add(Nested, { { Prefab, ComponentReplaceSameName } }, false, true);

	// A component added under a name P takes later: at the instance and at Q, with and without P's later edit
	for (bool bLate : { false, true })
	{
		Add(Flat, { { Instance, ComponentAddNameTakenLater } }, false, bLate);
		Add(Nested, { { NestingPrefab, ComponentAddNameTakenLater } }, false, bLate);
	}
	for (const FComboCase& ByMesh : MakeLateNameTakenByMeshCases())
	{
		if (!ByMesh.bLateMeshOtherName && (ByMesh.Chain == Flat || ByMesh.HasEditAt(NestingPrefab)))
		{
			Cases.Add(ByMesh);
		}
	}

	// P's later edit changing the class of its own mesh: under nothing, a value at the instance, a value at Q, a value at the nested instance
	for (const FComboCase& Reclass : MakeLateReclassMeshCases())
	{
		if (Reclass.Edits.Num() == 1 || Reclass.HasEdit(EComboEdit::Value))
		{
			Cases.Add(Reclass);
		}
	}

	// A template child an instance overrode, which P (flat) or Q (nested) removes later, inline and by a removal placeholder
	for (const FComboCase& Removal : MakeLateRemoveChildCases())
	{
		if (Removal.bLateRemoveChild && !Removal.bExternal && Removal.HasEditAt(EComboLevel::Instance) && (Removal.Chain == EComboChain::Flat || Removal.LateRemoveChildAt == EComboLevel::NestingPrefab))
		{
			Cases.Add(Removal);
		}
	}

	// Pairs with the late edit, then the first ten without it
	const TPair<EComboChain, TArray<FComboEditAt>> Pairs[] = {
		{ Flat, { { Prefab, Value }, { Instance, Value } } },
		{ Flat, { { Prefab, StructMember }, { Instance, StructMember } } },
		{ Flat, { { Prefab, Transform }, { Instance, Transform } } },
		{ Flat, { { Prefab, SlotReplace }, { Instance, Value } } },
		{ Flat, { { Prefab, ComponentReplace }, { Instance, Value } } },
		{ Flat, { { Prefab, ChildRemove }, { Instance, ChildAdd } } },
		{ Flat, { { Instance, SlotReplace }, { Instance, ComponentRemove } } },
		{ Flat, { { Instance, ComponentAdd }, { Instance, Value } } },
		{ Nested, { { Prefab, Value }, { NestingPrefab, Value } } },
		{ Nested, { { NestingPrefab, Value }, { Instance, Value } } },
		{ Nested, { { Prefab, StructMember }, { NestingPrefab, StructMember } } },
		{ Nested, { { NestingPrefab, SlotReplace }, { Instance, Value } } },
		{ Nested, { { NestingPrefab, ComponentRemove }, { Instance, ChildAdd } } },
		{ Nested, { { NestingPrefab, Transform }, { Instance, Transform } } },
		{ Nested, { { NestingPrefab, ChildRemove }, { Instance, ChildAdd } } },
		{ Nested, { { Prefab, ComponentReplace }, { NestingPrefab, Transform } } },
		{ Flat, { { Prefab, SlotReplaceRaw }, { Instance, Value } } },
		{ Nested, { { NestingPrefab, SlotReplaceBaseSetPath }, { Instance, Value } } },
		{ Flat, { { Prefab, SlotReplaceBasePicked }, { Instance, SlotReplace } } },
	};
	for (const TPair<EComboChain, TArray<FComboEditAt>>& Pair : Pairs)
	{
		Add(Pair.Key, Pair.Value, false, true);
	}
	for (int32 Index = 0; Index < 10; ++Index)
	{
		Add(Pairs[Index].Key, Pairs[Index].Value, false, false);
	}
	return Cases;
}

/** The level pairs of the pairwise groups, by test command (Pairs_PP, Pairs_PQ, ...). */
inline const TPair<EComboLevel, EComboLevel> ComboLevelPairs[] = { { EComboLevel::Prefab, EComboLevel::Prefab }, { EComboLevel::Prefab, EComboLevel::NestingPrefab }, { EComboLevel::Prefab, EComboLevel::Instance }, { EComboLevel::NestingPrefab, EComboLevel::NestingPrefab }, { EComboLevel::NestingPrefab, EComboLevel::Instance }, { EComboLevel::Instance, EComboLevel::Instance } };

inline FString ComboPairsCommand(const TPair<EComboLevel, EComboLevel>& InPair)
{
	return FString::Printf(TEXT("Pairs_%s%s"), ComboLevelName(InPair.Key), ComboLevelName(InPair.Value));
}

/**
 * The commands of the full groups: the late groups, one group per edit kind and the pairwise groups, every case of the matrix but Smoke's
 * and SmokeOnly's. No case name is in two of them (Parity.CombinationCases checks it).
 */
inline TArray<FString> MakeFullGroupCommands()
{
	TArray<FString> Commands = { TEXT("LateRemoveMesh"), TEXT("LateReclassMesh"), TEXT("LateRemoveChild") };
	for (EComboEdit Edit : AllComboEdits)
	{
		Commands.Add(ComboEditName(Edit));
	}
	for (const TPair<EComboLevel, EComboLevel>& Pair : ComboLevelPairs)
	{
		Commands.Add(ComboPairsCommand(Pair));
	}
	return Commands;
}

inline TArray<FComboCase> MakeCasesForCommand(const FString& InCommand);

/**
 * The Smoke cases that no full group holds (MakeFullGroupCommands), by case name: with them, the full groups run every Smoke case, so a run
 * of every group but Smoke checks all the cases of the matrix. Derived from the lists, so a change to Smoke or to a group moves cases in
 * or out by itself.
 */
inline TArray<FComboCase> MakeSmokeOnlyCases()
{
	TSet<FString> InFullGroups;
	for (const FString& Command : MakeFullGroupCommands())
	{
		for (const FComboCase& Case : MakeCasesForCommand(Command))
		{
			InFullGroups.Add(Case.Name());
		}
	}
	TArray<FComboCase> Cases;
	for (const FComboCase& Case : MakeSmokeCases())
	{
		if (!InFullGroups.Contains(Case.Name()))
		{
			Cases.Add(Case);
		}
	}
	return Cases;
}

/** The cases a test command runs: an edit kind, a pairwise group, Smoke or SmokeOnly. Empty for an unknown command. */
inline TArray<FComboCase> MakeCasesForCommand(const FString& InCommand)
{
	if (InCommand == TEXT("Smoke"))
	{
		return MakeSmokeCases();
	}
	if (InCommand == TEXT("SmokeOnly"))
	{
		return MakeSmokeOnlyCases();
	}
	if (InCommand == TEXT("LateRemoveMesh"))
	{
		return MakeLateRemoveMeshCases();
	}
	if (InCommand == TEXT("LateReclassMesh"))
	{
		return MakeLateReclassMeshCases();
	}
	if (InCommand == TEXT("LateRemoveChild"))
	{
		return MakeLateRemoveChildCases();
	}
	for (EComboEdit Edit : AllComboEdits)
	{
		if (InCommand == ComboEditName(Edit))
		{
			return MakeComboCases(Edit);
		}
	}
	for (const TPair<EComboLevel, EComboLevel>& Pair : ComboLevelPairs)
	{
		if (InCommand == ComboPairsCommand(Pair))
		{
			return MakePairCases(Pair.Key, Pair.Value);
		}
	}
	return {};
}

/////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Reflection by Verse name, for the edits and the live observation

using Utils::FindByVerseName;
using Utils::EditLikeDetailsPanel;

inline void SetInt64(FName InName, int64 InValue, UObject& InOutObject)
{
	const FInt64Property* Property = CastFieldChecked<FInt64Property>(FindByVerseName(InOutObject.GetClass(), InName));
	EditLikeDetailsPanel({ Property }, [&]() { Property->SetPropertyValue_InContainer(&InOutObject, InValue); }, InOutObject);
}

inline void SetDouble(FName InName, double InValue, UObject& InOutObject)
{
	const FDoubleProperty* Property = CastFieldChecked<FDoubleProperty>(FindByVerseName(InOutObject.GetClass(), InName));
	EditLikeDetailsPanel({ Property }, [&]() { Property->SetPropertyValue_InContainer(&InOutObject, InValue); }, InOutObject);
}

/** Sets one double member of a struct property (a color channel), through the struct property path. */
inline void SetStructMember(FName InStructName, FName InMemberName, double InValue, UObject& InOutObject)
{
	const FStructProperty* Property = CastFieldChecked<FStructProperty>(FindByVerseName(InOutObject.GetClass(), InStructName));
	const FDoubleProperty* Member = CastFieldChecked<FDoubleProperty>(FindByVerseName(Property->Struct, InMemberName));
	EditLikeDetailsPanel({ Property, Member }, [&]() { Member->SetPropertyValue_InContainer(Property->ContainerPtrToValuePtr<void>(&InOutObject), InValue); }, InOutObject);
}

/** Sets the translation of the local transform (a natively serialized vector, so the whole translation is overridden, as the details panel does). */
inline void SetLocalTranslation(const FVector& InTranslation, verse::transform_component& InOutTransform)
{
	const FStructProperty* Local = CastFieldChecked<FStructProperty>(FindByVerseName(InOutTransform.GetClass(), "LocalTransformInternal"));
	const FStructProperty* TranslationProperty = CastFieldChecked<FStructProperty>(FindByVerseName(Local->Struct, "Translation"));
	EditLikeDetailsPanel({ Local, TranslationProperty }, [&]()
	{
		// The vector is a native Verse struct: set it through the component, keeping the current rotation and scale. The component's setter
		// records its own overrides (it marks Translation, Rotation and Scale), and loading follows them.
		FTransform LocalTransform = InOutTransform.GetLocalFTransform();
		LocalTransform.SetTranslation(InTranslation);
		InOutTransform.SetLocalFTransform(LocalTransform);
	}, InOutTransform);
}

inline int64 GetInt64Value(const UObject& InObject, FName InName)
{
	return CastFieldChecked<FInt64Property>(FindByVerseName(InObject.GetClass(), InName))->GetPropertyValue_InContainer(&InObject);
}

inline double GetDoubleValue(const UObject& InObject, FName InName)
{
	return CastFieldChecked<FDoubleProperty>(FindByVerseName(InObject.GetClass(), InName))->GetPropertyValue_InContainer(&InObject);
}

inline double GetStructMemberValue(const UObject& InObject, FName InStructName, FName InMemberName)
{
	const FStructProperty* Property = CastFieldChecked<FStructProperty>(FindByVerseName(InObject.GetClass(), InStructName));
	return CastFieldChecked<FDoubleProperty>(FindByVerseName(Property->Struct, InMemberName))->GetPropertyValue_InContainer(Property->ContainerPtrToValuePtr<void>(&InObject));
}

template<typename T>
T* FindComponent(const verse::entity& InEntity)
{
	for (TNonNullPtr<verse::component> Component : InEntity.GetComponents())
	{
		if (T* Typed = Cast<T>(Component.Get()))
		{
			return Typed;
		}
	}
	return nullptr;
}

/** The material wrapper of a mesh component's slot, by the slot's Verse name; null when the class has no such slot. */
inline UObject* SlotWrapper(const verse::mesh_component& InMesh, FName InSlotName)
{
	const FObjectProperty* Property = CastField<FObjectProperty>(FindByVerseName(InMesh.GetClass(), InSlotName));
	return Property != nullptr ? Property->GetObjectPropertyValue_InContainer(&InMesh) : nullptr;
}

inline verse::entity* FindChildByPrefix(const verse::entity& InEntity, const TCHAR* InPrefix)
{
	for (TNonNullPtr<verse::entity> Child : InEntity.GetEntities())
	{
		if (Child->GetName().StartsWith(InPrefix))
		{
			return Child.Get();
		}
	}
	return nullptr;
}

inline bool HasChildWithPrefix(const verse::entity* InEntity, const TCHAR* InPrefix)
{
	return InEntity != nullptr && FindChildByPrefix(*InEntity, InPrefix) != nullptr;
}

/////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Oracle

/** What a case observes on its subject entity (the instance, or the instance's nested child). Only fields that apply are printed. */
struct FComboObserved
{
	bool bMesh = false;
	FString MeshClass;

	/** The mesh component's name; None when the oracle does not decide it (a component the editor created under a name it picked). */
	FName MeshName;
	int64 Sort = 0;
	FString TanClass;
	FString TanAsset;
	double TanR = 0.0;
	double Roughness = 0.0;
	FVector Translation = FVector::ZeroVector;
	bool bRotateSelf = false;
	bool bTemplateChild = false;
	bool bGrandChild = false;
	bool bOwnChild = false;
	bool bLateChild = false;
	bool bTanHasColor = false;

	/** The child a ChildOverride edit adds under the template child. */
	bool bOverrideGrandChild = false;

	FString ToString() const
	{
		FString Text = FString::Printf(TEXT("mesh %d"), bMesh);
		if (bMesh)
		{
			Text += FString::Printf(TEXT(" (%s%s, sort %lld"), *MeshClass, MeshName.IsNone() ? TEXT("") : *(TEXT(" named ") + MeshName.ToString()), Sort);
			if (!TanClass.IsEmpty())
			{
				Text += FString::Printf(TEXT(", Tan %s (%s)"), *TanClass, *TanAsset);
				Text += bTanHasColor ? FString::Printf(TEXT(" R %.3f"), TanR) : FString::Printf(TEXT(" roughness %.3f"), Roughness);
			}
			Text += TEXT(")");
		}
		Text += FString::Printf(TEXT(", translation (%.1f %.1f %.1f)"), Translation.X, Translation.Y, Translation.Z);
		return Text + FString::Printf(TEXT(", rotate_self %d, template child %d, grandchild %d, override grandchild %d, own child %d, late child %d"), bRotateSelf, bTemplateChild, bGrandChild, bOverrideGrandChild, bOwnChild, bLateChild);
	}
};

/** Reads the observed fields of a mesh component. Slots are read only on the template's mesh class (another mesh class may not have them). */
inline void ObserveMesh(const verse::mesh_component& InMesh, const UClass* InTemplateMeshClass, FComboObserved& InOutObserved)
{
	InOutObserved.bMesh = true;
	InOutObserved.MeshClass = InMesh.GetClass()->GetName();
	InOutObserved.MeshName = InMesh.GetFName();
	InOutObserved.Sort = GetInt64Value(InMesh, "TranslucencySortPriority");
	if (InMesh.GetClass() == InTemplateMeshClass)
	{
		const UObject* TanWrapper = SlotWrapper(InMesh, "Tan");
		if (TanWrapper == nullptr)
		{
			// Printed, so that a mesh missing its Tan wrapper differs from any observation that has one
			InOutObserved.TanClass = TEXT("(no wrapper)");
			return;
		}
		const UObject& Tan = *TanWrapper;
		InOutObserved.TanClass = Tan.GetClass()->GetName();
		InOutObserved.TanAsset = UE::EntityMetaData::Record::GetEffectiveAssetPath(&Tan).ToString();
		InOutObserved.bTanHasColor = FindByVerseName(Tan.GetClass(), "MyColorParam") != nullptr;
		if (InOutObserved.bTanHasColor)
		{
			InOutObserved.TanR = GetStructMemberValue(Tan, "MyColorParam", "R");
		}
		else if (FindByVerseName(Tan.GetClass(), "Roughness") != nullptr)
		{
			InOutObserved.Roughness = GetDoubleValue(Tan, "Roughness");
		}
	}
}

/** Reads the observed fields from a live entity. */
inline FComboObserved ObserveCombo(const verse::entity& InEntity, const UClass* InTemplateMeshClass, FName InTemplateChild)
{
	FComboObserved Observed;
	if (const verse::mesh_component* Mesh = FindComponent<verse::mesh_component>(InEntity))
	{
		ObserveMesh(*Mesh, InTemplateMeshClass, Observed);
	}
	if (const verse::transform_component* Transform = FindComponent<verse::transform_component>(InEntity))
	{
		Observed.Translation = Transform->GetLocalFTransform().GetTranslation();
	}
	Observed.bRotateSelf = InEntity.GetComponents().ContainsByPredicate([](const TNonNullPtr<verse::component>& Component) { return Component->GetClass()->GetName().Contains(TEXT("rotate_self")); });
	const verse::entity* Template = FindChildByPrefix(InEntity, *InTemplateChild.ToString());
	Observed.bTemplateChild = Template != nullptr;
	Observed.bGrandChild = HasChildWithPrefix(Template, TEXT("LateGrandChild"));
	Observed.bOverrideGrandChild = HasChildWithPrefix(Template, ComboOverrideGrandChildName());
	Observed.bOwnChild = HasChildWithPrefix(&InEntity, TEXT("OwnChild"));
	Observed.bLateChild = HasChildWithPrefix(&InEntity, TEXT("LateChild"));
	return Observed;
}

/** The values of the edits: per edit level, so that when two levels set one field the nearest level's value is observable. */
struct FComboValues
{
	static int64 EditSort(EComboLevel InLevel) { return 4 + static_cast<int64>(InLevel); }
	static double EditR(EComboLevel InLevel) { return 0.7 + 0.05 * static_cast<double>(InLevel); }
	static double EditRoughness(EComboLevel InLevel) { return 3.0 + 0.25 * static_cast<double>(InLevel); }
	static FVector EditTranslation(EComboLevel InLevel) { return FVector(100.0 * static_cast<double>(InLevel), 0.0, 0.0); }
	static constexpr int64 LateSort = 9;
	static constexpr double LateR = 0.3;
	static constexpr double LateRoughness = 1.5;
	static FVector LateTranslation() { return FVector(0.0, 80.0, 0.0); }
};

/**
 * The content the oracle names: the other mesh class, the generated material class and its material, a material with no generated class,
 * and the template's mesh class at its class defaults.
 */
struct FComboContent
{
	FComboObserved TemplateMeshDefaults;

	/** The name of the base prefab's rotate_self component, which P takes again in its later edit when a level added a component under it. */
	FName RotateSelfName;
	const UClass* OtherMeshClass = nullptr;
	const UClass* SecondMaterialClass = nullptr;
	FString SecondMaterialAsset;
	FString NoClassMaterialAsset;
};

/**
 * The expected observation, from the override semantics alone (independent of both loading and the metadata): each field takes the value of
 * the nearest level that set it; P's later edit replaces P's own value and reaches every level that did not set the field; a removed component
 * or child is gone at the removing level and at every level derived from it; a replaced slot or component starts from its new class's
 * defaults (P's later edit of the old one does not reach it). A replaced slot stands for the asset it was given (a generated class's
 * wrapper: its class's material), when that asset is saved: only overridden properties are, so a path set from code without recording its
 * override is lost. A component replaced under the replaced one's name by one of another class replaces it in place on an instance (the
 * instance's package references its own component); on a prefab level, compiling the prefab instances the inherited component again under
 * its name and the replacement is lost, before the prefab is even saved, but the component stays the level's own (added) one. P's later
 * removal of its mesh removes the mesh from every level that did not replace it, overrides included; a level's own mesh outlives P's
 * removal, at its class defaults. An instance whose Components array is overridden whole keeps every component with the values it saved
 * (measured): P's later edits of its mesh and translation do not reach them, and P's later removal of its mesh leaves the instance's. A
 * component an instance added under a name P takes later (P adds rotate_self back) is renamed out of the
 * way to the next number of that name and keeps its own values, a slot it replaced included (the subobjects it kept from its class default
 * object are that object's, an engine issue pinned by EngineIssues.RenamedComponentSharesClassDefaultSubobjects, which holds the same
 * values); one Q added under that name is gone (measured). When P takes a level's name with a mesh of the other mesh class, an instance's
 * renamed mesh is kept over P's by the post-load dedup (KEB_OneComponentPerKeyTypeAfterLoad: the later in the array, the instance's added
 * one); Q's is paired with P's by name alone when P's compile reinstances Q (KEB_ReinstancingPairsComponentsByNameOnly), Q's saved values
 * copied onto P's mesh by property name: P's class, Q's sort. With P's mesh under another name, the level's mesh is kept at every derived
 * level by the post-load dedup (KEB_OneComponentPerKeyTypeAfterLoad). P's later change of its own mesh's class reaches the derived levels
 * that did not replace the mesh, at the new class; an instance's overrides of the old class are dropped, Q's are kept (measured). A
 * template child that a level the overriding level inherits from removes later is gone, the override with it.
 */
inline FComboObserved ExpectCombo(const FComboCase& InCase, const FComboObserved& InBase, const FComboContent& InContent)
{
	enum class EMesh : uint8 { None, Template, Other };
	// What the Tan slot holds: the template's wrapper, a generated class's wrapper (Roughness), or a base wrapper (no parameters)
	enum class ETan : uint8 { Template, WithRoughness, Base };
	FComboObserved Expected = InBase;
	Expected.bGrandChild = false;
	Expected.bOverrideGrandChild = false;
	Expected.bOwnChild = false;
	Expected.bLateChild = InCase.bLate;
	// A level adding a component under the name P takes later: P removed its rotate_self and its mesh first
	const bool bNameTakenLater = InCase.HasEdit(EComboEdit::ComponentAddNameTakenLater);
	if (InCase.HasEdit(EComboEdit::ComponentAdd) || bNameTakenLater)
	{
		Expected.bRotateSelf = false;
	}
	EMesh Mesh = InBase.bMesh && !bNameTakenLater ? EMesh::Template : EMesh::None;
	ETan Tan = ETan::Template;
	// Q's mesh is its own (added) component, with P's mesh as archetype while P has one
	bool bQOwnsMesh = false;
	// The instance's Components array is overridden whole: loading creates every component of the array with the values the instance saved
	// (measured: P's later edits of its mesh and translation do not reach them, and P's later removal of its mesh leaves the instance's)
	bool bComponentsWhole = false;
	// Level of the nearest level that set each field (0: the base prefab)
	int32 SortLevel = 0;
	int32 RLevel = 0;
	int32 RoughnessLevel = 0;
	int32 TranslationLevel = 0;
	// P's state when its later edit runs
	bool bPSnapshot = false;
	EMesh PMesh = Mesh;
	ETan PTan = Tan;
	bool bPTemplateChild = true;
	auto SnapshotP = [&]()
	{
		bPSnapshot = true;
		PMesh = Mesh;
		PTan = Tan;
		bPTemplateChild = Expected.bTemplateChild;
	};
	for (const FComboEditAt& EditAt : InCase.Ordered())
	{
		if (!bPSnapshot && EditAt.Level != EComboLevel::Prefab)
		{
			SnapshotP();
		}
		const int32 Level = static_cast<int32>(EditAt.Level);
		switch (EditAt.Edit)
		{
		case EComboEdit::Value:
			Expected.Sort = FComboValues::EditSort(EditAt.Level);
			SortLevel = Level;
			break;
		case EComboEdit::StructMember:
			Expected.TanR = FComboValues::EditR(EditAt.Level);
			RLevel = Level;
			break;
		case EComboEdit::SlotReplace:
		case EComboEdit::SlotReplaceRaw:
			Expected.TanClass = InContent.SecondMaterialClass->GetName();
			Expected.TanAsset = InContent.SecondMaterialAsset;
			Expected.bTanHasColor = false;
			Expected.Roughness = FComboValues::EditRoughness(EditAt.Level);
			RoughnessLevel = Level;
			Tan = ETan::WithRoughness;
			break;
		case EComboEdit::SlotReplaceBaseSetPath:
		case EComboEdit::SlotReplaceBasePicked:
			// A path assigned without recording its override is not saved (UVerseAssetPtr::SetAssetPath): the wrapper loads with its class's
			// default, none for the base class (the empty path), and the slot draws the mesh's own material
			Expected.TanClass = verse::material::StaticClass()->GetName();
			Expected.TanAsset = EditAt.Edit == EComboEdit::SlotReplaceBaseSetPath ? FString() : InContent.NoClassMaterialAsset;
			Expected.bTanHasColor = false;
			Expected.Roughness = 0.0;
			RoughnessLevel = Level;
			Tan = ETan::Base;
			break;
		case EComboEdit::ComponentAdd:
			Expected.bRotateSelf = true;
			break;
		case EComboEdit::ComponentAddNameTakenLater:
			// The level's own mesh of the template's mesh class, under rotate_self's name (under ComboTakenLaterName with bLateNameTakenByMesh),
			// with its sort set and its Tan slot replaced by the generated material class's wrapper (the picker's way), its roughness set
			Mesh = EMesh::Template;
			Expected.MeshClass = InBase.MeshClass;
			Expected.MeshName = InCase.bLateNameTakenByMesh ? ComboTakenLaterName() : InContent.RotateSelfName;
			Expected.Sort = FComboValues::EditSort(EditAt.Level);
			SortLevel = Level;
			Expected.TanClass = InContent.SecondMaterialClass->GetName();
			Expected.TanAsset = InContent.SecondMaterialAsset;
			Expected.bTanHasColor = false;
			Expected.Roughness = FComboValues::EditRoughness(EditAt.Level);
			RoughnessLevel = Level;
			Tan = ETan::WithRoughness;
			break;
		case EComboEdit::ComponentRemove:
			Mesh = EMesh::None;
			break;
		case EComboEdit::ComponentReplaceSameName:
			if (EditAt.Level != EComboLevel::Instance)
			{
				// Undone by the prefab's compile, which instances the inherited mesh again under its name as the level's own component
				bQOwnsMesh = bQOwnsMesh || EditAt.Level == EComboLevel::NestingPrefab;
				break;
			}
			// The name is the replaced component's
			Mesh = EMesh::Other;
			Expected.MeshClass = InContent.OtherMeshClass->GetName();
			Expected.Sort = GetInt64Value(*CastChecked<verse::mesh_component>(InContent.OtherMeshClass->GetDefaultObject()), "TranslucencySortPriority");
			SortLevel = Level;
			Expected.TanClass.Reset();
			Expected.TanAsset.Reset();
			break;
		case EComboEdit::ComponentReplace:
			Mesh = EMesh::Other;
			Expected.MeshClass = InContent.OtherMeshClass->GetName();
			// A name the editor picks is not decided here
			Expected.MeshName = NAME_None;
			Expected.Sort = GetInt64Value(*CastChecked<verse::mesh_component>(InContent.OtherMeshClass->GetDefaultObject()), "TranslucencySortPriority");
			SortLevel = Level;
			Expected.TanClass.Reset();
			Expected.TanAsset.Reset();
			break;
		case EComboEdit::ChildAdd:
			Expected.bOwnChild = true;
			break;
		case EComboEdit::ChildRemove:
			Expected.bTemplateChild = false;
			break;
		case EComboEdit::Transform:
			Expected.Translation = FComboValues::EditTranslation(EditAt.Level);
			TranslationLevel = Level;
			break;
		case EComboEdit::ChildOverride:
			Expected.bOverrideGrandChild = true;
			break;
		case EComboEdit::ComponentsOverriddenWhole:
			bComponentsWhole = true;
			break;
		}
	}
	if (!bPSnapshot)
	{
		SnapshotP();
	}
	if (InCase.bLate && bNameTakenLater && InCase.bLateMeshOtherName)
	{
		// P's later mesh, under another name, is a duplicate of the level's mesh key type: the post-load dedup keeps the later in the
		// array, the level's added one, at the instance; Q's class default object holds both (KEB_OneComponentPerKeyTypeAfterLoad), and its instance
		// keeps Q's
	}
	else if (InCase.bLate && bNameTakenLater && InCase.bLateNameTakenByMesh)
	{
		// P takes the name back with a mesh of the other mesh class
		if (InCase.HasEditAt(EComboLevel::NestingPrefab))
		{
			// Q's mesh becomes P's (paired by name, KEB_ReinstancingPairsComponentsByNameOnly), with Q's values copied by property name: the mesh
			// properties both classes have
			Mesh = EMesh::Other;
			Expected.MeshClass = InContent.OtherMeshClass->GetName();
			Expected.MeshName = ComboTakenLaterName();
			Expected.TanClass.Reset();
			Expected.TanAsset.Reset();
		}
		else
		{
			// The instance's mesh is renamed out of the way, keeps its values, and the post-load dedup keeps it over P's
			// (KEB_OneComponentPerKeyTypeAfterLoad)
			Expected.MeshName = FName(ComboTakenLaterName(), ComboTakenLaterName().GetNumber() + 1);
		}
	}
	else if (InCase.bLate && bNameTakenLater)
	{
		// P takes the name back: an instance's component is renamed out of the way and keeps its values, its replaced slot included; Q's is gone
		Expected.bRotateSelf = true;
		if (InCase.HasEditAt(EComboLevel::NestingPrefab))
		{
			Mesh = EMesh::None;
		}
		Expected.MeshName = FName(InContent.RotateSelfName, InContent.RotateSelfName.GetNumber() + 1);
	}
	if (InCase.bLate && InCase.bLateRemoveMesh)
	{
		// P removes its mesh only when it still has the template's mesh; it is gone wherever no level replaced it or owns its own (Q's added
		// mesh; an instance's mesh in a Components array overridden whole keeps its saved values)
		if (bComponentsWhole)
		{
			// Kept with its saved values: nothing of P's later edit reaches it
		}
		else if (PMesh == EMesh::Template && Mesh == EMesh::Template && bQOwnsMesh)
		{
			const FComboObserved& Defaults = InContent.TemplateMeshDefaults;
			Expected.Sort = Defaults.Sort;
			Expected.TanClass = Defaults.TanClass;
			Expected.TanAsset = Defaults.TanAsset;
			Expected.bTanHasColor = Defaults.bTanHasColor;
			Expected.TanR = Defaults.TanR;
			Expected.Roughness = Defaults.Roughness;
		}
		else if (PMesh == EMesh::Template && Mesh == EMesh::Template)
		{
			Mesh = EMesh::None;
		}
		if (TranslationLevel <= 1 && !bComponentsWhole)
		{
			Expected.Translation = FComboValues::LateTranslation();
		}
	}
	else if (InCase.bLate)
	{
		// P edits its mesh only when it still has the template's mesh, and not an instance's components overridden whole
		if (PMesh == EMesh::Template && Mesh == EMesh::Template && !bComponentsWhole)
		{
			if (SortLevel <= 1)
			{
				Expected.Sort = FComboValues::LateSort;
			}
			if (PTan == ETan::Template && Tan == ETan::Template && RLevel <= 1)
			{
				Expected.TanR = FComboValues::LateR;
			}
			// A base wrapper has no parameter for P to edit
			if (PTan == ETan::WithRoughness && RoughnessLevel <= 1)
			{
				Expected.Roughness = FComboValues::LateRoughness;
			}
		}
		// P changes its own mesh's class: it reaches every level that did not replace the mesh, at the new class's defaults, except for a value
		// Q set, which Q keeps
		if (InCase.bLateReclassMesh && PMesh == EMesh::Other && Mesh == EMesh::Other)
		{
			const FComboObserved& Defaults = InContent.TemplateMeshDefaults;
			Mesh = EMesh::Template;
			Expected.MeshClass = InBase.MeshClass;
			Expected.Sort = SortLevel == static_cast<int32>(EComboLevel::NestingPrefab) ? Expected.Sort : Defaults.Sort;
			Expected.TanClass = Defaults.TanClass;
			Expected.TanAsset = Defaults.TanAsset;
			Expected.bTanHasColor = Defaults.bTanHasColor;
			Expected.TanR = Defaults.TanR;
			Expected.Roughness = Defaults.Roughness;
		}
		if (TranslationLevel <= 1 && !bComponentsWhole)
		{
			Expected.Translation = FComboValues::LateTranslation();
		}
	}
	if (InCase.bLateRemoveChild)
	{
		// The template child is not created once a level the overriding level inherits from removed it, the override's export
		// notwithstanding (KEB_InheritedChildNeedsTemplateChild): gone with every entity under it
		Expected.bTemplateChild = false;
		Expected.bOverrideGrandChild = false;
	}
	Expected.bMesh = Mesh != EMesh::None;
	// P's later grandchild goes under its template child, when P still has it
	Expected.bGrandChild = InCase.bLate && bPTemplateChild && Expected.bTemplateChild;
	return Expected;
}

} // namespace UE::EntityMetaData::Tests::CombinationMatrix

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
