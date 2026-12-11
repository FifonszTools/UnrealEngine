// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Core/CascadeConvMaterialConversion.h"

#include "AssetToolsModule.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Factories/MaterialInstanceConstantFactoryNew.h"
#include "IAssetTools.h"
#include "MaterialEditingLibrary.h"
#include "EditorSupportDelegates.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialInstanceBuildData.h"
#include "Materials/MaterialInstanceConstant.h"
#include "NiagaraMeshRendererProperties.h"
#include "NiagaraRibbonRendererProperties.h"
#include "NiagaraSpriteRendererProperties.h"
#include "Engine/StaticMesh.h"
#include "StaticMeshResources.h"
#include "Misc/PackageName.h"

namespace
{
	struct FMaterialUse
	{
		UMaterialInterface* Source = nullptr;
		EMaterialUsage Usage = MATUSAGE_NiagaraSprites;
		const CascadeConvMaterials::FRendererInput* Input = nullptr;
		TFunction<void(UMaterialInterface*)> Replace;
	};

	void LogFailure(CascadeConvMaterials::FResult& Result, const CascadeConvMaterials::FRendererInput& Input, const FString& Message)
	{
		Result.bSuccess = false;
		Input.Log(Message, ENiagaraMessageSeverity::Error);
	}

	void AddUse(TArray<FMaterialUse>& Uses, UMaterialInterface* Source, EMaterialUsage Usage,
		const CascadeConvMaterials::FRendererInput& Input, TFunction<void(UMaterialInterface*)> Replace)
	{
		if (Source != nullptr)
		{
			Uses.Add({ Source, Usage, &Input, MoveTemp(Replace) });
		}
	}

	FString UsageName(EMaterialUsage Usage)
	{
		switch (Usage)
		{
		case MATUSAGE_NiagaraSprites: return TEXT("Niagara Sprites");
		case MATUSAGE_NiagaraRibbons: return TEXT("Niagara Ribbons");
		case MATUSAGE_NiagaraMeshParticles: return TEXT("Niagara Mesh Particles");
		default: return TEXT("Unknown Niagara usage");
		}
	}

	void ApplyInstanceOverrides(UMaterialInstanceConstant* Instance, const FMaterialInstanceBasePropertyOverrides& Overrides)
	{
		{
			FMaterialInstanceParameterUpdateContext UpdateContext(Instance);
			UpdateContext.SetBasePropertyOverrides(Overrides);
		}
		Instance->MarkPackageDirty();
		if (UMaterial* Base = Instance->GetMaterial())
		{
			UMaterialEditingLibrary::RebuildMaterialInstanceEditors(Base);
		}
	}

	void ApplyBaseUsages(UMaterial* Base, TConstArrayView<EMaterialUsage> Usages, TConstArrayView<bool> Values)
	{
		check(Usages.Num() == Values.Num());
		TArray<int32> ChangedIndices;
		for (int32 Index = 0; Index < Usages.Num(); ++Index)
		{
			if (Base->GetUsageByFlag(Usages[Index]) != Values[Index])
			{
				ChangedIndices.Add(Index);
			}
		}
		if (ChangedIndices.IsEmpty())
		{
			return;
		}
		// Stage all but the last flag so the native setter performs one update for the whole batch.
		// RecompileMaterials also rebuilds streaming data and collects our temporary conversion contexts.
		const int32 LastIndex = ChangedIndices.Pop();
		for (int32 Index : ChangedIndices)
		{
			Base->SetUsageByFlag(Usages[Index], Values[Index]);
		}
		UMaterialEditingLibrary::SetBaseMaterialUsage(Base, Usages[LastIndex], Values[LastIndex]);
		for (int32 Index : ChangedIndices)
		{
			FEditorSupportDelegates::MaterialUsageFlagsChanged.Broadcast(Base, Usages[Index]);
		}
	}

	bool HasEffectiveUsage(UMaterialInterface* Material, EMaterialUsage Usage)
	{
		bool bHasUsage = false;
		Material->NeedsSetMaterialUsage_Concurrent(bHasUsage, Usage);
		return bHasUsage;
	}

	void CollectMeshUses(UNiagaraMeshRendererProperties* Renderer, const CascadeConvMaterials::FRendererInput& Input,
		TArray<FMaterialUse>& Uses, CascadeConvMaterials::FResult& Result)
	{
		if (!Renderer->MICOverrideMaterials.IsEmpty())
		{
			LogFailure(Result, Input, TEXT("Material policy cannot resolve pre-existing mesh MIC replacement mappings."));
			return;
		}
		if (Renderer->MeshesBinding.ResolvedParameter.IsValid())
		{
			LogFailure(Result, Input, TEXT("Material policy cannot resolve a runtime mesh-array binding."));
			return;
		}

		TMap<int32, UMaterialInterface*> SlotMaterials;
		TSet<int32> ConflictingSlots;
		TSet<int32> BoundSlots;
		for (const FNiagaraMeshRendererMeshProperties& MeshProperties : Renderer->Meshes)
		{
			if (MeshProperties.MeshParameterBinding.ResolvedParameter.IsValid())
			{
				LogFailure(Result, Input, TEXT("Material policy cannot resolve a runtime mesh binding."));
				continue;
			}
			UStaticMesh* Mesh = MeshProperties.Mesh;
			if (Mesh == nullptr)
			{
				continue;
			}
			const FStaticMeshRenderData* RenderData = Mesh->GetRenderData();
			if (RenderData == nullptr)
			{
				LogFailure(Result, Input, FString::Printf(TEXT("Material policy cannot inspect mesh sections in %s."), *Mesh->GetPathName()));
				continue;
			}
			for (const FStaticMeshLODResources& LOD : RenderData->LODResources)
			{
				for (const FStaticMeshSection& Section : LOD.Sections)
				{
					const int32 Slot = Section.MaterialIndex;
					if (Slot < 0)
					{
						continue;
					}
					UMaterialInterface* Material = Mesh->GetMaterial(Slot);
					if (Material == nullptr)
					{
						Material = UMaterial::GetDefaultMaterial(MD_Surface);
					}
					if (Renderer->bOverrideMaterials && Renderer->OverrideMaterials.IsValidIndex(Slot))
					{
						const FNiagaraMeshMaterialOverride& Override = Renderer->OverrideMaterials[Slot];
						if (Override.UserParamBinding.Parameter.IsValid())
						{
							if (!BoundSlots.Contains(Slot))
							{
								LogFailure(Result, Input, FString::Printf(TEXT("Material policy cannot resolve runtime material binding at mesh slot %d."), Slot));
								BoundSlots.Add(Slot);
							}
							continue;
						}
						if (Override.ExplicitMat != nullptr)
						{
							Material = Override.ExplicitMat;
						}
					}
					if (UMaterialInterface** Previous = SlotMaterials.Find(Slot))
					{
						if (*Previous != Material)
						{
							if (!ConflictingSlots.Contains(Slot))
							{
								LogFailure(Result, Input, FString::Printf(TEXT("Material policy cannot represent different mesh materials at shared slot %d."), Slot));
								ConflictingSlots.Add(Slot);
							}
						}
					}
					else
					{
						SlotMaterials.Add(Slot, Material);
					}
				}
			}
		}

		for (const TPair<int32, UMaterialInterface*>& SlotMaterial : SlotMaterials)
		{
			const int32 Slot = SlotMaterial.Key;
			if (ConflictingSlots.Contains(Slot))
			{
				continue;
			}
			AddUse(Uses, SlotMaterial.Value, MATUSAGE_NiagaraMeshParticles, Input,
				[Renderer, Slot](UMaterialInterface* Replacement)
				{
					if (!Renderer->bOverrideMaterials)
					{
						Renderer->OverrideMaterials.Reset();
						Renderer->bOverrideMaterials = true;
					}
					if (Renderer->OverrideMaterials.Num() <= Slot)
					{
						Renderer->OverrideMaterials.SetNum(Slot + 1);
					}
					Renderer->OverrideMaterials[Slot].ExplicitMat = Replacement;
				});
		}
	}
}

CascadeConvMaterials::FResult CascadeConvMaterials::Resolve(TConstArrayView<FRendererInput> Inputs,
	ECascadeConvMaterialUsagePolicy Policy, const FString& DestinationFolder)
{
	FResult Result;
	TArray<FMaterialUse> Uses;
	for (const FRendererInput& Input : Inputs)
	{
		if (UNiagaraSpriteRendererProperties* Sprite = Cast<UNiagaraSpriteRendererProperties>(Input.Renderer))
		{
			if (Sprite->MaterialUserParamBinding.Parameter.IsValid())
			{
				LogFailure(Result, Input, TEXT("Material policy cannot resolve a runtime sprite material binding."));
			}
			else
			{
				AddUse(Uses, Sprite->Material, MATUSAGE_NiagaraSprites, Input,
					[Sprite](UMaterialInterface* Replacement) { Sprite->Material = Replacement; });
			}
		}
		else if (UNiagaraRibbonRendererProperties* Ribbon = Cast<UNiagaraRibbonRendererProperties>(Input.Renderer))
		{
			if (Ribbon->MaterialUserParamBinding.Parameter.IsValid())
			{
				LogFailure(Result, Input, TEXT("Material policy cannot resolve a runtime ribbon material binding."));
			}
			else
			{
				AddUse(Uses, Ribbon->Material, MATUSAGE_NiagaraRibbons, Input,
						[Ribbon](UMaterialInterface* Replacement) { Ribbon->Material = Replacement; });
			}
		}
		else if (UNiagaraMeshRendererProperties* Mesh = Cast<UNiagaraMeshRendererProperties>(Input.Renderer))
		{
			CollectMeshUses(Mesh, Input, Uses, Result);
		}
	}

	TMap<UMaterialInterface*, TArray<EMaterialUsage>> Requirements;
	for (const FMaterialUse& Use : Uses)
	{
		Requirements.FindOrAdd(Use.Source).AddUnique(Use.Usage);
	}

	TMap<UMaterialInterface*, UMaterialInterface*> Replacements;
	IAssetTools* AssetTools = nullptr;
	for (const TPair<UMaterialInterface*, TArray<EMaterialUsage>>& Requirement : Requirements)
	{
		UMaterialInterface* Source = Requirement.Key;
		if (Source == nullptr)
		{
			continue;
		}
		TArray<EMaterialUsage> Missing;
		for (EMaterialUsage Usage : Requirement.Value)
		{
			if (!HasEffectiveUsage(Source, Usage))
			{
				Missing.Add(Usage);
			}
		}
		if (Missing.IsEmpty())
		{
			continue;
		}
		UMaterial* BaseMaterial = Source->GetMaterial();
		if (BaseMaterial == nullptr ||
			(BaseMaterial->MaterialDomain != MD_Surface && BaseMaterial->MaterialDomain != MD_DeferredDecal &&
			 BaseMaterial->MaterialDomain != MD_UI && BaseMaterial->MaterialDomain != MD_Volume) ||
			(Requirement.Value.Contains(MATUSAGE_NiagaraMeshParticles) && BaseMaterial->MaterialDomain == MD_Volume))
		{
			for (const FMaterialUse& Use : Uses)
			{
				if (Use.Source == Source && Missing.Contains(Use.Usage))
				{
					LogFailure(Result, *Use.Input, FString::Printf(TEXT("Material %s has a domain unsupported by %s rendering."), *Source->GetPathName(), *UsageName(Use.Usage)));
				}
			}
			continue;
		}
		if (Policy == ECascadeConvMaterialUsagePolicy::Preserve)
		{
			for (const FMaterialUse& Use : Uses)
			{
				if (Use.Source == Source && Missing.Contains(Use.Usage))
				{
					LogFailure(Result, *Use.Input, FString::Printf(TEXT("Material %s lacks %s usage (preserve policy)."), *Source->GetPathName(), *UsageName(Use.Usage)));
				}
			}
			continue;
		}

		UMaterialInterface* Target = Source;
		if (Policy == ECascadeConvMaterialUsagePolicy::CreateCopies)
		{
			UMaterial* BaseSource = Cast<UMaterial>(Source);
			UMaterialInstanceConstant* InstanceSource = Cast<UMaterialInstanceConstant>(Source);
			if (BaseSource == nullptr && InstanceSource == nullptr)
			{
				Target = nullptr;
			}
			else
			{
				if (AssetTools == nullptr)
				{
					AssetTools = &FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get();
				}
				FString PackageName;
				FString AssetName;
				AssetTools->CreateUniqueAssetName(DestinationFolder / (Source->GetName() + TEXT("_Niagara")), TEXT(""), PackageName, AssetName);
				UMaterialInterface* CandidateParent = BaseSource != nullptr ? static_cast<UMaterialInterface*>(BaseSource) : InstanceSource->Parent.Get();
				// The restrictive-permutation check skips GetTransientPackage(), so use a temporary package without reserving the asset's destination name.
				const FString ProbePackageName = TEXT("/Temp/CascadeConvProbe_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
				UMaterialInstanceConstant* Probe = NewObject<UMaterialInstanceConstant>(CreatePackage(*ProbePackageName), NAME_None, RF_Transient);
				if (!Probe->GetPartial<FMaterialInstanceBuildData>().IsStaticPermutationAllowedForCandidateParent(CandidateParent))
				{
					Target = nullptr;
				}
				else if (BaseSource != nullptr)
				{
					UMaterialInstanceConstantFactoryNew* Factory = NewObject<UMaterialInstanceConstantFactoryNew>();
					Factory->InitialParent = BaseSource;
					Target = Cast<UMaterialInstanceConstant>(AssetTools->CreateAsset(AssetName, FPackageName::GetLongPackagePath(PackageName), UMaterialInstanceConstant::StaticClass(), Factory));
				}
				else
				{
					UMaterialInstanceConstant* Copy = DuplicateObject<UMaterialInstanceConstant>(InstanceSource, CreatePackage(*PackageName), FName(*AssetName));
					Copy->SetFlags(RF_Public | RF_Standalone | RF_Transactional);
					FAssetRegistryModule::AssetCreated(Copy);
					Copy->MarkPackageDirty();
					Target = Copy;
				}
			}
		}
		else if (Cast<UMaterial>(Source) == nullptr && Cast<UMaterialInstanceConstant>(Source) == nullptr)
		{
			Target = nullptr;
		}
		if (Policy == ECascadeConvMaterialUsagePolicy::UpdateExisting)
		{
			if (UMaterialInstanceConstant* ExistingInstance = Cast<UMaterialInstanceConstant>(Target))
			{
				if (!ExistingInstance->GetPartial<FMaterialInstanceBuildData>().IsStaticPermutationAllowedForCandidateParent(ExistingInstance->Parent))
				{
					Target = nullptr;
				}
			}
		}

		if (Target == nullptr)
		{
			for (const FMaterialUse& Use : Uses)
			{
				if (Use.Source == Source && Missing.Contains(Use.Usage))
				{
					LogFailure(Result, *Use.Input, FString::Printf(TEXT("Could not create or update a compatible material for %s (%s); source left unchanged."), *GetPathNameSafe(Source), *UsageName(Use.Usage)));
				}
			}
			continue;
		}

		UPackage* TargetPackage = Target->GetOutermost();
		const bool bWasDirty = TargetPackage->IsDirty();
		TArray<bool> OriginalBaseUsage;
		TOptional<FMaterialInstanceBasePropertyOverrides> OriginalInstanceOverrides;
		if (Target == Source)
		{
			Target->Modify();
			if (UMaterial* Base = Cast<UMaterial>(Target))
			{
				for (EMaterialUsage Usage : Missing)
				{
					OriginalBaseUsage.Add(Base->GetUsageByFlag(Usage));
				}
			}
			else if (UMaterialInstanceConstant* Instance = Cast<UMaterialInstanceConstant>(Target))
			{
				OriginalInstanceOverrides = Instance->BasePropertyOverrides;
			}
		}
		if (UMaterialInstanceConstant* Instance = Cast<UMaterialInstanceConstant>(Target))
		{
			FMaterialInstanceBasePropertyOverrides Overrides = Instance->BasePropertyOverrides;
			for (EMaterialUsage Usage : Missing)
			{
				Overrides.bOverride_UsageFlags |= 1u << Usage;
				Overrides.UsageFlags |= 1u << Usage;
			}
			ApplyInstanceOverrides(Instance, Overrides);
		}
		else if (UMaterial* Base = Cast<UMaterial>(Target))
		{
			TArray<bool> EnabledUsages;
			EnabledUsages.Init(true, Missing.Num());
			ApplyBaseUsages(Base, Missing, EnabledUsages);
		}
		bool bCompatible = true;
		for (EMaterialUsage Usage : Requirement.Value)
		{
			bCompatible &= HasEffectiveUsage(Target, Usage);
		}
		if (!bCompatible)
		{
			if (Target == Source)
			{
				if (UMaterial* Base = Cast<UMaterial>(Target))
				{
					ApplyBaseUsages(Base, Missing, OriginalBaseUsage);
				}
				else if (UMaterialInstanceConstant* Instance = Cast<UMaterialInstanceConstant>(Target))
				{
					ApplyInstanceOverrides(Instance, OriginalInstanceOverrides.GetValue());
				}
				TargetPackage->SetDirtyFlag(bWasDirty);
			}
			else
			{
				// Leave collection to ConvertSystem after its conversion contexts have been finalized.
				FAssetRegistryModule::AssetDeleted(Target);
				Target->ClearFlags(RF_Public | RF_Standalone);
				TargetPackage->SetDirtyFlag(false);
			}
			for (const FMaterialUse& Use : Uses)
			{
				if (Use.Source == Source && Missing.Contains(Use.Usage))
				{
					LogFailure(Result, *Use.Input, FString::Printf(TEXT("Material %s remains incompatible with %s after policy update; changes were rolled back."), *Source->GetPathName(), *UsageName(Use.Usage)));
				}
			}
			continue;
		}
		Result.ModifiedMaterialPackages.AddUnique(Target->GetOutermost()->GetName());
		FMaterialChange& Change = Result.MaterialChanges.AddDefaulted_GetRef();
		Change.MaterialPath = Target->GetPathName();
		Change.bCreated = Target != Source;
		for (EMaterialUsage Usage : Missing)
		{
			Change.AddedUsages.Add(UsageName(Usage));
		}
		if (Target != Source)
		{
			Replacements.Add(Source, Target);
		}
	}

	for (const FMaterialUse& Use : Uses)
	{
		if (UMaterialInterface** Replacement = Replacements.Find(Use.Source))
		{
			Use.Replace(*Replacement);
		}
	}
	return Result;
}
