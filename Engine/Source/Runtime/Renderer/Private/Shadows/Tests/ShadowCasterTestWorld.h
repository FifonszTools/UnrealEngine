// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Components/DirectionalLightComponent.h"
#include "Components/PointLightComponent.h"
#include "Components/RectLightComponent.h"
#include "Components/SpotLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "LightSceneInfo.h"
#include "Math/RandomStream.h"
#include "Misc/App.h"
#include "PrimitiveOctreeExtension.h"
#include "PrimitiveSceneInfo.h"
#include "RenderGraphBuilder.h"
#include "RenderingThread.h"
#include "ScenePrivate.h"
#include "Shadows/ShadowSceneExtension.h"
#include "StateStream/StateStreamGameInterface.h"
#include "StateStream/StateStreamPrimitiveUtils.h"
#include "StaticMeshResources.h"
#include "Tests/SceneSystemTestUtils.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#if WITH_EDITOR
#include "StaticMeshCompiler.h"
#endif

/** Test scaffolding: a transient world with a real renderer scene. Not shipped. */
namespace UE::Shadow::CasterTestWorld
{

inline double ElapsedMs(uint64 StartCycles)
{
	return FPlatformTime::ToMilliseconds64(FPlatformTime::Cycles64() - StartCycles);
}

template <typename LambdaType>
void RunOnRenderThread(LambdaType&& Lambda)
{
	ENQUEUE_RENDER_COMMAND(ShadowCasterTestWorld)([&Lambda](FRHICommandListImmediate& RHICmdList)
	{
		Lambda();
	});
	FlushRenderingCommands();
}

struct FPrimitiveDesc
{
	FVector Center = FVector::ZeroVector;
	FVector Extent = FVector(50.0);
	FRotator Rotation = FRotator::ZeroRotator;
	bool bMovable = false;
	bool bCastShadow = true;
	bool bCastCinematicShadow = false;
	bool bSelfShadowOnly = false;
	bool bCastInsetShadow = false;
	bool bCastVolumetricTranslucentShadow = false;
	/** Lighting channels 0..2 as bits; 0 makes the primitive invisible to every light. */
	uint8 LightingChannels = 1;
};

enum class ELightKind : uint8
{
	Point,
	Spot,
	Rect,
};

struct FLightDesc
{
	FVector Center = FVector::ZeroVector;
	FRotator Rotation = FRotator::ZeroRotator;
	float Radius = 1000.0f;
	ELightKind Kind = ELightKind::Point;
	EComponentMobility::Type Mobility = EComponentMobility::Movable;
	bool bCastShadows = true;
	bool bCinematicOnly = false;
	uint8 LightingChannels = 1;
	float OuterConeAngle = 40.0f;
};

/** Clustered layout: most content around cluster centers (towns, interiors), the rest spread uniformly. */
struct FSceneLayout
{
	FSceneLayout(int32 Seed, const FBox& InArea, int32 NumClusters, double InClusterRadius)
		: Random(Seed)
		, Area(InArea)
		, ClusterRadius(InClusterRadius)
	{
		Clusters.Reserve(NumClusters);
		for (int32 Index = 0; Index < NumClusters; ++Index)
		{
			Clusters.Add(UniformPoint());
		}
	}

	FVector UniformPoint()
	{
		return FVector(Random.FRandRange(Area.Min.X, Area.Max.X), Random.FRandRange(Area.Min.Y, Area.Max.Y), Random.FRandRange(Area.Min.Z, Area.Max.Z));
	}

	FVector ClusteredPoint()
	{
		if (Random.FRand() < 0.3f)
		{
			return UniformPoint();
		}

		const FVector& Cluster = Clusters[Random.RandHelper(Clusters.Num())];
		const FVector Offset(Random.FRandRange(-ClusterRadius, ClusterRadius), Random.FRandRange(-ClusterRadius, ClusterRadius), 0.0);
		return FVector(Cluster.X + Offset.X, Cluster.Y + Offset.Y, Random.FRandRange(Area.Min.Z, Area.Max.Z));
	}

	/** Props, buildings and a few large pieces; NonCasterFraction of them cast no shadow (lit only). */
	FPrimitiveDesc MakePrimitive(float MovableFraction, float NonCasterFraction = 0.0f)
	{
		const float SizePick = Random.FRand();
		double Size = 0.0;
		if (SizePick < 0.70f)
		{
			Size = Random.FRandRange(30.0, 300.0);
		}
		else if (SizePick < 0.95f)
		{
			Size = Random.FRandRange(300.0, 2000.0);
		}
		else
		{
			Size = Random.FRandRange(2000.0, 10000.0);
		}

		FPrimitiveDesc Desc;
		Desc.Extent = FVector(Size * Random.FRandRange(0.4, 1.0), Size * Random.FRandRange(0.4, 1.0), Size * Random.FRandRange(0.2, 1.0));
		Desc.Center = ClusteredPoint();
		Desc.bMovable = Random.FRand() < MovableFraction;
		Desc.bCastShadow = Random.FRand() >= NonCasterFraction;
		return Desc;
	}

	/** SpotFraction of the lights are spot lights pointing down-ish. */
	FLightDesc MakeLight(float MinRadius, float MaxRadius, float SpotFraction = 0.0f)
	{
		FLightDesc Desc;
		Desc.Center = ClusteredPoint();
		Desc.Radius = float(Random.FRandRange(MinRadius, MaxRadius));
		if (Random.FRand() < SpotFraction)
		{
			Desc.Kind = ELightKind::Spot;
			Desc.Rotation = FRotator(Random.FRandRange(-90.0, -20.0), Random.FRandRange(0.0, 360.0), 0.0);
			Desc.OuterConeAngle = float(Random.FRandRange(15.0, 60.0));
		}

		return Desc;
	}

	FVector Wander(const FVector& Position, double Step)
	{
		const FVector Offset(Random.FRandRange(-Step, Step), Random.FRandRange(-Step, Step), Random.FRandRange(-Step * 0.1, Step * 0.1));
		return ClampToArea(Position + Offset);
	}

	FVector ClampToArea(const FVector& Position) const
	{
		return FVector(FMath::Clamp(Position.X, Area.Min.X, Area.Max.X), FMath::Clamp(Position.Y, Area.Min.Y, Area.Max.Y), FMath::Clamp(Position.Z, Area.Min.Z, Area.Max.Z));
	}

	FRandomStream Random;
	FBox Area;
	double ClusterRadius;
	TArray<FVector> Clusters;
};

/**
 * A transient world with a real renderer scene, holding cube primitives and local lights spawned from descriptions.
 * The scene info getters must be called on the render thread.
 */
class FTestWorld
{
public:
	~FTestWorld()
	{
		// Components must leave the scene before it is released.
		auto DestroyAll = [](auto& Components)
		{
			for (auto& Component : Components)
			{
				if (Component.IsValid())
				{
					Component->DestroyComponent();
				}
			}

			Components.Reset();
		};
		DestroyAll(Lights);
		DestroyAll(DirectionalLights);
		DestroyAll(Primitives);
		if (LightOwner.IsValid())
		{
			LightOwner->Destroy();
			LightOwner.Reset();
		}

		FlushRenderingCommands();
		if (World)
		{
			World->CleanupWorld();
			if (World->Scene)
			{
				World->Scene->Release();
				World->Scene = nullptr;
			}

			FlushRenderingCommands();
		}
	}

	/** Empty on success, else why the world cannot be used. The scene uses the process's shading path (-FeatureLevelES31 for mobile). */
	FString Initialize()
	{
		if (!GIsRHIInitialized || !GDynamicRHI || GUsingNullRHI || !FApp::CanEverRender())
		{
			return TEXT("Needs a real renderer scene: run with a non-null RHI (e.g. -RenderOffscreen).");
		}

		Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
		if (!Cube)
		{
			return TEXT("/Engine/BasicShapes/Cube is not available.");
		}
#if WITH_EDITOR
		FStaticMeshCompilingManager::Get().FinishCompilation(MakeArrayView(&Cube, 1));
#endif
		// A freshly loaded (cooked) mesh initializes its render resources on the render thread; proxies are only created once they are.
		FlushRenderingCommands();
		if (!Cube->GetRenderData() || !Cube->GetRenderData()->IsInitialized())
		{
			return TEXT("/Engine/BasicShapes/Cube has no initialized render data.");
		}

		// A private package: cleaning up an editor world clears RF_Standalone on every object of its package.
		UPackage* Package = CreatePackage(nullptr);
		Package->SetFlags(RF_Transient);
		World.Reset(NewObject<UWorld>(Package, NAME_None, RF_Transient));
		// Outside the editor only game worlds render components (USceneComponent::ShouldRender).
		World->WorldType = GIsEditor ? EWorldType::EditorPreview : EWorldType::GamePreview;
		World->InitializeNewWorld(UWorld::InitializationValues()
			.AllowAudioPlayback(false)
			.CreatePhysicsScene(false)
			.CreateNavigation(false)
			.CreateAISystem(false)
			.ShouldSimulatePhysics(false)
			.CreateFXSystem(false)
			.SetTransactional(false));

		Scene = World->Scene ? World->Scene->GetRenderScene() : nullptr;
		if (!Scene)
		{
			return TEXT("The world has no renderer scene.");
		}

		// Light components report static lighting and static shadowing only when an actor owns them.
		LightOwner.Reset(World->SpawnActor<AActor>());
		return LightOwner ? FString() : FString(TEXT("Cannot spawn the light owner actor."));
	}

	int32 AddPrimitive(const FPrimitiveDesc& Desc)
	{
		// The cube is 100 units wide.
		TStrongObjectPtr<UStaticMeshComponent> Component(NewObject<UStaticMeshComponent>(World.Get(), NAME_None, RF_Transient));
		Component->SetMobility(Desc.bMovable ? EComponentMobility::Movable : EComponentMobility::Static);
		Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Component->SetCanEverAffectNavigation(false);
		Component->bDisallowNanite = true;

		Component->SetCastShadow(Desc.bCastShadow);
		Component->bCastCinematicShadow = Desc.bCastCinematicShadow;
		Component->bSelfShadowOnly = Desc.bSelfShadowOnly;
		Component->bCastInsetShadow = Desc.bCastInsetShadow;
		Component->bCastVolumetricTranslucentShadow = Desc.bCastVolumetricTranslucentShadow;

		Component->LightingChannels.bChannel0 = (Desc.LightingChannels & 1) != 0;
		Component->LightingChannels.bChannel1 = (Desc.LightingChannels & 2) != 0;
		Component->LightingChannels.bChannel2 = (Desc.LightingChannels & 4) != 0;

		Component->SetStaticMesh(Cube);
		Component->SetWorldTransform(FTransform(Desc.Rotation, Desc.Center, Desc.Extent / 50.0));
		Component->RegisterComponentWithWorld(World.Get());
		return Primitives.Add(MoveTemp(Component));
	}

	void RemovePrimitive(int32 Index)
	{
		Primitives[Index]->DestroyComponent();
		Primitives[Index].Reset();
	}

	void MovePrimitive(int32 Index, const FVector& Center)
	{
		UStaticMeshComponent* Component = Primitives[Index].Get();
		Component->SetWorldLocation(Center);
		Component->SendRenderTransform_Concurrent();
	}

	/** Moves the primitive's existing proxy, the way the scene moves primitives whose proxies are not recreated on a transform update. */
	void MovePrimitiveKeepingProxy(int32 Index, const FVector& Center)
	{
		UStaticMeshComponent* Component = Primitives[Index].Get();
		FTransform Transform = Component->GetComponentTransform();
		Transform.SetLocation(Center);
		Component->SetComponentToWorld(Transform);
		Component->UpdateBounds();

		UPrimitiveComponent* PrimitiveComponent = Component;
		UE::StateStream::Primitive::Private::PublishPrimitiveTransform(PrimitiveComponent);
	}

	int32 AddLight(const FLightDesc& Desc)
	{
		ULocalLightComponent* Light = nullptr;
		switch (Desc.Kind)
		{
		case ELightKind::Spot:
		{
			USpotLightComponent* Spot = NewObject<USpotLightComponent>(LightOwner.Get(), NAME_None, RF_Transient);
			Spot->SetOuterConeAngle(Desc.OuterConeAngle);
			Spot->SetInnerConeAngle(Desc.OuterConeAngle * 0.5f);
			Light = Spot;
			break;
		}
		case ELightKind::Rect:
			Light = NewObject<URectLightComponent>(LightOwner.Get(), NAME_None, RF_Transient);
			break;
		default:
			Light = NewObject<UPointLightComponent>(LightOwner.Get(), NAME_None, RF_Transient);
			break;
		}

		Light->SetMobility(Desc.Mobility);
		Light->SetCastShadows(Desc.bCastShadows);
		Light->bCastShadowsFromCinematicObjectsOnly = Desc.bCinematicOnly;

		Light->LightingChannels.bChannel0 = (Desc.LightingChannels & 1) != 0;
		Light->LightingChannels.bChannel1 = (Desc.LightingChannels & 2) != 0;
		Light->LightingChannels.bChannel2 = (Desc.LightingChannels & 4) != 0;

		Light->SetAttenuationRadius(Desc.Radius);
		Light->SetWorldLocationAndRotation(Desc.Center, Desc.Rotation);
		Light->RegisterComponentWithWorld(World.Get());
		return Lights.Add(TStrongObjectPtr<ULocalLightComponent>(Light));
	}

	void RemoveLight(int32 Index)
	{
		Lights[Index]->DestroyComponent();
		Lights[Index].Reset();
	}

	void MoveLight(int32 Index, const FVector& Center)
	{
		Lights[Index]->SetWorldLocation(Center);
	}

	void MoveLight(int32 Index, const FVector& Center, const FRotator& Rotation)
	{
		Lights[Index]->SetWorldLocationAndRotation(Center, Rotation);
	}

	int32 AddDirectionalLight(EComponentMobility::Type Mobility, bool bCastShadows = true, uint8 LightingChannels = 1)
	{
		TStrongObjectPtr<UDirectionalLightComponent> Light(NewObject<UDirectionalLightComponent>(LightOwner.Get(), NAME_None, RF_Transient));
		Light->SetMobility(Mobility);
		Light->SetCastShadows(bCastShadows);
		Light->LightingChannels.bChannel0 = (LightingChannels & 1) != 0;
		Light->LightingChannels.bChannel1 = (LightingChannels & 2) != 0;
		Light->LightingChannels.bChannel2 = (LightingChannels & 4) != 0;
		Light->SetWorldRotation(FRotator(-50.0, 30.0, 0.0));
		Light->RegisterComponentWithWorld(World.Get());
		return DirectionalLights.Add(MoveTemp(Light));
	}

	FLightSceneInfo* GetDirectionalLightSceneInfo(int32 Index) const
	{
		return DirectionalLights[Index].IsValid() ? UE::Renderer::Tests::FindLightSceneInfo(*Scene, DirectionalLights[Index]->GetLightComponentId()) : nullptr;
	}

	/** Processes all pending primitive and light changes; returns the render-thread time of the scene update, including pair maintenance. */
	double UpdateScene()
	{
		// Pushes the pending render transforms of moved components to the scene.
		World->SendAllEndOfFrameUpdates();

		double Milliseconds = 0.0;
		FScene* LocalScene = Scene;
		UE::RenderCommandPipe::FSyncScope SyncScope;
		ENQUEUE_SCENE_UPDATE(ShadowCasterTestWorldUpdate, LocalScene)([LocalScene, &Milliseconds](FRHICommandListImmediate& RHICmdList)
		{
			const uint64 StartCycles = FPlatformTime::Cycles64();
			{
				FRDGBuilder GraphBuilder(RHICmdList);
				SceneData::FSyncScope SceneDataSyncScope(SceneData::FDependencyManager::GetGlobal());
				LocalScene->UpdateAllPrimitiveSceneInfos(GraphBuilder, EUpdateAllPrimitiveSceneInfosAsyncOps::None);
				GraphBuilder.Execute();
			}

			Milliseconds = ElapsedMs(StartCycles);
		});
		FlushRenderingCommands();
		return Milliseconds;
	}

	/** Null when the primitive was destroyed or has no proxy. */
	FPrimitiveSceneInfo* GetSceneInfo(int32 Index) const
	{
		const FPrimitiveSceneProxy* Proxy = Primitives[Index].IsValid() ? Primitives[Index]->GetSceneProxy() : nullptr;
		return Proxy ? Proxy->GetPrimitiveSceneInfo() : nullptr;
	}

	FLightSceneInfo* GetLightSceneInfo(int32 Index) const
	{
		return Lights[Index].IsValid() ? UE::Renderer::Tests::FindLightSceneInfo(*Scene, Lights[Index]->GetLightComponentId()) : nullptr;
	}

	TStrongObjectPtr<UWorld> World;
	TStrongObjectPtr<AActor> LightOwner;
	FScene* Scene = nullptr;
	UStaticMesh* Cube = nullptr;
	TArray<TStrongObjectPtr<UStaticMeshComponent>> Primitives;
	TArray<TStrongObjectPtr<ULocalLightComponent>> Lights;
	TArray<TStrongObjectPtr<UDirectionalLightComponent>> DirectionalLights;
};

/**
 * Observes whether each armed light's cached shadow maps were invalidated: arming gives the light a cached whole-scene shadow map entry
 * whose static-subject bitmap has one sentinel bit set, and invalidation clears the bitmap.
 * The sentinel index must belong to a primitive that stays in the scene. The entries carry no shadow map, so nothing else expires them.
 * Must be used on the render thread.
 */
class FLegacyFlushProbe
{
public:
	FLegacyFlushProbe(FScene& InScene, int32 InSentinelIndex)
		: Scene(InScene)
		, SentinelIndex(InSentinelIndex)
	{
	}

	void Arm(SceneData::FLightId Light)
	{
		TArray<FCachedShadowMapData>& Datas = Scene.GetExtension<FShadowSceneExtension>().GetAllCachedShadowMaps().FindOrAdd(Light);
		if (Datas.IsEmpty())
		{
			Datas.Emplace(FWholeSceneProjectedShadowInitializer(), 0.0f);
		}

		TBitArray<>& Bitmap = Datas[0].StaticShadowSubjectPersistentPrimitiveIdMap;
		if (Bitmap.Num() <= SentinelIndex)
		{
			Bitmap.SetNum(SentinelIndex + 1, false);
		}

		Bitmap[SentinelIndex] = true;
	}

	bool WasFlushed(SceneData::FLightId Light) const
	{
		const FCachedShadowMapData* Data = Scene.GetExtension<FShadowSceneExtension>().GetCachedShadowMapData(Light);
		if (!Data)
		{
			return true;
		}

		const TBitArray<>& Bitmap = Data->StaticShadowSubjectPersistentPrimitiveIdMap;
		return Bitmap.Num() <= SentinelIndex || !Bitmap[SentinelIndex];
	}

private:
	FScene& Scene;
	int32 SentinelIndex;
};

}

#endif // WITH_DEV_AUTOMATION_TESTS
