// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "MetaHumanSkelMeshToolEditState.h"
#include "Tools/CharacterEditToolBase.h"
#include "Tools/MaterialEditing/CharacterMaterialOverrideState.h"
#include "StructUtils/PropertyBag.h"
#include "MetaHumanGeometryExportTool.generated.h"

#define UE_API METAHUMANTECHEDITTOOLS_API

class UCharacterMaterialEditConfigSet;
class UMetaHumanSkeletalMeshEditToolConfig;
class USkeletalMesh;
struct FMetaHumanSkelMeshToolMeshTargets;

USTRUCT()
struct FMetaHumanGeometryExportMaterialState
{
	GENERATED_BODY()

	/** Config name in the input's MaterialEditConfigSet. */
	UPROPERTY()
	FName ToolName;

	UPROPERTY()
	FInstancedPropertyBag State;
};

/** Committed character snapshot. Configs and material bag references are retained by the owning tool. */
USTRUCT()
struct FMetaHumanGeometryExportInput
{
	GENERATED_BODY()

	UPROPERTY()
	TObjectPtr<const UMetaHumanSkeletalMeshEditToolConfig> MeshConfig = nullptr;

	UPROPERTY()
	FMetaHumanSkelMeshToolEditState IdentityState;

	/** Appearances, overridable slots and the parameter configs the MaterialStates name. */
	UPROPERTY()
	TObjectPtr<UCharacterMaterialEditConfigSet> MaterialEditConfigSet = nullptr;

	UPROPERTY()
	TArray<FMetaHumanGeometryExportMaterialState> MaterialStates;

	UPROPERTY()
	FCharacterMaterialOverrideState MaterialOverrideState;

	UPROPERTY()
	FString CharacterName;
};

struct FMetaHumanGeometryExportParams
{
	FString ProjectPath;
	FString BaseName;
	FName Appearance;
	bool bHead = true;
	bool bBody = true;
};

struct FMetaHumanGeometryExportResult
{
	TArray<USkeletalMesh*> Assets;
	bool bHeadFailed = false;
	bool bBodyFailed = false;
	bool bMaterialsFailed = false;
};

/** Generates solved meshes from committed edit state and exports saveable copies. */
UCLASS(MinimalAPI, Transient)
class UMetaHumanGeometryExportTool : public UCharacterEditToolBase
{
	GENERATED_BODY()

public:
	struct FInitParams
	{
		/** Character state snapshotted from committed edits. */
		FMetaHumanGeometryExportInput Input;

		/** Host-assigned identifier for tool registration. */
		FName ToolName;
	};

	UE_API void Initialize(const FInitParams& InParams);

	/**
	 * Updates the committed identity snapshot on tool entry, commits, undo and redo.
	 * Releases this tool's references to previously generated meshes.
	 */
	UE_API void SetSkelMeshState(const FMetaHumanSkelMeshToolEditState& InState);

	/** Updates a committed material snapshot, including changes restored by undo/redo. */
	UE_API void SetMaterialState(FName InToolName, const FInstancedPropertyBag& InState);

	/** Updates the committed material overrides, including changes restored by undo/redo. */
	UE_API void SetMaterialOverrideState(const FCharacterMaterialOverrideState& InState);

	UE_API static bool ValidateDestination(const FMetaHumanGeometryExportParams& InParams, FText& OutReason);
	UE_API TArray<FString> GetAppearanceNames() const;
	UE_API FName GetDefaultAppearance() const;
	UE_API FString GetExportBaseName() const;

	/**
	 * Solve and prepare transient meshes for assembly. This tool retains them until the next call to
	 * SetSkelMeshState(), GenerateSolvedMeshes() or Export() that releases or replaces them.
	 * Callers needing a longer lifetime must retain their own GC-visible references.
	 */
	UE_API bool GenerateSolvedMeshes(const FMetaHumanGeometryExportInput& InInput, FName InAppearance,
		FMetaHumanSkelMeshToolMeshTargets& OutTargets, bool& bOutMaterialsSucceeded);

	/**
	 * Slots of the last GenerateSolvedMeshes() whose material override takes no direct writes (it doesn't inherit parameters,
	 * or it skips one that a mapping writes outside Apply). The editor preview binds nothing on them; the solved meshes hold
	 * constants by then, so a caller that writes their materials afterwards must leave these alone to match it.
	 */
	UE_API TArray<FCharacterMaterialMeshSlot> GetSolvedMeshSlotsWithoutDirectWrites() const;

	/** Solve, prepare, and finalize separate head/body content assets. */
	UE_API FMetaHumanGeometryExportResult Export(const FMetaHumanGeometryExportParams& InParams);

protected:
	virtual void ReconcileAfterUndo() override {}

private:
	friend struct FMetaHumanGeometryExportToolTestAccess;

	bool GenerateGeometry(const FMetaHumanGeometryExportInput& InInput, bool bRequireFaceDNA,
		FMetaHumanSkelMeshToolMeshTargets& OutTargets);
	/** Applies appearance and committed material edits, then converts dynamic instances to saveable constants. */
	bool ApplySolvedMeshMaterials(const FMetaHumanGeometryExportInput& InInput,
		const FMetaHumanSkelMeshToolMeshTargets& InTargets, FName InAppearance,
		TArray<FCharacterMaterialMeshSlot>* OutSlotsWithoutDirectWrites = nullptr) const;

	UPROPERTY(Transient, NonTransactional)
	FMetaHumanGeometryExportInput CachedInput;

	UPROPERTY(Transient)
	TObjectPtr<USkeletalMesh> GeneratedHead;

	UPROPERTY(Transient)
	TObjectPtr<USkeletalMesh> GeneratedBody;

	UPROPERTY(Transient, NonTransactional)
	TArray<FCharacterMaterialMeshSlot> SolvedMeshSlotsWithoutDirectWrites;
};

#undef UE_API
