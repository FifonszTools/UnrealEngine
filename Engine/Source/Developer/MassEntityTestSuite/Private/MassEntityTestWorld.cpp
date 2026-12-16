// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityTestWorld.h"

#if WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS

#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Engine/WorldInitializationValues.h"
#include "UObject/Package.h"

namespace UE::Mass::Testing
{

FScopedTestWorld::FScopedTestWorld(const FParams& Params)
{
	const bool bInformEngineOfWorld = false;
	const bool bAddToRoot = true;
	const bool bSkipInitWorld = true;
	UPackage* const NewPackage = nullptr;
	const UWorld::InitializationValues* const InitValuesAppliedLater = nullptr;
	World = UWorld::CreateWorld(EWorldType::PIE, bInformEngineOfWorld, Params.WorldName, NewPackage, bAddToRoot
		, SP_NumPlatforms, InitValuesAppliedLater, bSkipInitWorld);

	World->SetPlayInEditorInitialNetMode(Params.NetMode);
	const bool bShouldTick = false;
	World->SetShouldTick(bShouldTick);
	GEngine->CreateNewWorldContext(EWorldType::PIE).SetCurrentWorld(World);

	FWorldInitializationValues InitValues;
	InitValues.bInitializeScenes = Params.bCreatePhysicsScene;
	InitValues.bAllowAudioPlayback = false;
	InitValues.bRequiresHitProxies = false;
	InitValues.bCreatePhysicsScene = Params.bCreatePhysicsScene;
	InitValues.bCreateNavigation = false;
	InitValues.bCreateAISystem = false;
	InitValues.bShouldSimulatePhysics = false;
	InitValues.bCreateFXSystem = false;
	InitValues.bTransactional = false;
	World->InitWorld(InitValues);
	World->InitializeActorsForPlay(FURL());
	World->BeginPlay();
}

FScopedTestWorld::~FScopedTestWorld()
{
	// Marks the world as tearing down before destruction, as PIE does.
	World->EndPlay(EEndPlayReason::EndPlayInEditor);
	const bool bInformEngineOfWorld = false;
	World->DestroyWorld(bInformEngineOfWorld);
	// Destroyed after the world, so actor teardown still finds it.
	GEngine->DestroyWorldContext(World);
}

} // namespace UE::Mass::Testing

#endif // WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS
