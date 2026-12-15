// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Misc/CoreMiscDefines.h"

#if WITH_EDITORONLY_DATA
#include "MassCommonTypes.h"
#include "Mass/EntityQuery.h"
#include "Mass/ObserverProcessor.h"
#include "AssignDebugVisProcessor.generated.h"

#define UE_API MASSGAMEPLAYDEBUG_API

struct FSimDebugVisFragment;

UCLASS(MinimalAPI)
class UAssignDebugVisProcessor : public UMassObserverProcessor
{
	GENERATED_BODY()
public:
	UE_API UAssignDebugVisProcessor();

#if WITH_MASSGAMEPLAY_DEBUG
	UE_API virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	UE_API virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

protected:
	FMassEntityQuery EntityQuery;
#endif // WITH_MASSGAMEPLAY_DEBUG
};

/**
 * Observes removal of FSimDebugVisFragment or FMassDebuggableTag, marks the affected visual type dirty on
 * UMassDebuggerSubsystem, and queues a deferred flush. Unregistered no-op without WITH_MASSGAMEPLAY_DEBUG.
 */
UCLASS(MinimalAPI)
class URemoveDebugVisProcessor : public UMassObserverProcessor
{
	GENERATED_BODY()
public:
	UE_API URemoveDebugVisProcessor();

#if WITH_MASSGAMEPLAY_DEBUG
	UE_API virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	UE_API virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

protected:
	FMassEntityQuery EntityQuery;
#endif // WITH_MASSGAMEPLAY_DEBUG
};

#undef UE_API
#endif // #if WITH_EDITORONLY_DATA
