// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Components/ActorComponent.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Engine/StaticMesh.h"
#include "Engine/TextureStreamingTypes.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GeometryCollection/GeometryCollectionComponent.h"
#include "GeometryCollection/GeometryCollectionEngineConversion.h"
#include "GeometryCollection/GeometryCollectionObject.h"
#include "MaterialShared.h"
#include "Materials/MaterialInterface.h"
#include "Misc/App.h"
#include "PrimitiveSceneProxy.h"
#include "RenderingThread.h"
#include "RenderUtils.h"
#include "SceneInterface.h"
#include "Scalability.h"
#include "StaticMeshCompiler.h"
#include "Tests/AutomationCommon.h"
#include "UObject/Package.h"
#include "UnrealEngine.h"

namespace UE::GeometryCollection::Tests::Private
{
	// Texel factors of the primitive gathers, per texture. Several entries for one texture keep the largest factor,
	// as the streamer does when it computes the wanted mip.
	static TMap<const UStreamableRenderAsset*, float> GetTexelFactorsPerTexture(const TArray<FStreamingRenderAssetPrimitiveInfo>& Infos)
	{
		TMap<const UStreamableRenderAsset*, float> Result;
		for (const FStreamingRenderAssetPrimitiveInfo& Info : Infos)
		{
			if (Info.RenderAsset && Info.TexelFactor > 0.f)
			{
				float& TexelFactor = Result.FindOrAdd(Info.RenderAsset, 0.f);
				TexelFactor = FMath::Max(TexelFactor, Info.TexelFactor);
			}
		}
		return Result;
	}
}

// -----------------------------------------------------------------------
// A Nanite geometry collection must report its material textures to the
// simple streamable asset manager (SSAM) with texel factors that match the
// component path (UPrimitiveComponent::GetStreamingRenderAssetInfo, used by
// the legacy streamer and by SSAM's game-thread fallback).
//
// UE-421595: FNaniteGeometryCollectionSceneProxy inherited proxy-side
// gathering from Nanite::FSceneProxyBase but never filled the material
// sections' LocalUVDensities (default 1) nor opted into the component scale,
// so SSAM registered its textures with a texel factor of about
// 1/SamplingScale instead of about the bounds radius: far too low mips.
//
// The proxy either leaves gathering to the component fallback, or gathers
// texel factors within a factor of 2 of the component path.
// -----------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGeometryCollectionNaniteStreamingTexelFactor,
	"System.Engine.Streaming.SSAM.GeometryCollection.NaniteTexelFactor",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FGeometryCollectionNaniteStreamingTexelFactor::RunTest(const FString& Parameters)
{
	using namespace UE::GeometryCollection::Tests::Private;

	if (!FApp::CanEverRender() || !UseNanite(GMaxRHIShaderPlatform))
	{
		AddInfo(TEXT("Skipped: Nanite is not supported by this RHI, so geometry collections don't use the Nanite proxy."));
		return true;
	}
	if (const IConsoleVariable* GeometryCollectionNaniteCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.GeometryCollection.Nanite")))
	{
		if (GeometryCollectionNaniteCVar->GetInt() == 0)
		{
			AddInfo(TEXT("Skipped: r.GeometryCollection.Nanite is 0, so geometry collections don't use the Nanite proxy."));
			return true;
		}
	}

	FTestWorldWrapper WorldWrapper;
	if (!TestTrue(TEXT("Test world created"), WorldWrapper.CreateTestWorld(EWorldType::Game)) || !WorldWrapper.BeginPlayInTestWorld())
	{
		return false;
	}
	UWorld* World = WorldWrapper.GetTestWorld();

	const EMaterialQualityLevel::Type QualityLevel = GetCachedScalabilityCVars().MaterialQualityLevel;
	const EShaderPlatform ShaderPlatform = GShaderPlatformForFeatureLevel[GMaxRHIFeatureLevel];

	UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	// Samples a texture parameter (a default engine texture) on UV0.
	UMaterialInterface* Material = LoadObject<UMaterialInterface>(nullptr, TEXT("/Engine/EngineMaterials/EmissiveTexturedMaterial.EmissiveTexturedMaterial"));
	if (!TestNotNull(TEXT("Engine cube mesh"), Mesh) || !TestNotNull(TEXT("Engine material sampling a texture"), Material))
	{
		return false;
	}
	FStaticMeshCompilingManager::Get().FinishCompilation({ Mesh });
	if (FMaterialResource* Resource = Material->GetMaterialResource(ShaderPlatform, QualityLevel))
	{
		Resource->FinishCompilation();
	}

	// A Nanite geometry collection without root proxy or custom renderer, so the component creates FNaniteGeometryCollectionSceneProxy.
	UGeometryCollection* Collection = NewObject<UGeometryCollection>(GetTransientPackage(), NAME_None, RF_Transient);
	const TArray<UMaterialInterface*> Materials = { Material };
	if (!TestTrue(TEXT("Cube appended to the geometry collection"), FGeometryCollectionEngineConversion::AppendStaticMesh(Mesh, Materials, FTransform::Identity, Collection, /*bReindexMaterials*/ true, /*bAddInternalMaterials*/ false)))
	{
		return false;
	}
	Collection->InitializeMaterials();
	Collection->EnableNanite = true;
	Collection->InvalidateCollection();
	Collection->RebuildRenderData();
	if (!TestTrue(TEXT("Geometry collection has Nanite render data"), Collection->HasNaniteData()))
	{
		return false;
	}

	AActor* Actor = World->SpawnActor<AActor>();
	UGeometryCollectionComponent* Component = NewObject<UGeometryCollectionComponent>(Actor);
	Component->SetSimulatePhysics(false);
	Component->SetRestCollection(Collection);
	Actor->SetRootComponent(Component);
	Component->RegisterComponent();

	// The proxy can be created late, once its PSOs are precached: wait for it with a time limit rather than a frame count.
	constexpr double ProxyWaitTimeoutSeconds = 30.0;
	const double ProxyWaitStart = FPlatformTime::Seconds();
	while (Component->GetSceneProxy() == nullptr && FPlatformTime::Seconds() - ProxyWaitStart < ProxyWaitTimeoutSeconds)
	{
		WorldWrapper.TickTestWorld();
		Component->MarkRenderStateDirty();
		UpdateAllPrimitiveSceneInfosForSingleComponent(Component);
		FlushRenderingCommands();
	}

	const FPrimitiveSceneProxy* Proxy = Component->GetSceneProxy();
	if (TestNotNull(TEXT("Geometry collection scene proxy"), Proxy) && TestTrue(TEXT("The geometry collection uses the Nanite proxy"), Proxy->IsNaniteMesh()))
	{
		// Component path, as SSAM's fallback queries it (no built texture streaming data for a transient asset).
		FStreamingTextureLevelContext LevelContext(QualityLevel, Component);
		LevelContext.SetForceNoUseBuiltData(true);
		TArray<FStreamingRenderAssetPrimitiveInfo> ComponentInfos;
		Component->GetStreamingRenderAssetInfo(LevelContext, ComponentInfos);
		const TMap<const UStreamableRenderAsset*, float> ComponentTexelFactors = GetTexelFactorsPerTexture(ComponentInfos);

		if (!Proxy->IsSupportingStreamableRenderAssetsGathering())
		{
			// SSAM registers the component through the game-thread fallback, which is the path above.
			TestTrue(TEXT("The component path reports the material texture"), ComponentTexelFactors.Num() > 0);
		}
		else if (!Material->GetCachedTexturesSamplingInfo().IsValid())
		{
			// The proxy gather reads the material texture sampling cache, which only exists when SSAM (or
			// r.Streaming.EnableTexturesSamplingStreamingCache) is enabled at startup.
			AddWarning(TEXT("The Nanite geometry collection proxy gathers its own streamable assets, but the material texture sampling cache is disabled: run with -dpcvars=s.StreamableAssets.UseSimpleStreamableAssetManager=1 to check its texel factors."));
		}
		else
		{
			TArray<FStreamingRenderAssetPrimitiveInfo> ProxyInfos;
			Proxy->GetStreamableRenderAssetInfo(Component->Bounds, ProxyInfos);
			const TMap<const UStreamableRenderAsset*, float> ProxyTexelFactors = GetTexelFactorsPerTexture(ProxyInfos);

			TestTrue(TEXT("The proxy gather reports the material texture"), ProxyTexelFactors.Num() > 0);
			for (const TPair<const UStreamableRenderAsset*, float>& ProxyEntry : ProxyTexelFactors)
			{
				const float* ComponentTexelFactor = ComponentTexelFactors.Find(ProxyEntry.Key);
				if (!TestNotNull(*FString::Printf(TEXT("The component path also reports %s"), *GetNameSafe(ProxyEntry.Key)), ComponentTexelFactor))
				{
					continue;
				}
				const float Ratio = ProxyEntry.Value / *ComponentTexelFactor;
				TestTrue(*FString::Printf(TEXT("Texel factor of %s: proxy %f, component %f (ratio %f, expected 0.5 to 2)"),
					*GetNameSafe(ProxyEntry.Key), ProxyEntry.Value, *ComponentTexelFactor, Ratio), Ratio >= 0.5f && Ratio <= 2.f);
			}
		}
	}

	Component->DestroyComponent();
	FlushRenderingCommands();
	WorldWrapper.DestroyTestWorld(/*bForceGarbageCollect*/ true);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
