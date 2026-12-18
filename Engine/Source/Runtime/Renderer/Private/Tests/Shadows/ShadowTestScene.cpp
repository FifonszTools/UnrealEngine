// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tests/Shadows/ShadowTestScene.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "LightSceneInfo.h"
#include "PrimitiveSceneInfo.h"
#include "RenderGraphBuilder.h"
#include "RenderingThread.h"
#include "ScenePrivate.h"
#include "StateStream/StateStreamGameInterface.h"
#include "StaticMeshCompiler.h"
#include "Tests/SceneSystemTestUtils.h"
#include "UObject/Package.h"

namespace UE::Shadow::Test
{
	FShadowTestScene::FShadowTestScene()
	{
		Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
#if WITH_EDITOR
		if (Cube)
		{
			FStaticMeshCompilingManager::Get().FinishCompilation(MakeArrayView(&Cube, 1));
		}
#endif

		// A package of its own: CleanupWorld clears RF_Standalone on every object in the world's package, so it must not be the shared transient package.
		UPackage* Package = CreatePackage(nullptr);
		Package->SetFlags(RF_Transient);
		World.Reset(NewObject<UWorld>(Package, NAME_None, RF_Transient));
		World->WorldType = EWorldType::EditorPreview;
		// zach-lint: allow bool-literal the initialization builder names each setting
		World->InitializeNewWorld(UWorld::InitializationValues()
			.AllowAudioPlayback(false)
			.CreatePhysicsScene(false) // zach-lint: allow bool-literal builder setting
			.CreateNavigation(false) // zach-lint: allow bool-literal builder setting
			.CreateAISystem(false) // zach-lint: allow bool-literal builder setting
			.ShouldSimulatePhysics(false) // zach-lint: allow bool-literal builder setting
			.CreateFXSystem(false) // zach-lint: allow bool-literal builder setting
			.SetTransactional(false));
		// As UWorld::CreateWorld does: the level setup dirties the package, which is never saved.
		Package->SetDirtyFlag(false);
		Scene = World->Scene ? World->Scene->GetRenderScene() : nullptr;
	}

	FShadowTestScene::~FShadowTestScene()
	{
		for (const TStrongObjectPtr<USceneComponent>& Component : Components)
		{
			Component->DestroyComponent();
		}
		Components.Reset();
		if (Scene)
		{
			// The scene is released without pending adds or removes.
			Flush();
		}

		World->CleanupWorld();
		if (World->Scene)
		{
			World->Scene->Release();
			World->Scene = nullptr;
		}
		FlushRenderingCommands();
	}

	UStaticMeshComponent* FShadowTestScene::AddPrimitive(const FTransform& Transform, EComponentMobility::Type Mobility)
	{
		UStaticMeshComponent* Component = NewObject<UStaticMeshComponent>(World.Get(), NAME_None, RF_Transient);
		Component->SetMobility(Mobility);
		Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Component->SetCanEverAffectNavigation(false);
		Component->bDisallowNanite = true;
		Component->SetStaticMesh(Cube);
		Component->SetWorldTransform(Transform);
		RegisterComponent(*Component);
		return Component;
	}

	UObject* FShadowTestScene::CreateLightOwner()
	{
		FActorSpawnParameters SpawnParameters;
		SpawnParameters.ObjectFlags = RF_Transient;
		AActor* Owner = World->SpawnActor<AActor>(SpawnParameters);
		check(Owner);
		return Owner;
	}

	void FShadowTestScene::RegisterComponent(USceneComponent& Component)
	{
		Component.RegisterComponentWithWorld(World.Get());
		Components.Emplace(&Component);
	}

	void FShadowTestScene::Flush()
	{
		World->SendAllEndOfFrameUpdates();

		FScene* RenderScene = Scene;
		{
			UE::RenderCommandPipe::FSyncScope SyncScope;
			ENQUEUE_SCENE_UPDATE(ShadowTestSceneFlush, RenderScene)([RenderScene](FRHICommandListImmediate& RHICmdList)
			{
				FRDGBuilder GraphBuilder(RHICmdList);
				SceneData::FSyncScope SceneDataSyncScope(SceneData::FDependencyManager::GetGlobal());
				RenderScene->UpdateAllPrimitiveSceneInfos(GraphBuilder, EUpdateAllPrimitiveSceneInfosAsyncOps::None);
				GraphBuilder.Execute();
			});
		}
		FlushRenderingCommands();
	}

	FPrimitiveSceneInfo* FShadowTestScene::FindPrimitiveSceneInfo(const UPrimitiveComponent& Component) const
	{
		return Scene->GetPrimitiveSceneInfo(Component.GetPrimitiveSceneId());
	}

	FLightSceneInfo* FShadowTestScene::FindLightSceneInfo(const ULightComponent& Component) const
	{
		return UE::Renderer::Tests::FindLightSceneInfo(*Scene, Component.GetLightComponentId());
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS
