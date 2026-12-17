// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/MaterialShaderJobs.h"

#if WITH_EDITOR
#include "Components/ComponentInterfaces.h"
#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialUpdateContext.h"
#include "ObjectCacheContext.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "UObject/UObjectIterator.h"
#endif

namespace UE::Materials
{

void SubmitRemainingShaderJobsForWorld(UWorld* World, EMaterialShaderPrecompileMode CompileMode)
{
#if WITH_EDITOR
	TRACE_CPUPROFILER_EVENT_SCOPE(UE::Materials::SubmitRemainingShaderJobsForWorld);

	TSet<UMaterialInterface*> MaterialsToCache;
	FObjectCacheContextScope ObjectCacheScope;

	for (IPrimitiveComponent* PrimitiveComponentInterface : ObjectCacheScope.GetContext().GetPrimitiveComponents())
	{
		if (World && PrimitiveComponentInterface->GetWorld() != World)
		{
			continue;
		}

		if (PrimitiveComponentInterface->IsRenderStateCreated())
		{
			TObjectCacheIterator<UMaterialInterface> UsedMaterials = ObjectCacheScope.GetContext().GetUsedMaterials(PrimitiveComponentInterface);
			for (UMaterialInterface* MaterialInterface : UsedMaterials)
			{
				if (MaterialInterface && !MaterialInterface->IsComplete())
				{
					MaterialsToCache.Add(MaterialInterface);
				}
			}
		}
	}

	// Add UI and PP Materials.
	for (TObjectIterator<UMaterialInterface> It(/*AdditionalExclusionFlags = */RF_ClassDefaultObject, /*InInternalExclusionFlags = */EInternalObjectFlags::Garbage); It; ++It)
	{
		UMaterial* Material = It->GetMaterial();
		if (Material &&
			(Material->IsUIMaterial() || Material->IsPostProcessMaterial()) &&
			!Material->IsComplete())
		{
			MaterialsToCache.Add(*It);
		}
	}

	if (MaterialsToCache.Num())
	{
		FMaterialUpdateContext UpdateContext(FMaterialUpdateContext::EOptions::SyncWithRenderingThread);
		for (UMaterialInterface* Material : MaterialsToCache)
		{
			UpdateContext.AddMaterialInterface(Material);
			Material->CacheShaders(CompileMode);
		}
	}
#endif
}

}
