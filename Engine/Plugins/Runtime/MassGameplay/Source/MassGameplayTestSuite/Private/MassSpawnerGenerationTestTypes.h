// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "MassEntitySpawnDataGeneratorBase.h"
#include "MassSpawnerGenerationTestTypes.generated.h"

/** Reports an empty result from within Generate, the way UMassEntityZoneGraphSpawnPointsGenerator reports its result. */
UCLASS(Hidden)
class UMassTestInstantSpawnDataGenerator : public UMassEntitySpawnDataGeneratorBase
{
	GENERATED_BODY()

public:
	virtual void Generate(UObject& QueryOwner, TConstArrayView<FMassSpawnedEntityType> EntityTypes, int32 Count
		, FFinishedGeneratingSpawnDataSignature& FinishedGeneratingSpawnPointsDelegate) const override
	{
		++NumGenerateCalls;
		LastCount = Count;
		FinishedGeneratingSpawnPointsDelegate.Execute(TConstArrayView<FMassEntitySpawnDataGeneratorResult>());
	}

	mutable int32 NumGenerateCalls = 0;
	mutable int32 LastCount = 0;
};

/** Counts AMassSpawner::OnSpawningFinishedEvent broadcasts. */
UCLASS(Hidden)
class UMassTestSpawningFinishedListener : public UObject
{
	GENERATED_BODY()

public:
	UFUNCTION()
	void OnSpawningFinished()
	{
		++NumCalls;
	}

	int32 NumCalls = 0;
};
