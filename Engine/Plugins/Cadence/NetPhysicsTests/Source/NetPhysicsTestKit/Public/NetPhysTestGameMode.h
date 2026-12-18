// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "GameFramework/GameModeBase.h"
#include "NetPhysTestGameMode.generated.h"

/** The game mode of the test server world: a player controller for every client and no pawn, so a case spawns what it needs itself. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestGameMode : public AGameModeBase
{
	GENERATED_BODY()

public:
	ANetPhysTestGameMode();
};
