// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MetaHumanGeometryExportTool.h"

#include "Engine/SkeletalMesh.h"
#include "Engine/SkinnedAssetCommon.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/NotNull.h"
#include "MetaHumanCharacterPaletteUnpackHelpers.h"
#include "MetaHumanSkeletalMeshEditTool.h"
#include "MetaHumanTechEditToolsLog.h"
#include "Tools/MaterialEditing/CharacterMaterialEditConfig.h"
#include "Tools/MaterialEditing/CharacterMaterialEditTool.h"
#include "UObject/StrongObjectPtr.h"

namespace
{
	/**
	 * Keep material-config and preview mesh keys consistent so material application finds its targets.
	 */
	static const FName ExportFaceMaterialMeshKey(TEXT("Face"));
	static const FName ExportBodyMaterialMeshKey(TEXT("Body"));

	/** Parameter mappings write directly to slot MIDs, so detach shared preview instances before applying. */
	static bool IsolateDynamicMaterials(TNotNull<USkeletalMesh*> InMesh)
	{
		TMap<UMaterialInstanceDynamic*, UMaterialInstanceDynamic*> Copies;
		bool bSucceeded = true;
		for (FSkeletalMaterial& MaterialSlot : InMesh->GetMaterials())
		{
			UMaterialInstanceDynamic* DynamicMaterial = Cast<UMaterialInstanceDynamic>(MaterialSlot.MaterialInterface);
			if (!DynamicMaterial || DynamicMaterial->IsIn(InMesh))
			{
				continue;
			}

			UMaterialInstanceDynamic*& Copy = Copies.FindOrAdd(DynamicMaterial);
			if (!Copy)
			{
				Copy = DuplicateObject(DynamicMaterial, GetTransientPackage(),
					MakeUniqueObjectName(GetTransientPackage(), DynamicMaterial->GetClass(), TEXT("SolvedMaterial")));
				if (IsValid(Copy))
				{
					Copy->SetFlags(RF_Transient);
				}
			}
			if (IsValid(Copy))
			{
				MaterialSlot.MaterialInterface = Copy;
			}
			else
			{
				UE_LOGF(LogMetaHumanTechEditTools, Warning,
					"Using the default material for slot '%ls' of '%ls': its preview material could not be copied",
					*MaterialSlot.MaterialSlotName.ToString(), *InMesh->GetName());
				MaterialSlot.MaterialInterface = UMaterial::GetDefaultMaterial(MD_Surface);
				bSucceeded = false;
			}
		}
		return bSucceeded;
	}

	/**
	 * Converts transient-tool dynamic materials into mesh-owned constants that can be saved.
	 */
	static bool ConvertDynamicMaterialsToConstants(USkeletalMesh* InMesh)
	{
		if (!IsValid(InMesh))
		{
			return true;
		}
		bool bSucceeded = true;
		TMap<const UMaterialInstanceDynamic*, UMaterialInstanceConstant*> ConvertedMaterials;

		TArray<FSkeletalMaterial> Materials = InMesh->GetMaterials();
		for (FSkeletalMaterial& MaterialSlot : Materials)
		{
			const UMaterialInstanceDynamic* DynamicMaterial = Cast<UMaterialInstanceDynamic>(MaterialSlot.MaterialInterface);
			if (!DynamicMaterial)
			{
				continue;
			}

			// CreateMaterialInstanceCopy would assert without a parent. A dynamic instance cannot be
			// saved on an exported mesh, so replace it with a persistent fallback.
			if (!DynamicMaterial->Parent)
			{
				UE_LOGF(LogMetaHumanTechEditTools, Warning,
					"Using the default material for slot '%ls' of '%ls': its dynamic material instance has no parent material",
					*MaterialSlot.MaterialSlotName.ToString(), *InMesh->GetName());
				MaterialSlot.MaterialInterface = UMaterial::GetDefaultMaterial(MD_Surface);
				bSucceeded = false;
				continue;
			}

			// Outered to the mesh, so the constant is written into the mesh's own package when saved.
			// Copies only the parameters that differ from the parent, which is why the shared
			// helper is used rather than the engine's flattening equivalent.
			UMaterialInstanceConstant*& ConstantMaterial = ConvertedMaterials.FindOrAdd(DynamicMaterial);
			if (!ConstantMaterial)
			{
				ConstantMaterial = UE::MetaHuman::PaletteUnpackHelpers::CreateMaterialInstanceCopy(DynamicMaterial, InMesh);
			}
			if (IsValid(ConstantMaterial))
			{
				MaterialSlot.MaterialInterface = ConstantMaterial;
			}
			else
			{
				UE_LOGF(LogMetaHumanTechEditTools, Warning,
					"Using the default material for slot '%ls' of '%ls': its dynamic material could not be converted",
					*MaterialSlot.MaterialSlotName.ToString(), *InMesh->GetName());
				MaterialSlot.MaterialInterface = UMaterial::GetDefaultMaterial(MD_Surface);
				bSucceeded = false;
			}
		}

		InMesh->SetMaterials(Materials);

		return bSucceeded;
	}
}

bool UMetaHumanGeometryExportTool::ApplySolvedMeshMaterials(
	const FMetaHumanGeometryExportInput& InInput,
	const FMetaHumanSkelMeshToolMeshTargets& InMeshTargets,
	FName InAppearanceKey,
	TArray<FCharacterMaterialMeshSlot>* OutSlotsWithoutDirectWrites) const
{
	if (OutSlotsWithoutDirectWrites)
	{
		OutSlotsWithoutDirectWrites->Reset();
	}

	TMap<FName, USkeletalMesh*> MeshesByName;
	if (IsValid(InMeshTargets.FaceMesh))
	{
		MeshesByName.Add(ExportFaceMaterialMeshKey, InMeshTargets.FaceMesh);
	}
	if (IsValid(InMeshTargets.BodyMesh))
	{
		MeshesByName.Add(ExportBodyMaterialMeshKey, InMeshTargets.BodyMesh);
	}
	if (MeshesByName.IsEmpty())
	{
		return false;
	}
	const auto ConvertRemainingDynamicMaterials = [&MeshesByName]()
	{
		bool bConverted = true;
		for (const TPair<FName, USkeletalMesh*>& MeshPair : MeshesByName)
		{
			bConverted &= ConvertDynamicMaterialsToConstants(MeshPair.Value);
		}
		return bConverted;
	};

	UCharacterMaterialEditConfigSet* ConfigSet = InInput.MaterialEditConfigSet.Get();
	if (!IsValid(ConfigSet))
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error,
			"Preparing materials for '%ls': no material-edit config set was supplied",
			*InInput.CharacterName);
		ConvertRemainingDynamicMaterials();
		return false;
	}
	FName EffectiveAppearance = InAppearanceKey.IsNone()
		? ConfigSet->DefaultAppearance : InAppearanceKey;
	if (!IsValid(ConfigSet->FindAppearance(EffectiveAppearance)))
	{
		if (!InAppearanceKey.IsNone() && IsValid(ConfigSet->FindAppearance(ConfigSet->DefaultAppearance)))
		{
			UE_LOGF(LogMetaHumanTechEditTools, Warning,
				"Preparing materials for '%ls': appearance '%ls' is unavailable; using default appearance '%ls'",
				*InInput.CharacterName, *InAppearanceKey.ToString(), *ConfigSet->DefaultAppearance.ToString());
			EffectiveAppearance = ConfigSet->DefaultAppearance;
		}
		else
		{
			UE_LOGF(LogMetaHumanTechEditTools, Error,
				"Preparing materials for '%ls': appearance '%ls' and the default appearance are unavailable",
				*InInput.CharacterName, *EffectiveAppearance.ToString());
			ConvertRemainingDynamicMaterials();
			return false;
		}
	}

	// The solved meshes may share the editor's preview MIDs. Copy them before applying, so the parameter
	// mappings never write into live instances. Copies stay transient; the exporter also excludes
	// preexisting mesh-owned MIDs from saving.
	bool bMaterialsIsolated = true;
	for (const TPair<FName, USkeletalMesh*>& MeshPair : MeshesByName)
	{
		bMaterialsIsolated &= IsolateDynamicMaterials(MeshPair.Value);
	}

	// Seed the resolved appearance (the tool only falls back for an unset key, not a stale one), the overrides
	// and every config's committed parameters.
	UCharacterMaterialEditTool::FInitParams InitParams;
	InitParams.ConfigSet = ConfigSet;
	InitParams.InitialAppearanceState.ActiveAppearanceName = EffectiveAppearance;
	InitParams.InitialMaterialOverrideState = InInput.MaterialOverrideState;

	bool bSavedMaterialEditsApplied = true;
	for (const FMetaHumanGeometryExportMaterialState& MaterialState : InInput.MaterialStates)
	{
		const FName MaterialToolName = MaterialState.ToolName;
		const FInstancedPropertyBag& PersistedBag = MaterialState.State;
		const UCharacterMaterialEditConfig* MaterialConfig = ConfigSet->FindConfig(MaterialToolName);
		if (!IsValid(MaterialConfig))
		{
			if (PersistedBag.GetPropertyBagStruct())
			{
				UE_LOGF(LogMetaHumanTechEditTools, Error,
					"Could not apply saved '%ls' material state for '%ls': no material-edit config is registered",
					*MaterialToolName.ToString(), *InInput.CharacterName);
				bSavedMaterialEditsApplied = false;
			}
			else
			{
				UE_LOGF(LogMetaHumanTechEditTools, Warning,
					"Preparing '%ls' without '%ls' material edits: no material-edit config is registered",
					*InInput.CharacterName, *MaterialToolName.ToString());
			}
			continue;
		}

		// Seed from the committed input snapshot, or the config's schema defaults when no state was supplied.
		const FInstancedPropertyBag& SeedBag =
			PersistedBag.GetPropertyBagStruct() ? PersistedBag : MaterialConfig->CustomPropertiesStruct;

		FInstancedStruct& InitialState = InitParams.InitialParameterStates.Add(MaterialToolName);
		InitialState.InitializeAs(SeedBag.GetPropertyBagStruct(), SeedBag.GetValue().GetMemory());
	}

	// A throwaway tool, as with the mesh solver: it applies the input snapshot without registration or
	// transactions. Attaching the meshes is what applies the appearance, overrides and parameters.
	const TStrongObjectPtr<UCharacterMaterialEditTool> MaterialEditTool(NewObject<UCharacterMaterialEditTool>(GetTransientPackage()));
	MaterialEditTool->Initialize(InitParams);
	MaterialEditTool->SetTargetMeshes(MeshesByName);
	if (OutSlotsWithoutDirectWrites)
	{
		// Asked of the tool rather than worked out from the restrictions, so the answer stays the preview's: a restricted slot
		// whose MID it withholds takes no direct writes. Only now, while the slots still hold the MIDs.
		for (const FCharacterMaterialSlotRestriction& Restriction : MaterialEditTool->GetOverrideRestrictions())
		{
			if (MaterialEditTool->GetSlotMaterialInstances(Restriction.Slot).IsEmpty())
			{
				OutSlotsWithoutDirectWrites->AddUnique(Restriction.Slot);
			}
		}
	}

	// Slots can now hold tool-owned or transient copied dynamic instances. Freeze each one into a
	// constant the mesh owns, while the meshes still carry them.
	const bool bMaterialsConverted = ConvertRemainingDynamicMaterials();

	// A mesh the tool could not attach received no appearance, overrides or parameters.
	const bool bSucceeded = (InAppearanceKey.IsNone() || EffectiveAppearance == InAppearanceKey)
		&& MaterialEditTool->AreAllTargetMeshesAttached()
		&& MaterialEditTool->DidMaterialOverridesApplySuccessfully()
		&& bMaterialsIsolated && bSavedMaterialEditsApplied && bMaterialsConverted;
	if (bSucceeded)
	{
		UE_LOGF(LogMetaHumanTechEditTools, Display,
			"Applied appearance '%ls' and converted the material instances for '%ls'",
			*EffectiveAppearance.ToString(), *InInput.CharacterName);
	}
	else
	{
		UE_LOGF(LogMetaHumanTechEditTools, Error,
			"Material preparation for '%ls' with appearance '%ls' was incomplete",
			*InInput.CharacterName, *EffectiveAppearance.ToString());
	}
	return bSucceeded;
}
