// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Algo/AnyOf.h"
#include "ComponentRecreateRenderStateContext.h"
#include "Components/PrimitiveComponent.h"
#include "MaterialShared.h"
#include "MaterialSharedPrivate.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialLateRecompileQueue.h"
#include "Materials/MaterialUpdateContext.h"
#include "UObject/UObjectIterator.h"
#include "UObject/WeakObjectPtr.h"

#if WITH_EDITOR

void RecompileSpecialEngineMaterialsForLateTypes()
{
	check(IsInGameThread());
	TArray<UMaterial*> Materials;
	for (TObjectIterator<UMaterial> It; It; ++It)
	{
		if (It->bUsedAsSpecialEngineMaterial)
		{
			Materials.Add(*It);
		}
	}
	const double StartSeconds = FPlatformTime::Seconds();
	FMaterialUpdateContext UpdateContext;
	for (UMaterial* Material : Materials)
	{
		Material->ForceRecompileForRendering();
		UpdateContext.AddMaterial(Material);
	}
	for (UMaterial* Material : Materials)
	{
		for (int32 PlatformIndex = 0; PlatformIndex < SP_NumPlatforms; ++PlatformIndex)
		{
			if (FMaterialResource* Resource = Material->GetMaterialResource(EShaderPlatform(PlatformIndex)))
			{
				Resource->FinishCompilation();
			}
		}
	}
	UE_LOGF(LogMaterial, Display, "Late shader registration: recompiled %d special engine material(s), %.1f ms",
		Materials.Num(), (FPlatformTime::Seconds() - StartSeconds) * 1000.0);
}

int32 ProcessLateShaderMaterialRecompiles()
{
	check(IsInGameThread());
	const TArray<FWeakObjectPtr> Queue = TakeLateShaderMaterialRecompiles();

	TArray<UMaterialInterface*> Materials;
	TSet<UMaterialInterface*> UniqueMaterials;
	bool bAnySpecialEngineMaterial = false;
	for (const FWeakObjectPtr& Weak : Queue)
	{
		UMaterialInterface* MaterialInterface = Cast<UMaterialInterface>(Weak.Get());
		// A batch reset between queueing and now lets a material be queued twice.
		bool bAlreadyAdded = true;
		if (MaterialInterface)
		{
			UniqueMaterials.Add(MaterialInterface, &bAlreadyAdded);
		}
		if (!bAlreadyAdded)
		{
			Materials.Add(MaterialInterface);
			const UMaterial* BaseMaterial = MaterialInterface->GetMaterial();
			bAnySpecialEngineMaterial |= BaseMaterial && BaseMaterial->bUsedAsSpecialEngineMaterial;
		}
	}
	if (Materials.IsEmpty())
	{
		return 0;
	}

	const double StartSeconds = FPlatformTime::Seconds();
	int32 NumComponents = 0;
	if (bAnySpecialEngineMaterial)
	{
		// Any cached draw command may use the default materials' shaders (depth prepass, shadows, fallbacks).
		FMaterialUpdateContext UpdateContext;
		for (UMaterialInterface* MaterialInterface : Materials)
		{
			MaterialInterface->ForceRecompileForRendering();
			UpdateContext.AddMaterialInterface(MaterialInterface);
		}
	}
	else
	{
		TSet<const UMaterialInterface*> Recompiled(Materials);
		TArray<UActorComponent*> Components;
		TArray<UMaterialInterface*> UsedMaterials;
		for (TObjectIterator<UPrimitiveComponent> It; It; ++It)
		{
			if (!It->IsRegistered() || !It->IsRenderStateCreated())
			{
				continue;
			}
			UsedMaterials.Reset();
			It->GetUsedMaterials(UsedMaterials);
			const bool bUsesRecompiled = Algo::AnyOf(UsedMaterials, [&Recompiled](const UMaterialInterface* Used)
			{
				for (const UMaterialInterface* Ancestor = Used; Ancestor; Ancestor = Ancestor->IsA<UMaterialInstance>() ? static_cast<const UMaterialInstance*>(Ancestor)->Parent.Get() : nullptr)
				{
					if (Recompiled.Contains(Ancestor))
					{
						return true;
					}
				}
				return false;
			});
			if (bUsesRecompiled)
			{
				Components.Add(*It);
			}
		}
		NumComponents = Components.Num();
		FGlobalComponentRecreateRenderStateContext RecreateContext(Components);
		FMaterialUpdateContext UpdateContext(FMaterialUpdateContext::EOptions::SyncWithRenderingThread);
		for (UMaterialInterface* MaterialInterface : Materials)
		{
			MaterialInterface->ForceRecompileForRendering();
			UpdateContext.AddMaterialInterface(MaterialInterface);
		}
	}
	UE_LOGF(LogMaterial, Display, "Late shader registration: recompiled %d material(s) whose shader maps predate late types, %.1f ms (%ls)",
		Materials.Num(), (FPlatformTime::Seconds() - StartSeconds) * 1000.0,
		bAnySpecialEngineMaterial ? TEXT("includes a special engine material: all render state recreated")
			: *FString::Printf(TEXT("render state recreated for %d component(s) using them"), NumComponents));
	return Materials.Num();
}

#endif // WITH_EDITOR
