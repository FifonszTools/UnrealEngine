// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Components/SpawnHelper.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/WorldSettings.h"
#include "UObject/UObjectGlobals.h"

namespace UE::ChooserCQTests
{
	/**
	 * CQTest spawner for a transient game world that has begun play, so spawned actors register their tick functions and
	 * animate when the world is ticked, as they do in PIE.
	 *
	 * FActorTestSpawner cannot be used for this: its world never begins play, and once play is started on it, its teardown
	 * (EndPlay routed to every actor, then DestroyWorld with callbacks) never returns in the editor. This spawner tears the
	 * world down the way UTransientWorldTestSuite does instead.
	 */
	struct FPlayingWorldSpawner : public FSpawnHelper
	{
		virtual ~FPlayingWorldSpawner() override
		{
			if (GameWorld)
			{
				GEngine->DestroyWorldContext(GameWorld);
				GameWorld->DestroyWorld(false);
				// FSpawnHelper removes the world from the root set; CQTest collects garbage after every test.
			}
		}

	protected:
		virtual UWorld* CreateWorld() override
		{
			const FName WorldName = MakeUniqueObjectName(nullptr, UWorld::StaticClass(), TEXT("ChooserCQTestWorld"), EUniqueObjectNameOptions::GloballyUnique);
			UWorld* World = UWorld::CreateWorld(EWorldType::Game, false, WorldName, GetTransientPackage());
			check(World);
			FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
			WorldContext.SetCurrentWorld(World);
			World->InitializeActorsForPlay(FURL());
			World->BeginPlay();
			// The world has no GameMode, so UWorld::BeginPlay does not start play; start it the way the GameMode would.
			if (!World->HasBegunPlay())
			{
				World->GetWorldSettings()->NotifyBeginPlay();
			}
			return World;
		}
	};
}
