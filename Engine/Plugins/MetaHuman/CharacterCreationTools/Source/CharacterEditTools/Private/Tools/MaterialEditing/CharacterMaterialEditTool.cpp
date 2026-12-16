// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tools/MaterialEditing/CharacterMaterialEditTool.h"

#include "Algo/AnyOf.h"
#include "Algo/Find.h"
#include "CharacterEditToolsLog.h"
#include "Containers/UnrealString.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/SkinnedAssetCommon.h"
#include "Engine/Texture.h"
#include "HAL/PlatformTime.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Math/Color.h"
#include "Math/UnrealMathUtility.h"
#include "StructUtils/InstancedStruct.h"
#include "StructUtils/PropertyBag.h"
#include "StructUtils/StructView.h"
#include "Templates/Function.h"
#include "Templates/UnrealTemplate.h"
#include "Tools/CharacterEditAssetLock.h"
#include "Tools/CharacterEditPropertyBag.h"
#include "Tools/MaterialEditing/CharacterMaterialEditConfig.h"
#include "Tools/MaterialEditing/Mappings/CharacterMaterialEditMapping.h"
#include "UObject/Class.h"
#include "UObject/UnrealType.h"

#if WITH_EDITOR
#include "MaterialBakeAsset.h"
#include "MaterialBakeTool.h"
#include "Materials/MaterialInstanceConstant.h"
#include "ScopedTransaction.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(CharacterMaterialEditTool)

#define LOCTEXT_NAMESPACE "CharacterMaterialEditTool"

namespace
{
	/**
	 * Copies InSource's parameter values onto the parameters InTarget's parent also defines: only the values its instance
	 * chain overrides, or every effective value when bInOverriddenOnly is false. Static switches are never copied.
	 */
	void InheritMaterialParameters(const UMaterialInterface& InSource, UMaterialInstanceDynamic& InTarget, const TArray<FName>& InSkippedParameters, bool bInOverriddenOnly = true)
	{
		TMap<FMaterialParameterInfo, FMaterialParameterMetadata> Parameters;
		InTarget.GetAllParametersOfType(EMaterialParameterType::Scalar, Parameters);
		for (const TPair<FMaterialParameterInfo, FMaterialParameterMetadata>& Pair : Parameters)
		{
			float Value = 0.0f;
			if (!InSkippedParameters.Contains(Pair.Key.Name) && InSource.GetScalarParameterValue(FHashedMaterialParameterInfo(Pair.Key), Value, bInOverriddenOnly))
			{
				InTarget.SetScalarParameterValueByInfo(Pair.Key, Value);
			}
		}

		Parameters.Reset();
		InTarget.GetAllParametersOfType(EMaterialParameterType::Vector, Parameters);
		for (const TPair<FMaterialParameterInfo, FMaterialParameterMetadata>& Pair : Parameters)
		{
			FLinearColor Value;
			if (!InSkippedParameters.Contains(Pair.Key.Name) && InSource.GetVectorParameterValue(FHashedMaterialParameterInfo(Pair.Key), Value, bInOverriddenOnly))
			{
				InTarget.SetVectorParameterValueByInfo(Pair.Key, Value);
			}
		}

		// A dynamic instance only sets double vectors by name, so layered parameters aren't distinguished here.
		Parameters.Reset();
		InTarget.GetAllParametersOfType(EMaterialParameterType::DoubleVector, Parameters);
		for (const TPair<FMaterialParameterInfo, FMaterialParameterMetadata>& Pair : Parameters)
		{
			FVector4d Value;
			if (!InSkippedParameters.Contains(Pair.Key.Name) && InSource.GetDoubleVectorParameterValue(FHashedMaterialParameterInfo(Pair.Key), Value, bInOverriddenOnly))
			{
				InTarget.SetDoubleVectorParameterValue(Pair.Key.Name, FVector4(Value));
			}
		}

		Parameters.Reset();
		InTarget.GetAllParametersOfType(EMaterialParameterType::Texture, Parameters);
		for (const TPair<FMaterialParameterInfo, FMaterialParameterMetadata>& Pair : Parameters)
		{
			UTexture* Value = nullptr;
			if (!InSkippedParameters.Contains(Pair.Key.Name) && InSource.GetTextureParameterValue(FHashedMaterialParameterInfo(Pair.Key), Value, bInOverriddenOnly))
			{
				InTarget.SetTextureParameterValueByInfo(Pair.Key, Value);
			}
		}
	}

	/** Copies a property-bag-backed state into a bag, whose fields can be read and set by name. */
	bool CopyToBag(const FInstancedStruct& InState, FInstancedPropertyBag& OutBag)
	{
		const UPropertyBag* BagStruct = Cast<UPropertyBag>(InState.GetScriptStruct());
		if (!BagStruct || !InState.GetMemory())
		{
			return false;
		}
		OutBag.InitializeFromBagStruct(BagStruct);
		BagStruct->CopyScriptStruct(OutBag.GetMutableValue().GetMemory(), InState.GetMemory());
		return true;
	}

	/**
	 * Whether InState has the layout of InConfigName's state: the config's current one, or the one the tool already holds
	 * (a host may still be seeding an older schema). Any other layout would be read as the config's by field name.
	 */
	bool IsStateLayoutValid(const UCharacterMaterialEditConfig* InConfig, const FInstancedStruct* InCurrentState, const FInstancedStruct& InState)
	{
		const UScriptStruct* StateStruct = InState.GetScriptStruct();
		return StateStruct
			&& ((InConfig && StateStruct == InConfig->GetPropertiesStruct())
				|| (InCurrentState && StateStruct == InCurrentState->GetScriptStruct()));
	}

	/**
	 * The slot parameters InConfigSet's mappings write outside Apply() while InAppearanceName is active. Those writes go straight
	 * to the slot MIDs, bypassing the slot restrictions.
	 */
	TArray<FCharacterMaterialEditParameterTarget> GetParametersWrittenOutsideApply(const UCharacterMaterialEditConfigSet* InConfigSet, FName InAppearanceName)
	{
		TArray<FCharacterMaterialEditParameterTarget> Targets;
		if (!IsValid(InConfigSet))
		{
			return Targets;
		}

		for (const TPair<FName, TObjectPtr<UCharacterMaterialEditConfig>>& ConfigPair : InConfigSet->Configs)
		{
			if (!ConfigPair.Value)
			{
				continue;
			}

			for (const TObjectPtr<UCharacterMaterialEditMapping>& Mapping : ConfigPair.Value->Mappings)
			{
				if (Mapping && Mapping->WritesSlotsOutsideApply())
				{
					Mapping->GetWrittenParametersForAppearance(InAppearanceName, Targets);
				}
			}
		}
		return Targets;
	}

	/** Whether any of InTargets writes one of InSkippedParameters on InSlot. */
	bool WritesSkippedParameter(TConstArrayView<FCharacterMaterialEditParameterTarget> InTargets, const FCharacterMaterialMeshSlot& InSlot,
		const TArray<FName>& InSkippedParameters)
	{
		return Algo::AnyOf(InTargets, [&InSlot, &InSkippedParameters](const FCharacterMaterialEditParameterTarget& InTarget)
		{
			return InTarget.Slot == InSlot && InSkippedParameters.Contains(InTarget.Parameter);
		});
	}

	/** Copies InConfigName's state from InStates into a bag, raising a script error when the tool edits no such bag-backed config. */
	bool CopyConfigStateToBag(const TCHAR* InOperationName, const TMap<FName, FInstancedStruct>& InStates, FName InConfigName, FInstancedPropertyBag& OutBag)
	{
		const FInstancedStruct* State = InStates.Find(InConfigName);
		if (State && CopyToBag(*State, OutBag))
		{
			return true;
		}

		TArray<FName> ConfigNames;
		InStates.GenerateKeyArray(ConfigNames);
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: no material config named '%s' with property-bag fields; valid configs: %s."),
			InOperationName, *InConfigName.ToString(), *FString::JoinBy(ConfigNames, TEXT(", "), [](const FName Name) { return Name.ToString(); })));
		return false;
	}
}

void UCharacterMaterialEditTool::ApplyMaterialEditMappings(
	TNotNull<const UCharacterMaterialEditConfig*> InConfig,
	FConstStructView InState,
	TConstArrayView<FCharacterMaterialEditTarget> InTargets,
	FName InAppearanceName)
{
	if (!InState.GetScriptStruct() || InTargets.IsEmpty())
	{
		return;
	}

	const FCharacterMaterialEditApplyContext ApplyContext{ InState, InTargets, InAppearanceName };
	TArray<FCharacterMaterialEditWrite> Writes;
	TArray<FCharacterMaterialEditParameterTarget> RestoreTargets;
	for (const TObjectPtr<UCharacterMaterialEditMapping>& Mapping : InConfig->Mappings)
	{
		if (IsValid(Mapping))
		{
			Mapping->GatherWrites(ApplyContext, Writes);
			if (!Mapping->WritesSlotsOutsideApply())
			{
				Mapping->GetWrittenParametersForAppearance(InAppearanceName, RestoreTargets);
			}
		}
	}
	FCharacterMaterialEditWriteResolver::ResolveOnce(Writes, InTargets, RestoreTargets);
}

void UCharacterMaterialEditTool::Initialize(const FInitParams& InParams)
{
	// Seed config set and state; application is deferred until targets are attached. No broadcast.
	ConfigSet = InParams.ConfigSet;
	AppearanceState = InParams.InitialAppearanceState;
	MaterialOverrideState = InParams.InitialMaterialOverrideState;
	WorkingMaterialOverrideState = InParams.InitialMaterialOverrideState;
	ParameterStates = InParams.InitialParameterStates;
	WorkingParameterStates = InParams.InitialParameterStates;
	TransactionSessionName = InParams.TransactionSessionName;
	ToolName = InParams.ToolName;

	// Seed the default appearance so the tool reports a concrete state the host can persist right away.
	if (!AppearanceState.IsValid() && IsValid(ConfigSet))
	{
		AppearanceState.ActiveAppearanceName = ConfigSet->DefaultAppearance;
	}

	if (IsValid(ConfigSet))
	{
		ConfigSet->LogOverlappingConfigs();
	}
}

UCharacterMaterialEditConfigSet* UCharacterMaterialEditTool::GetConfigSet() const
{
	return ConfigSet;
}

void UCharacterMaterialEditTool::SetTargetMeshes(const TMap<FName, USkeletalMesh*>& InMeshesByName)
{
	// Release the old targets' replacements first; they are keyed to the meshes being detached.
	RestoreMaterials();

	TargetMeshesByName.Reset();
	ResolvedSlotsByMesh.Reset();
	bAllTargetMeshesAttached = true;

	// The bake came from the old targets' materials, so there is nothing to keep showing on the new ones.
	BakedSlotMaterials.Reset();
	BakedAppearance = NAME_None;
	for (const TPair<FName, USkeletalMesh*>& MeshPair : InMeshesByName)
	{
		if (!IsValid(MeshPair.Value))
		{
			bAllTargetMeshesAttached = false;
			continue;
		}

		const FCharacterMaterialReferenceMesh* ReferenceMesh = IsValid(ConfigSet) ? ConfigSet->ReferenceMeshes.Find(MeshPair.Key) : nullptr;
		if (!ReferenceMesh)
		{
			// No logical slot can resolve onto a mesh the config set doesn't know (likely a host wiring bug).
			UE_LOGF(LogCharacterEditTools, Warning,
				"Material edit tool: target mesh name '%ls' is not a reference mesh in the config set; ignoring it",
				*MeshPair.Key.ToString());
			bAllTargetMeshesAttached = false;
			continue;
		}

		TMap<FName, FName> ResolvedSlots;
		if (!ReferenceMesh->ResolveMaterialSlots(MeshPair.Value->GetMaterials(), MeshPair.Value->GetPathName(), MeshPair.Key, ResolvedSlots))
		{
			bAllTargetMeshesAttached = false;
			continue;
		}

		TargetMeshesByName.Add(MeshPair.Key, MeshPair.Value);
		ResolvedSlotsByMesh.Add(MeshPair.Key, MoveTemp(ResolvedSlots));
	}

	// Attaching/detaching re-syncs the targets to the current state without committing.
	TGuardValue<bool> SuppressCommitGuard(bSuppressCommit, true);
	ApplyToTargets();
}

bool UCharacterMaterialEditTool::AreAllTargetMeshesAttached() const
{
	return bAllTargetMeshesAttached;
}

TArray<UMaterialInstanceDynamic*> UCharacterMaterialEditTool::GetSlotMaterialInstances(const FCharacterMaterialMeshSlot& InSlot) const
{
	TArray<UMaterialInstanceDynamic*> Result;

	// An override that doesn't inherit parameters accepts no edits from anyone, the same rule the mappings follow.
	const FCharacterMaterialSlotRestriction* Restriction = Algo::FindBy(OverrideRestrictions, InSlot, &FCharacterMaterialSlotRestriction::Slot);
	if (Restriction && !Restriction->bAcceptsEdits)
	{
		return Result;
	}

	// The caller writes the parameters of mappings that bypass Apply(), so a slot whose override skips any of them is withheld.
	if (Restriction && !Restriction->SkippedParameters.IsEmpty()
		&& WritesSkippedParameter(GetParametersWrittenOutsideApply(ConfigSet, GetActiveAppearance()), InSlot, Restriction->SkippedParameters))
	{
		return Result;
	}

	USkeletalMesh* Mesh = nullptr;
	if (const FSkeletalMaterial* MaterialSlot = FindTargetSlot(InSlot, Mesh))
	{
		if (UMaterialInstanceDynamic* Material = Cast<UMaterialInstanceDynamic>(MaterialSlot->MaterialInterface))
		{
			Result.Add(Material);
		}
	}
	return Result;
}

void UCharacterMaterialEditTool::Shutdown()
{
	// Restore slots without notifying hosts during registry teardown.
	RestoreMaterials();
	PreviewAppearance = NAME_None;
	ParameterAppearance = NAME_None;
	BakedSlotMaterials.Reset();
	BakedAppearance = NAME_None;
	TargetMeshesByName.Reset();
	ResolvedSlotsByMesh.Reset();
	ExternalWrites.Reset();
	EditedConfigOrder.Reset();
	WriteResolver.Reset();
	Super::Shutdown();
}

void UCharacterMaterialEditTool::ApplyToTargets()
{
	ApplyToTargetsSilently();
	NotifyChanged();
}

void UCharacterMaterialEditTool::ApplyToTargetsSilently()
{
	RestoreMaterials();
	ApplyAppearance();
	ApplyMaterialOverrides();

	EnsureDirectWriteMaterialInstances();
	ApplyParameters();

	// Parameters written by other tools have to be on the slot materials before a bake reads them.
	if (OnParametersApplied.IsBound())
	{
		TGuardValue<bool> BroadcastGuard(bBroadcastingParametersApplied, true);
		OnParametersApplied.Broadcast(GetTargetMaterials());
	}

	ApplyBakedMaterials();
	// Baked materials are constant instances too; wrap them after baking so direct writes can still bind to their slots.
	EnsureDirectWriteMaterialInstances();

	OnMaterialsApplied.Broadcast();
}

void UCharacterMaterialEditTool::EnsureDirectWriteMaterialInstances()
{
	// Direct writes go straight to slot MIDs, even when an appearance leaves its original material in place.
	const TArray<FCharacterMaterialEditParameterTarget> DirectTargets = GetParametersWrittenOutsideApply(ConfigSet, GetActiveAppearance());
	TArray<FCharacterMaterialMeshSlot> DirectSlots;
	for (const FCharacterMaterialEditParameterTarget& Target : DirectTargets)
	{
		DirectSlots.AddUnique(Target.Slot);
	}

	for (const FCharacterMaterialMeshSlot& Slot : DirectSlots)
	{
		const FCharacterMaterialSlotRestriction* Restriction = Algo::FindBy(OverrideRestrictions, Slot, &FCharacterMaterialSlotRestriction::Slot);
		if (Restriction && (!Restriction->bAcceptsEdits || WritesSkippedParameter(DirectTargets, Slot, Restriction->SkippedParameters)))
		{
			continue;
		}

		USkeletalMesh* Mesh = nullptr;
		FSkeletalMaterial* MaterialSlot = FindTargetSlot(Slot, Mesh);
		if (!MaterialSlot || !MaterialSlot->MaterialInterface || Cast<UMaterialInstanceDynamic>(MaterialSlot->MaterialInterface))
		{
			continue;
		}

		if (UMaterialInstanceDynamic* Material = UMaterialInstanceDynamic::Create(MaterialSlot->MaterialInterface, this))
		{
			ReplaceSlotMaterial(Mesh, *MaterialSlot, Material);
		}
	}
}

FSkeletalMaterial* UCharacterMaterialEditTool::FindTargetSlot(const FCharacterMaterialMeshSlot& InSlot, USkeletalMesh*& OutMesh) const
{
	OutMesh = nullptr;

	const TWeakObjectPtr<USkeletalMesh>* FoundMesh = TargetMeshesByName.Find(InSlot.MeshName);
	USkeletalMesh* Mesh = FoundMesh ? FoundMesh->Get() : nullptr;
	const TMap<FName, FName>* ResolvedSlots = ResolvedSlotsByMesh.Find(InSlot.MeshName);
	const FName* ActualSlotName = ResolvedSlots ? ResolvedSlots->Find(InSlot.MaterialSlotName) : nullptr;
	if (!IsValid(Mesh) || !ActualSlotName)
	{
		return nullptr;
	}

	OutMesh = Mesh;
	return Algo::FindBy(Mesh->GetMaterials(), *ActualSlotName, &FSkeletalMaterial::MaterialSlotName);
}

void UCharacterMaterialEditTool::ReplaceSlotMaterial(TNotNull<USkeletalMesh*> InMesh, FSkeletalMaterial& InOutSlot, UMaterialInterface* InMaterial)
{
	FCharacterMaterialSlotBackup& Backup = MaterialBackups.AddDefaulted_GetRef();
	Backup.Mesh = InMesh;
	Backup.SlotName = InOutSlot.MaterialSlotName;
	Backup.Material = InOutSlot.MaterialInterface;

	InOutSlot.MaterialInterface = InMaterial;
}

bool UCharacterMaterialEditTool::RestoreMaterials()
{
	// Reverse order, so a slot replaced twice ends on its original material.
	bool bRestored = false;
	for (int32 Index = MaterialBackups.Num() - 1; Index >= 0; --Index)
	{
		const FCharacterMaterialSlotBackup& Backup = MaterialBackups[Index];
		if (USkeletalMesh* Mesh = Backup.Mesh.Get())
		{
			if (FSkeletalMaterial* Slot = Algo::FindBy(Mesh->GetMaterials(), Backup.SlotName, &FSkeletalMaterial::MaterialSlotName))
			{
				Slot->MaterialInterface = Backup.Material;
				bRestored = true;
			}
		}
	}

	MaterialBackups.Reset();
	PreviewMaterialInstances.Reset();
	OverrideRestrictions.Reset();
	return bRestored;
}

void UCharacterMaterialEditTool::ApplyAppearance()
{
	const UCharacterMaterialAppearance* Appearance = GetEffectiveAppearanceConfig();
	if (!IsValid(Appearance))
	{
		return;
	}

	// Every replacement is backed up, so a slot the next appearance doesn't author falls back to its original material.
	const bool bTemporary = !PreviewAppearance.IsNone();
	for (const UCharacterMaterialAppearanceSet* MaterialSet : Appearance->MaterialSets)
	{
		if (!IsValid(MaterialSet))
		{
			continue;
		}

		for (const TPair<FName, TSoftObjectPtr<UMaterialInterface>>& SlotPair : MaterialSet->SlotMaterials)
		{
			FCharacterMaterialMeshSlot Slot;
			Slot.MeshName = MaterialSet->MeshName;
			Slot.MaterialSlotName = SlotPair.Key;

			USkeletalMesh* Mesh = nullptr;
			FSkeletalMaterial* MaterialSlot = FindTargetSlot(Slot, Mesh);
			if (!MaterialSlot)
			{
				continue;
			}

			UMaterialInterface* ParentMaterial = SlotPair.Value.LoadSynchronous();
			if (!ParentMaterial)
			{
				continue;
			}

			// A MID of the authored parent (never of the slot's current MID, so re-applying never nests) lets the
			// parameter mappings drive it. The mesh slot keeps it alive.
			UMaterialInstanceDynamic* DynamicMaterial = UMaterialInstanceDynamic::Create(ParentMaterial, this);
			if (!DynamicMaterial)
			{
				UE_LOGF(LogCharacterEditTools, Warning,
					"Material edit tool: failed to create a dynamic material instance for slot '%ls' (parent '%ls')",
					*SlotPair.Key.ToString(), *ParentMaterial->GetName());
				continue;
			}

			if (bTemporary)
			{
				PreviewMaterialInstances.Add(DynamicMaterial);
				ApplyPreviewParameters(DynamicMaterial);
			}
			ReplaceSlotMaterial(Mesh, *MaterialSlot, DynamicMaterial);
		}
	}
}

void UCharacterMaterialEditTool::ApplyMaterialOverrides()
{
	bMaterialOverridesAppliedSuccessfully = true;
	const FName Appearance = GetEffectiveAppearance();
	for (const FCharacterMaterialOverride& Override : WorkingMaterialOverrideState.Overrides)
	{
		if (!Override.bEnabled || Override.Material.IsNull())
		{
			continue;
		}

		const FCharacterMaterialEditOverride* OverrideConfig = FindMaterialOverrideConfig(Override.Slot);
		if (!OverrideConfig || !OverrideConfig->bAllowOverride)
		{
			continue;
		}

		if (!OverrideConfig->AllowedAppearances.IsEmpty() && !OverrideConfig->AllowedAppearances.Contains(Appearance))
		{
			continue;
		}

		USkeletalMesh* Mesh = nullptr;
		FSkeletalMaterial* MaterialSlot = FindTargetSlot(Override.Slot, Mesh);
		if (!MaterialSlot)
		{
			continue;
		}

		UMaterialInterface* ParentMaterial = Override.Material.LoadSynchronous();
		if (!ParentMaterial)
		{
			UE_LOGF(LogCharacterEditTools, Warning,
				"Material edit tool: skipping override for slot '%ls' of '%ls': material '%ls' could not be loaded",
				*Override.Slot.MaterialSlotName.ToString(), *Override.Slot.MeshName.ToString(), *Override.Material.ToString());
			bMaterialOverridesAppliedSuccessfully = false;
			continue;
		}

		UMaterialInstanceDynamic* DynamicMaterial = UMaterialInstanceDynamic::Create(ParentMaterial, this);
		if (!DynamicMaterial)
		{
			bMaterialOverridesAppliedSuccessfully = false;
			continue;
		}

		if (Override.bInheritParameters && MaterialSlot->MaterialInterface)
		{
			InheritMaterialParameters(*MaterialSlot->MaterialInterface, *DynamicMaterial, OverrideConfig->SkipInheritanceParameters);
		}

		ReplaceSlotMaterial(Mesh, *MaterialSlot, DynamicMaterial);

		// Parameters write the override like any slot MID, unless it opts out of inheriting them. A later entry for the
		// same slot replaced its material, so it also replaces the restriction.
		FCharacterMaterialSlotRestriction* Restriction = Algo::FindBy(OverrideRestrictions, Override.Slot, &FCharacterMaterialSlotRestriction::Slot);
		if (!Restriction)
		{
			Restriction = &OverrideRestrictions.AddDefaulted_GetRef();
			Restriction->Slot = Override.Slot;
		}
		Restriction->bAcceptsEdits = Override.bInheritParameters;
		Restriction->SkippedParameters = OverrideConfig->SkipInheritanceParameters;
	}
}

TArray<FCharacterMaterialEditTarget> UCharacterMaterialEditTool::GetTargetMaterials() const
{
	// Targets are the current slot MIDs, addressed by logical slot so mappings stay independent of mesh layouts.
	TArray<FCharacterMaterialEditTarget> Targets;
	for (const TPair<FName, TMap<FName, FName>>& MeshSlots : ResolvedSlotsByMesh)
	{
		const TWeakObjectPtr<USkeletalMesh>* FoundMesh = TargetMeshesByName.Find(MeshSlots.Key);
		USkeletalMesh* Mesh = FoundMesh ? FoundMesh->Get() : nullptr;
		if (!IsValid(Mesh))
		{
			continue;
		}

		for (const TPair<FName, FName>& Slot : MeshSlots.Value)
		{
			const FSkeletalMaterial* MaterialSlot = Algo::FindBy(Mesh->GetMaterials(), Slot.Value, &FSkeletalMaterial::MaterialSlotName);
			if (!MaterialSlot)
			{
				continue;
			}

			FCharacterMaterialEditTarget& Target = Targets.AddDefaulted_GetRef();
			Target.Slot.MeshName = MeshSlots.Key;
			Target.Slot.MaterialSlotName = Slot.Key;
			Target.Material = Cast<UMaterialInstanceDynamic>(MaterialSlot->MaterialInterface);

			const FCharacterMaterialSlotRestriction* Restriction = Algo::FindBy(OverrideRestrictions, Target.Slot, &FCharacterMaterialSlotRestriction::Slot);
			if (Restriction)
			{
				Target.bAcceptsEdits = Restriction->bAcceptsEdits;
				Target.SkippedParameters = Restriction->SkippedParameters;
			}
		}
	}
	return Targets;
}

void UCharacterMaterialEditTool::SetExternalWrites(FName InWriter, TArray<FCharacterMaterialEditWrite> InWrites)
{
	if (InWrites.IsEmpty())
	{
		ClearExternalWrites(InWriter);
		return;
	}

	FExternalWrites& Writer = ExternalWrites.FindOrAdd(InWriter);
	Writer.AppearanceName = GetActiveAppearance();
	Writer.Writes = MoveTemp(InWrites);
	ApplyParameters();
}

void UCharacterMaterialEditTool::ClearExternalWrites(FName InWriter)
{
	if (ExternalWrites.Remove(InWriter) > 0)
	{
		ApplyParameters();
	}
}

TArray<FCharacterMaterialEditWrite> UCharacterMaterialEditTool::GetExternalWrites(FName InWriter) const
{
	const FExternalWrites* Writer = ExternalWrites.Find(InWriter);
	return Writer ? Writer->Writes : TArray<FCharacterMaterialEditWrite>();
}

void UCharacterMaterialEditTool::ApplyParameters(FName InEditedConfigName)
{
	if (!InEditedConfigName.IsNone())
	{
		EditedConfigOrder.RemoveSingle(InEditedConfigName);
		EditedConfigOrder.Add(InEditedConfigName);
	}

	// Parameter mappings must not overwrite a temporary appearance's own parameters (e.g. a matcap's color).
	if (!IsValid(ConfigSet) || !PreviewAppearance.IsNone())
	{
		return;
	}

	// The configs never edited first, then the edited ones oldest first, so of equal priorities the last edited config wins.
	TArray<FName> ConfigNames;
	for (const TPair<FName, FInstancedStruct>& StatePair : WorkingParameterStates)
	{
		if (!EditedConfigOrder.Contains(StatePair.Key))
		{
			ConfigNames.Add(StatePair.Key);
		}
	}
	for (const FName EditedConfigName : EditedConfigOrder)
	{
		if (WorkingParameterStates.Contains(EditedConfigName))
		{
			ConfigNames.Add(EditedConfigName);
		}
	}

	// Every config's writes are gathered on every edit, which reads the states but loads nothing: the resolver writes only what
	// changed, so an unchanged config neither overwrites the edit nor reloads its textures.
	const FName AppearanceName = GetActiveAppearance();
	TArray<FCharacterMaterialEditWrite> Writes;
	TArray<FCharacterMaterialEditParameterTarget> RestoreTargets;
	for (const FName ConfigName : ConfigNames)
	{
		const FInstancedStruct& State = WorkingParameterStates[ConfigName];
		const UCharacterMaterialEditConfig* Config = ConfigSet->FindConfig(ConfigName);
		if (!Config || !State.GetScriptStruct())
		{
			continue;
		}

		const FCharacterMaterialEditApplyContext ApplyContext{ FConstStructView(State), {}, AppearanceName };
		for (const TObjectPtr<UCharacterMaterialEditMapping>& Mapping : Config->Mappings)
		{
			if (!IsValid(Mapping))
			{
				continue;
			}

			Mapping->GatherWrites(ApplyContext, Writes);
			if (!Mapping->WritesSlotsOutsideApply())
			{
				Mapping->GetWrittenParametersForAppearance(AppearanceName, RestoreTargets);
			}
		}
	}

	// A writer's writes were made for the appearance it saw; until it updates them (OnParametersApplied), another appearance gets none.
	for (const TPair<FName, FExternalWrites>& Writer : ExternalWrites)
	{
		if (Writer.Value.AppearanceName == AppearanceName)
		{
			Writes.Append(Writer.Value.Writes);
		}
	}

	const FString Changes = WriteResolver.Resolve(Writes, GetTargetMaterials(), RestoreTargets);
	UE_CLOGF(!Changes.IsEmpty(), LogCharacterEditTools, VeryVerbose, "Material edit tool '%ls': parameters %ls", *ToolName.ToString(), *Changes);
}

void UCharacterMaterialEditTool::SetActiveAppearance(FName InAppearanceName)
{
	const FCharacterEditOperation Operation = BeginScriptOperation(TEXT("SetActiveAppearance"));
	if (!Operation.IsAcquired())
	{
		return;
	}

	// An unknown key would be saved as the character's appearance and leave it with no materials. Appearances hidden
	// from the picker stay selectable by key.
	if (InAppearanceName.IsNone() || !HasAppearance(InAppearanceName))
	{
		const TArray<FName> Names = GetAppearanceNames();
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("SetActiveAppearance: no appearance named '%s'; valid appearances: %s."),
			*InAppearanceName.ToString(), *FString::JoinBy(Names, TEXT(", "), [](const FName Name) { return Name.ToString(); })));
		return;
	}

	// Committed even when the tool already shows it: the asset is the source of truth and may hold another appearance
	// that the tool hasn't been re-seeded with yet, and the commit writes the choice to the asset. It also drops any
	// temporary appearance and its preview parameters.
	CommitAppearance(InAppearanceName);
}

void UCharacterMaterialEditTool::CommitAppearance(FName InAppearanceName)
{
	ParameterAppearance = NAME_None;
	PreviewAppearance = NAME_None;

	// Transact the appearance only; reconcile paths (bSuppressCommit) open no transaction.
	{
#if WITH_EDITOR
		FScopedTransaction Transaction(LOCTEXT("SetActiveAppearance", "Set Preview Material"), !bSuppressCommit);
		Modify();
#endif
		AppearanceState.ActiveAppearanceName = InAppearanceName;
	}

	ApplyToTargetsSilently();

	if (!bSuppressCommit)
	{
		UE_LOGF(LogCharacterEditTools, Display, "Material edit tool: set active appearance '%ls'", *InAppearanceName.ToString());
	}

	FCharacterMaterialEditChange Change;
	Change.AppearanceName = InAppearanceName;
	NotifyCommitted(FConstStructView::Make(Change));
}

bool UCharacterMaterialEditTool::SetPreviewAppearance(FName InAppearanceName)
{
	if (InAppearanceName.IsNone() || !HasAppearance(InAppearanceName))
	{
		return false;
	}

	if (ParameterAppearance != InAppearanceName)
	{
		ParameterAppearance = NAME_None;
	}
	PreviewAppearance = InAppearanceName;
	ApplyToTargets();
	return true;
}

void UCharacterMaterialEditTool::ClearPreviewAppearance()
{
	if (!PreviewAppearance.IsNone())
	{
		ParameterAppearance = NAME_None;
		PreviewAppearance = NAME_None;
		ApplyToTargets();
	}
}

FName UCharacterMaterialEditTool::GetPreviewAppearance() const
{
	return PreviewAppearance;
}

FName UCharacterMaterialEditTool::GetEffectiveAppearance() const
{
	return PreviewAppearance.IsNone() ? GetActiveAppearance() : PreviewAppearance;
}

bool UCharacterMaterialEditTool::HasAppearance(FName InAppearanceName) const
{
	return IsValid(ConfigSet) && IsValid(ConfigSet->FindAppearance(InAppearanceName));
}

void UCharacterMaterialEditTool::SetPreviewMaterialParameters(FName InAppearanceName, FLinearColor InColor, float InOpacity)
{
	ParameterAppearance = InAppearanceName;
	PreviewColor = InColor;
	PreviewOpacity = FMath::Clamp(InOpacity, 0.0f, 1.0f);
	if (PreviewAppearance == ParameterAppearance && !PreviewAppearance.IsNone())
	{
		for (const TWeakObjectPtr<UMaterialInstanceDynamic>& Material : PreviewMaterialInstances)
		{
			if (UMaterialInstanceDynamic* MID = Material.Get())
			{
				ApplyPreviewParameters(MID);
			}
		}
	}
}

void UCharacterMaterialEditTool::ApplyPreviewParameters(UMaterialInstanceDynamic* InMaterial)
{
	if (!ParameterAppearance.IsNone() && PreviewAppearance == ParameterAppearance)
	{
		InMaterial->SetVectorParameterValue(TEXT("BaseColor"), PreviewColor);
		InMaterial->SetScalarParameterValue(TEXT("Opacity"), PreviewOpacity);
		InMaterial->SetScalarParameterValue(TEXT("Use BaseColor Map"), 0.0f);
	}
}

FName UCharacterMaterialEditTool::GetActiveAppearance() const
{
	// The persisted selection wins; the config-set default covers a state without one. Not written back.
	if (!AppearanceState.ActiveAppearanceName.IsNone())
	{
		return AppearanceState.ActiveAppearanceName;
	}

	return IsValid(ConfigSet) ? ConfigSet->DefaultAppearance : NAME_None;
}

FName UCharacterMaterialEditTool::ScriptGetActiveAppearance() const
{
	const bool bIsAttached = CheckScriptAttached(TEXT("GetActiveAppearance"));
	return bIsAttached ? GetActiveAppearance() : NAME_None;
}

TArray<FName> UCharacterMaterialEditTool::GetAppearanceNames() const
{
	TArray<FName> Names;
	const bool bIsAttached = CheckScriptAttached(TEXT("GetAppearanceNames"));
	if (bIsAttached)
	{
		for (const FCharacterMaterialAppearanceEntry& Entry : GetAppearances())
		{
			// None is the unset selection, so an unnamed appearance cannot be selected.
			if (!Entry.Key.IsNone())
			{
				Names.Add(Entry.Key);
			}
		}
	}

	return Names;
}

FText UCharacterMaterialEditTool::GetActiveDisplayName() const
{
	const FName ActiveAppearance = GetActiveAppearance();
	if (const UCharacterMaterialAppearance* Appearance = ConfigSet ? ConfigSet->FindAppearance(ActiveAppearance) : nullptr)
	{
		// Marked while the preview is baked, whether or not a bake has run yet.
		if (bPreviewBaked && !Appearance->DisplayName.IsEmpty() && CanBakeAppearance(ActiveAppearance))
		{
			return FText::Format(LOCTEXT("BakedActiveDisplayName", "{0} (Baked)"), Appearance->DisplayName);
		}

		return Appearance->DisplayName;
	}

	return FText::GetEmpty();
}

TArray<FCharacterMaterialAppearanceEntry> UCharacterMaterialEditTool::GetAppearances(bool bInIncludeHidden) const
{
	TArray<FCharacterMaterialAppearanceEntry> Appearances;
	if (!IsValid(ConfigSet))
	{
		return Appearances;
	}

	Appearances.Reserve(ConfigSet->Appearances.Num());
	for (const TPair<FName, TObjectPtr<UCharacterMaterialAppearance>>& AppearancePair : ConfigSet->Appearances)
	{
		if (IsValid(AppearancePair.Value) && (bInIncludeHidden || AppearancePair.Value->bUserSelectable))
		{
			FCharacterMaterialAppearanceEntry& Entry = Appearances.AddDefaulted_GetRef();
			Entry.Key = AppearancePair.Key;
			Entry.DisplayName = AppearancePair.Value->DisplayName;
		}
	}

	return Appearances;
}

FCharacterPreviewMaterialState UCharacterMaterialEditTool::GetAppearanceState() const
{
	return AppearanceState;
}

void UCharacterMaterialEditTool::SetAppearanceState(const FCharacterPreviewMaterialState& InState)
{
	// Restore a host-held value; undo/redo go through ReconcileAfterUndo() instead.
	AppearanceState = InState;

	TGuardValue<bool> SuppressCommitGuard(bSuppressCommit, true);
	ApplyToTargets();
}

bool UCharacterMaterialEditTool::CanBakeAppearance(FName InAppearanceName) const
{
	const UCharacterMaterialAppearance* Appearance = ConfigSet ? ConfigSet->FindAppearance(InAppearanceName) : nullptr;
	return Appearance && Appearance->CanBake();
}

bool UCharacterMaterialEditTool::IsPreviewBaked() const
{
	return bPreviewBaked;
}

void UCharacterMaterialEditTool::SetPreviewBaked(bool bInPreviewBaked)
{
	if (bPreviewBaked == bInPreviewBaked)
	{
		return;
	}

	// Nothing for the host to persist: the choice isn't saved.
	UE_LOGF(LogCharacterEditTools, Display, "Material edit tool: preview baked %ls", bInPreviewBaked ? TEXT("enabled") : TEXT("disabled"));
	bPreviewBaked = bInPreviewBaked;
	bRebakeRequested = bInPreviewBaked;
	if (!bInPreviewBaked)
	{
		BakedSlotMaterials.Reset();
		BakedAppearance = NAME_None;
	}

	ApplyToTargets();
}

bool UCharacterMaterialEditTool::IsAutoBake() const
{
	return bAutoBake;
}

void UCharacterMaterialEditTool::SetAutoBake(bool bInAutoBake)
{
	if (bAutoBake != bInAutoBake)
	{
		UE_LOGF(LogCharacterEditTools, Display, "Material edit tool: auto bake %ls", bInAutoBake ? TEXT("enabled") : TEXT("disabled"));
	}

	bAutoBake = bInAutoBake;
}

void UCharacterMaterialEditTool::RebakePreview()
{
	if (!bPreviewBaked)
	{
		return;
	}

	UE_LOGF(LogCharacterEditTools, Display, "Material edit tool: rebake requested");
	bRebakeRequested = true;

	// A listener of OnParametersApplied runs inside an application, which bakes right after it; applying again from
	// there would rebuild the slot materials under that application and bake twice.
	if (bBroadcastingParametersApplied)
	{
		return;
	}

	ApplyToTargets();
}

void UCharacterMaterialEditTool::ApplyBakedMaterials()
{
#if WITH_EDITOR
	// A temporary appearance shows unbaked; the baked materials return when it ends. An appearance that can't bake
	// shows unbaked too, and keeps the choice for one that can.
	const FName Appearance = GetEffectiveAppearance();
	if (!bPreviewBaked || !PreviewAppearance.IsNone() || !CanBakeAppearance(Appearance))
	{
		if (bPreviewBaked)
		{
			UE_LOGF(LogCharacterEditTools, Verbose, "Material edit tool: showing appearance '%ls' unbaked: %ls", *Appearance.ToString(),
				PreviewAppearance.IsNone() ? TEXT("it has no bake configuration") : TEXT("a temporary appearance is being previewed"));
		}

		return;
	}

	// Parameter edits keep showing the last bake until a rebake is requested.
	if (bRebakeRequested || BakedAppearance != Appearance)
	{
		bRebakeRequested = false;
		BakeAppearance(ConfigSet->FindAppearance(Appearance), Appearance);
	}

	for (const FCharacterBakedSlotMaterial& Baked : BakedSlotMaterials)
	{
		USkeletalMesh* Mesh = nullptr;
		FSkeletalMaterial* MaterialSlot = FindTargetSlot(Baked.Slot, Mesh);
		if (MaterialSlot && Baked.Material)
		{
			ReplaceSlotMaterial(Mesh, *MaterialSlot, Baked.Material);
		}
	}
#endif
}

#if WITH_EDITOR
namespace UE::CharacterMaterialEditTool::Private
{
	/**
	 * Bakes InAppearance's bound slots from the materials InFindSlotMaterial reports for them. The baked materials and
	 * their textures are transient objects outered to InOuter. OutBakedTextures holds the textures baked, keyed by the
	 * name of the bake output that produced each. Returns true only when every bound slot got a baked material; a slot
	 * may also be bound to entries without a target material, which only feed other entries of the bake.
	 */
	bool BakeAppearanceSlots(
		TNotNull<const UCharacterMaterialAppearance*> InAppearance,
		FName InAppearanceName,
		TNotNull<UObject*> InOuter,
		TFunctionRef<const UMaterialInterface*(const FCharacterMaterialMeshSlot&)> InFindSlotMaterial,
		TArray<FCharacterBakedSlotMaterial>& OutBakedSlots,
		TMap<FName, UTexture2D*>& OutBakedTextures)
	{
		OutBakedSlots.Reset();
		OutBakedTextures.Reset();
		const double StartTime = FPlatformTime::Seconds();

		FMaterialBakeOptions Options;
		Options.Destination = EMaterialBakeDestination::InMemory;
		Options.Outer = InOuter;

		// Each bound entry bakes a copy of its own material, which carries the bake-mode static switches, with every
		// parameter value the slot currently shows. A dynamic instance can't hold static switches, so the entry's
		// material stays the instance's parent.
		for (const FCharacterMaterialBakeBinding& Binding : InAppearance->BakeBindings)
		{
			const FMaterialBakeEntry* Entry = Algo::FindBy(InAppearance->GetBakeAsset()->Entries, Binding.EntryName, &FMaterialBakeEntry::Name);
			const UMaterialInterface* SlotMaterial = InFindSlotMaterial(Binding.Slot);
			if (!Entry || !Entry->Material || !SlotMaterial)
			{
				UE_LOGF(LogCharacterEditTools, Warning,
					"Material edit tool: skipping bake entry '%ls' of appearance '%ls': it needs a bake entry with a material and an attached slot '%ls' of '%ls'",
					*Binding.EntryName.ToString(), *InAppearanceName.ToString(), *Binding.Slot.MaterialSlotName.ToString(), *Binding.Slot.MeshName.ToString());
				continue;
			}

			// An entry bakes once, from its first bound slot. The baked material goes to every slot bound to the entry.
			if (Options.MaterialOverrides.Contains(Binding.EntryName))
			{
				UE_LOGF(LogCharacterEditTools, Verbose,
					"Material edit tool: bake entry '%ls' of appearance '%ls' is bound to several slots; baking it from the first, so slot '%ls' of '%ls' gets that bake",
					*Binding.EntryName.ToString(), *InAppearanceName.ToString(), *Binding.Slot.MaterialSlotName.ToString(), *Binding.Slot.MeshName.ToString());
				continue;
			}

			// Only a bake input: kept out of InOuter, where an assembly would otherwise find it among its generated objects.
			UMaterialInstanceDynamic* SourceMaterial = UMaterialInstanceDynamic::Create(Entry->Material, GetTransientPackage());
			if (!SourceMaterial)
			{
				continue;
			}

			InheritMaterialParameters(*SlotMaterial, *SourceMaterial, TArray<FName>(), false);
			Options.EntryNames.Add(Binding.EntryName);
			Options.MaterialOverrides.Add(Binding.EntryName, SourceMaterial);
		}

		if (Options.EntryNames.IsEmpty())
		{
			UE_LOGF(LogCharacterEditTools, Warning, "Material edit tool: nothing to bake for appearance '%ls': none of its bake entries could be used", *InAppearanceName.ToString());
			return false;
		}

		const FMaterialBakeResult Result = UE::MaterialBakeTool::BakeAsset(*InAppearance->GetBakeAsset(), Options);
		for (const FString& Warning : Result.Warnings)
		{
			UE_LOGF(LogCharacterEditTools, Warning, "Material edit tool: bake of appearance '%ls': %ls", *InAppearanceName.ToString(), *Warning);
		}

		if (!Result.bSuccess)
		{
			for (const FString& Error : Result.Errors)
			{
				UE_LOGF(LogCharacterEditTools, Error, "Material edit tool: bake of appearance '%ls' failed: %ls", *InAppearanceName.ToString(), *Error);
			}
			return false;
		}

		for (const TPair<FName, TObjectPtr<UTexture2D>>& TexturePair : Result.Textures)
		{
			OutBakedTextures.Add(TexturePair.Key, TexturePair.Value);
		}

		TArray<FCharacterMaterialMeshSlot> BoundSlots;
		TArray<FCharacterMaterialMeshSlot> BakedSlots;
		for (const FCharacterMaterialBakeBinding& Binding : InAppearance->BakeBindings)
		{
			BoundSlots.AddUnique(Binding.Slot);

			const FMaterialBakeEntry* Entry = Algo::FindBy(InAppearance->GetBakeAsset()->Entries, Binding.EntryName, &FMaterialBakeEntry::Name);
			const TObjectPtr<UMaterialInstanceConstant>* BakedMaterial = Entry ? Result.Materials.Find(Entry->TargetMaterial.Name) : nullptr;
			if (BakedMaterial && *BakedMaterial)
			{
				BakedSlots.AddUnique(Binding.Slot);

				FCharacterBakedSlotMaterial& Baked = OutBakedSlots.AddDefaulted_GetRef();
				Baked.Slot = Binding.Slot;
				Baked.Material = *BakedMaterial;
				Baked.MaterialName = Entry->TargetMaterial.Name;
			}
		}

		UE_LOGF(LogCharacterEditTools, Display, "Material edit tool: baked %d of %d slots of appearance '%ls' (%d entries) in %.0f ms",
			BakedSlots.Num(), BoundSlots.Num(), *InAppearanceName.ToString(), Options.EntryNames.Num(), (FPlatformTime::Seconds() - StartTime) * 1000.0);

		for (const FCharacterMaterialMeshSlot& Slot : BoundSlots)
		{
			if (!BakedSlots.Contains(Slot))
			{
				UE_LOGF(LogCharacterEditTools, Warning,
					"Material edit tool: slot '%ls' of '%ls' got no baked material from appearance '%ls': none of its bake entries has a target material that baked",
					*Slot.MaterialSlotName.ToString(), *Slot.MeshName.ToString(), *InAppearanceName.ToString());
			}
		}

		return BakedSlots.Num() == BoundSlots.Num();
	}
}
#endif

void UCharacterMaterialEditTool::BakeAppearance(TNotNull<const UCharacterMaterialAppearance*> InAppearance, FName InAppearanceName)
{
#if WITH_EDITOR
	BakedAppearance = InAppearanceName;

	// The preview shows whatever did bake, so the result is only logged. The baked materials keep their textures alive.
	TMap<FName, UTexture2D*> BakedTextures;
	UE::CharacterMaterialEditTool::Private::BakeAppearanceSlots(InAppearance, InAppearanceName, this,
		[this](const FCharacterMaterialMeshSlot& InSlot) -> const UMaterialInterface*
		{
			USkeletalMesh* Mesh = nullptr;
			const FSkeletalMaterial* MaterialSlot = FindTargetSlot(InSlot, Mesh);
			return MaterialSlot ? MaterialSlot->MaterialInterface.Get() : nullptr;
		},
		BakedSlotMaterials, BakedTextures);
#endif
}

bool UCharacterMaterialEditTool::BakeMeshMaterials(
	TNotNull<const UCharacterMaterialEditConfigSet*> InConfigSet,
	FName InAppearanceName,
	const TMap<FName, USkeletalMesh*>& InMeshesByName,
	TNotNull<UObject*> InOuter,
	TArray<FCharacterBakedSlotMaterial>& OutBakedSlots,
	TMap<FName, UTexture2D*>& OutBakedTextures)
{
	OutBakedSlots.Reset();
	OutBakedTextures.Reset();

#if WITH_EDITOR
	const UCharacterMaterialAppearance* Appearance = InConfigSet->FindAppearance(InAppearanceName);
	if (!Appearance || !Appearance->CanBake())
	{
		UE_LOGF(LogCharacterEditTools, Error, "Material edit tool: appearance '%ls' has no bake configuration", *InAppearanceName.ToString());
		return false;
	}

	// Logical slots resolve onto the meshes the same way they do for an attached tool.
	TMap<FName, TMap<FName, FName>> ResolvedSlotsByMesh;
	for (const TPair<FName, USkeletalMesh*>& MeshPair : InMeshesByName)
	{
		const FCharacterMaterialReferenceMesh* ReferenceMesh = InConfigSet->ReferenceMeshes.Find(MeshPair.Key);
		TMap<FName, FName> ResolvedSlots;
		if (ReferenceMesh && MeshPair.Value
			&& ReferenceMesh->ResolveMaterialSlots(MeshPair.Value->GetMaterials(), MeshPair.Value->GetPathName(), MeshPair.Key, ResolvedSlots))
		{
			ResolvedSlotsByMesh.Add(MeshPair.Key, MoveTemp(ResolvedSlots));
		}
	}

	const auto FindSlot = [&InMeshesByName, &ResolvedSlotsByMesh](const FCharacterMaterialMeshSlot& InSlot) -> FSkeletalMaterial*
	{
		USkeletalMesh* Mesh = InMeshesByName.FindRef(InSlot.MeshName);
		const TMap<FName, FName>* ResolvedSlots = ResolvedSlotsByMesh.Find(InSlot.MeshName);
		const FName* ActualSlotName = ResolvedSlots ? ResolvedSlots->Find(InSlot.MaterialSlotName) : nullptr;
		if (!Mesh || !ActualSlotName)
		{
			return nullptr;
		}

		return Algo::FindBy(Mesh->GetMaterials(), *ActualSlotName, &FSkeletalMaterial::MaterialSlotName);
	};

	const bool bBaked = UE::CharacterMaterialEditTool::Private::BakeAppearanceSlots(Appearance, InAppearanceName, InOuter,
		[&FindSlot](const FCharacterMaterialMeshSlot& InSlot) -> const UMaterialInterface*
		{
			const FSkeletalMaterial* MaterialSlot = FindSlot(InSlot);
			return MaterialSlot ? MaterialSlot->MaterialInterface.Get() : nullptr;
		},
		OutBakedSlots, OutBakedTextures);

	// All or nothing: a partly baked mesh would mix baked and unbaked slots.
	if (!bBaked)
	{
		OutBakedSlots.Reset();
		OutBakedTextures.Reset();
		return false;
	}

	for (const FCharacterBakedSlotMaterial& Baked : OutBakedSlots)
	{
		if (FSkeletalMaterial* MaterialSlot = FindSlot(Baked.Slot))
		{
			MaterialSlot->MaterialInterface = Baked.Material;
		}
	}

	return true;
#else
	return false;
#endif
}

const UCharacterMaterialAppearance* UCharacterMaterialEditTool::GetEffectiveAppearanceConfig() const
{
	return IsValid(ConfigSet) ? ConfigSet->FindAppearance(GetEffectiveAppearance()) : nullptr;
}

TArray<FCharacterMaterialOverrideSlotInfo> UCharacterMaterialEditTool::GetMaterialOverrideSlots() const
{
	TArray<FCharacterMaterialOverrideSlotInfo> Slots;
	if (!IsValid(ConfigSet))
	{
		return Slots;
	}

	for (const TPair<FName, TObjectPtr<UCharacterMaterialEditOverrideConfig>>& OverridePair : ConfigSet->MaterialOverrides)
	{
		const UCharacterMaterialEditOverrideConfig* OverrideConfig = OverridePair.Value;
		if (!IsValid(OverrideConfig) || !ConfigSet->ReferenceMeshes.Contains(OverridePair.Key))
		{
			continue;
		}

		for (const FCharacterMaterialEditOverride& Override : OverrideConfig->Overrides)
		{
			if (!Override.bAllowOverride || Override.MaterialSlot.IsNone())
			{
				continue;
			}

			FCharacterMaterialMeshSlot Slot;
			Slot.MeshName = OverridePair.Key;
			Slot.MaterialSlotName = Override.MaterialSlot;
			if (Algo::FindBy(Slots, Slot, &FCharacterMaterialOverrideSlotInfo::Slot))
			{
				continue;
			}

			FCharacterMaterialOverrideSlotInfo& Info = Slots.AddDefaulted_GetRef();
			Info.Slot = Slot;
			Info.Label = Override.Label.IsEmpty()
				? FText::FromName(Override.MaterialSlot)
				: FText::Format(LOCTEXT("OverrideSlotLabel", "{0} ({1})"), Override.Label, FText::FromName(Override.MaterialSlot));
		}
	}

	return Slots;
}

FCharacterMaterialOverrideState UCharacterMaterialEditTool::GetMaterialOverrideState() const
{
	return WorkingMaterialOverrideState;
}

FCharacterMaterialOverrideState UCharacterMaterialEditTool::GetCommittedMaterialOverrideState() const
{
	return MaterialOverrideState;
}

TArray<FCharacterMaterialSlotRestriction> UCharacterMaterialEditTool::GetOverrideRestrictions() const
{
	return OverrideRestrictions;
}

bool UCharacterMaterialEditTool::DidMaterialOverridesApplySuccessfully() const
{
	return bMaterialOverridesAppliedSuccessfully;
}

void UCharacterMaterialEditTool::PreviewMaterialOverrides(const FCharacterMaterialOverrideState& InState)
{
	WorkingMaterialOverrideState = InState;
	ApplyToTargets();
}

void UCharacterMaterialEditTool::CommitMaterialOverrides()
{
	if (bSuppressCommit || WorkingMaterialOverrideState == MaterialOverrideState)
	{
		return;
	}

#if WITH_EDITOR
	FScopedTransaction Transaction(LOCTEXT("CommitMaterialOverrides", "Edit Material Overrides"));
	Modify();
#endif

	MaterialOverrideState = WorkingMaterialOverrideState;
	NotifyCommitted();

	if (bAutoBake)
	{
		RebakePreview();
	}
}

void UCharacterMaterialEditTool::SetMaterialOverrideState(const FCharacterMaterialOverrideState& InState)
{
	MaterialOverrideState = InState;
	WorkingMaterialOverrideState = InState;
	ApplyToTargets();
}

bool UCharacterMaterialEditTool::SetMaterialOverride(const FCharacterMaterialMeshSlot& InSlot, TSoftObjectPtr<UMaterialInterface> InMaterial,
	bool bInInheritParameters, bool bInEnabled)
{
	const FCharacterMaterialEditOverride* OverrideConfig = FindMaterialOverrideConfig(InSlot);
	if (!OverrideConfig || !OverrideConfig->bAllowOverride)
	{
		return false;
	}

	FCharacterMaterialOverrideState EditedState = WorkingMaterialOverrideState;
	FCharacterMaterialOverride* Override = Algo::FindBy(EditedState.Overrides, InSlot, &FCharacterMaterialOverride::Slot);
	if (!Override)
	{
		Override = &EditedState.Overrides.AddDefaulted_GetRef();
		Override->Slot = InSlot;
	}

	Override->Material = InMaterial;
	Override->bInheritParameters = bInInheritParameters;
	Override->bEnabled = bInEnabled;
	PreviewMaterialOverrides(EditedState);
	return true;
}

bool UCharacterMaterialEditTool::RemoveMaterialOverride(const FCharacterMaterialMeshSlot& InSlot)
{
	FCharacterMaterialOverrideState EditedState = WorkingMaterialOverrideState;
	const int32 NumRemoved = EditedState.Overrides.RemoveAll([&InSlot](const FCharacterMaterialOverride& InEntry)
		{
			return InEntry.Slot == InSlot;
		});
	if (NumRemoved == 0)
	{
		return false;
	}

	PreviewMaterialOverrides(EditedState);
	return true;
}

const FCharacterMaterialEditOverride* UCharacterMaterialEditTool::FindMaterialOverrideConfig(const FCharacterMaterialMeshSlot& InSlot) const
{
	if (!IsValid(ConfigSet))
	{
		return nullptr;
	}

	const TObjectPtr<UCharacterMaterialEditOverrideConfig>* OverrideConfig = ConfigSet->MaterialOverrides.Find(InSlot.MeshName);
	if (!OverrideConfig || !IsValid(*OverrideConfig))
	{
		return nullptr;
	}

	return Algo::FindBy((*OverrideConfig)->Overrides, InSlot.MaterialSlotName, &FCharacterMaterialEditOverride::MaterialSlot);
}

TArray<FName> UCharacterMaterialEditTool::GetParameterConfigNames() const
{
	TArray<FName> ConfigNames;
	WorkingParameterStates.GenerateKeyArray(ConfigNames);
	return ConfigNames;
}

bool UCharacterMaterialEditTool::HasParameterState(FName InConfigName) const
{
	return WorkingParameterStates.Contains(InConfigName);
}

UCharacterMaterialEditConfig* UCharacterMaterialEditTool::GetConfig(FName InConfigName) const
{
	return IsValid(ConfigSet) ? ConfigSet->FindConfig(InConfigName) : nullptr;
}

void UCharacterMaterialEditTool::PreviewState(FName InConfigName, const FInstancedStruct& InState)
{
	FInstancedStruct* WorkingState = WorkingParameterStates.Find(InConfigName);
	if (!WorkingState)
	{
		return;
	}

	if (!IsStateLayoutValid(GetConfig(InConfigName), WorkingState, InState))
	{
		UE_LOGF(LogCharacterEditTools, Warning, "Material edit tool: ignoring a preview of config '%ls' whose state layout does not match the config",
			*InConfigName.ToString());
		return;
	}

	// Live edit: parameters write onto the existing MIDs, so slot materials are not rebuilt.
	*WorkingState = InState;
	ApplyParameters(InConfigName);

	FCharacterMaterialEditChange Change;
	Change.ConfigName = InConfigName;
	NotifyChanged(FConstStructView::Make(Change));
}

void UCharacterMaterialEditTool::SetState(FName InConfigName, const FInstancedStruct& InState)
{
	const FInstancedStruct* WorkingState = WorkingParameterStates.Find(InConfigName);
	if (!WorkingState)
	{
		return;
	}

	if (!IsStateLayoutValid(GetConfig(InConfigName), WorkingState, InState))
	{
		UE_LOGF(LogCharacterEditTools, Warning, "Material edit tool: ignoring a new state for config '%ls' whose layout does not match the config",
			*InConfigName.ToString());
		return;
	}

	ParameterStates.Add(InConfigName, InState);
	WorkingParameterStates.Add(InConfigName, InState);
	ApplyParameters(InConfigName);

	FCharacterMaterialEditChange Change;
	Change.ConfigName = InConfigName;
	NotifyChanged(FConstStructView::Make(Change));
}

FInstancedStruct UCharacterMaterialEditTool::GetState(FName InConfigName) const
{
	const FInstancedStruct* WorkingState = WorkingParameterStates.Find(InConfigName);
	return WorkingState ? *WorkingState : FInstancedStruct();
}

FInstancedStruct UCharacterMaterialEditTool::GetCommittedState(FName InConfigName) const
{
	const FInstancedStruct* CommittedState = ParameterStates.Find(InConfigName);
	return CommittedState ? *CommittedState : FInstancedStruct();
}

void UCharacterMaterialEditTool::Commit(FName InConfigName)
{
	const FInstancedStruct* WorkingState = WorkingParameterStates.Find(InConfigName);
	const FInstancedStruct* CommittedState = ParameterStates.Find(InConfigName);
	if (!WorkingState || (CommittedState && *WorkingState == *CommittedState))
	{
		return;
	}

#if WITH_EDITOR
	// Modify() snapshots the committed states so undo restores the pre-edit value.
	const FText TransactionLabel = TransactionSessionName.IsEmptyOrWhitespace()
		? LOCTEXT("CommitState", "Edit Character Tool State")
		: TransactionSessionName;

	FScopedTransaction Transaction(TransactionLabel);
	Modify();
#endif

	ParameterStates.Add(InConfigName, *WorkingState);

	FCharacterMaterialEditChange Change;
	Change.ConfigName = InConfigName;
	NotifyCommitted(FConstStructView::Make(Change));

	if (bAutoBake)
	{
		RebakePreview();
	}
}

FInstancedPropertyBag UCharacterMaterialEditTool::GetValues(FName InConfigName) const
{
	FInstancedPropertyBag Bag;
	const bool bIsAttached = CheckScriptAttached(TEXT("GetValues"));
	if (bIsAttached)
	{
		CopyConfigStateToBag(TEXT("GetValues"), ParameterStates, InConfigName, Bag);
	}

	return Bag;
}

FInstancedPropertyBag UCharacterMaterialEditTool::GetDefaultValues(FName InConfigName) const
{
	const bool bIsAttached = CheckScriptAttached(TEXT("GetDefaultValues"));
	if (!bIsAttached)
	{
		return FInstancedPropertyBag();
	}

	const UCharacterMaterialEditConfig* Config = HasParameterState(InConfigName) ? GetConfig(InConfigName) : nullptr;
	if (!Config)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("GetDefaultValues: no material config named '%s'; valid configs: %s."),
			*InConfigName.ToString(), *FString::JoinBy(GetParameterConfigNames(), TEXT(", "), [](const FName Name) { return Name.ToString(); })));
		return FInstancedPropertyBag();
	}

	return Config->CustomPropertiesStruct;
}

FInstancedPropertyBag UCharacterMaterialEditTool::SetValues(FName InConfigName, const FInstancedPropertyBag& InValues)
{
	const FCharacterEditOperation Operation = BeginScriptOperation(TEXT("SetValues"));
	if (!Operation.IsAcquired())
	{
		return FInstancedPropertyBag();
	}

	// Built on the working state, as every edit is, so an edit the user is still previewing is kept.
	FInstancedPropertyBag Bag;
	FInstancedPropertyBag Committed;
	const bool bIsCopied = CopyConfigStateToBag(TEXT("SetValues"), WorkingParameterStates, InConfigName, Bag)
		&& CopyConfigStateToBag(TEXT("SetValues"), ParameterStates, InConfigName, Committed);
	if (!bIsCopied)
	{
		return FInstancedPropertyBag();
	}

	// A whole bag from get_values repeats the committed values, which would otherwise overwrite a preview with them.
	const TValueOrError<void, FString> Merged = UE::CharacterEditTools::PropertyBag::MergeChangedValues(InValues, Committed, Bag);
	if (Merged.HasError())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("SetValues: %s"), *Merged.GetError()));
		return FInstancedPropertyBag();
	}

	FInstancedStruct NewState;
	NewState.InitializeAs(Bag.GetPropertyBagStruct(), Bag.GetValue().GetMemory());
	PreviewState(InConfigName, NewState);
	Commit(InConfigName);

	FInstancedPropertyBag Stored;
	CopyToBag(ParameterStates.FindChecked(InConfigName), Stored);
	return Stored;
}

#if WITH_EDITOR
void UCharacterMaterialEditTool::PreEditUndo()
{
	Super::PreEditUndo();

	PreUndoMaterialOverrideState = MaterialOverrideState;
	PreUndoParameterStates = ParameterStates;
}
#endif

void UCharacterMaterialEditTool::ReconcileAfterUndo()
{
	// The tool shares one transaction object across channels, so only the channels whose committed state changed
	// were restored; the others keep their uncommitted previews.
	if (MaterialOverrideState != PreUndoMaterialOverrideState)
	{
		WorkingMaterialOverrideState = MaterialOverrideState;
	}

	for (const TPair<FName, FInstancedStruct>& StatePair : ParameterStates)
	{
		const FInstancedStruct* PreUndoState = PreUndoParameterStates.Find(StatePair.Key);
		if (!PreUndoState || *PreUndoState != StatePair.Value)
		{
			WorkingParameterStates.Add(StatePair.Key, StatePair.Value);

			// A restored state was not just edited: an uncommitted preview of another config goes over it.
			EditedConfigOrder.RemoveSingle(StatePair.Key);
		}
	}

	PreUndoMaterialOverrideState = FCharacterMaterialOverrideState();
	PreUndoParameterStates.Reset();

	// Undoing a commit changes what the last auto bake was made from, the same as committing it did.
	if (bAutoBake)
	{
		bRebakeRequested = true;
	}

	ApplyToTargets();
}

#undef LOCTEXT_NAMESPACE
