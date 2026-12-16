// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Synthetic load for the Cadence.Perf specs: tracked objects a client moves and is fed server states for, and remote players whose input a server ingests.

#pragma once

#include "CoreMinimal.h"
#include "Delegates/IDelegateInstance.h"
#include "Templates/Function.h"
#include "Engine/EngineBaseTypes.h"
#include "UObject/Object.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/WeakObjectPtr.h"
#include "InputAction.h"
#include "CadencePerfSources.generated.h"

class UCadenceStateCacheSubsystem;
class UCadenceSubsystem;
class UWorld;

/** One synthetic tracked object: a pose the perf set integrates and the state cache captures, compares and rewinds. */
UCLASS(Transient, NotBlueprintable)
class CADENCETESTS_API UCadencePerfTrackedObject : public UObject
{
	GENERATED_BODY()

public:
	FVector Location = FVector::ZeroVector;
	FQuat Rotation = FQuat::Identity;
	FVector Velocity = FVector::ZeroVector;
};

namespace UE::Cadence::Tests
{
	/** N tracked objects on one client world moving along X at one speed, stepped by a pre-physics tick forward and by the predicted step in a replay. */
	class CADENCETESTS_API FPerfSourceSet
	{
	public:
		FPerfSourceSet() = default;
		~FPerfSourceSet();

		FPerfSourceSet(const FPerfSourceSet&) = delete;
		FPerfSourceSet& operator=(const FPerfSourceSet&) = delete;

		/** Creates and registers Num objects; false when World has no active Cadence or state cache. With bWithOpaque every object caches its velocity as opaque bytes too; with bPlayedBack the sources report no predicted write, so a resim plays them back from their ring rather than recomputing them. */
		bool Create(UWorld* World, int32 Num, double SpeedCmPerSecond, bool bWithOpaque = false, bool bPlayedBack = false);
		void Destroy();

		/** What every source of the set answers the state cache: played back rather than recomputed, unreadable for now, and refusing a restore for now. */
		struct FSwitches
		{
			bool bPlayedBack = false;
			bool bUnreadable = false;
			bool bRefusesRestore = false;
		};
		/** From here on the sources report no predicted write (true) or one (false), as a source the predicted code starts or stops writing does. */
		void SetPlayedBack(bool bPlayedBack);
		/** From here on the sources' state cannot be read (true) or can again (false). */
		void SetUnreadable(bool bUnreadable);
		/** From here on the sources refuse a restore (true), as a source whose object is not ready to take a state does, or take one again (false). */
		void SetRefusesRestore(bool bRefusesRestore);

		/** Feeds every object the state the client's slot for ServerStamp holds, moved OffsetCm along X; returns how many the cache consumed. With bAtSlotInstant the state carries the slot's own instant as its stamp, so no alignment step moves it. */
		int32 FeedServerState(int64 ServerStamp, double OffsetCm, bool bAtSlotInstant = false);

		/** As FeedServerState, but each object gets the state Reference's object of the same index holds in that slot: a server whose truth does not move with the corrections this set took. */
		int32 FeedServerStateFrom(const FPerfSourceSet& Reference, int64 ServerStamp, double OffsetCm, bool bAtSlotInstant = false);

		/** Every object's X, in creation order. */
		void ReadLocations(TArray<double>& OutX) const;

		/** Feeds every object the opaque bytes its slot for ServerStamp holds, as a matching var payload; returns how many the cache consumed. Needs Create with bWithOpaque. */
		int32 FeedServerOpaque(int64 ServerStamp);

		/** Feeds every object Velocity as the server's opaque state for ServerStamp, a var the server corrected; returns how many the cache consumed. Needs Create with bWithOpaque. */
		int32 FeedServerOpaqueVelocity(int64 ServerStamp, const FVector& Velocity);

		/** How many objects hold Velocity now, and how many of their captures in [FromFrame, ToFrame] do not hold it as their opaque state. */
		int32 CountHoldingVelocity(const FVector& Velocity, uint64 FromFrame, uint64 ToFrame, int32& OutCapturesWithout) const;

		/** The largest distance along X, over the objects, between the state this set's slot of LocalFrame holds and the state Reference's holds there moved OffsetCm; negative when no slot could be read. */
		double MaxCachedErrorFrom(const FPerfSourceSet& Reference, uint64 LocalFrame, double OffsetCm) const;

		/** Appends the tracked objects, in creation order. */
		void GetObjects(TArray<UObject*>& OutObjects) const;

		int32 Num() const
		{
			return Objects.Num();
		}

	private:
		struct FStepTick : public FTickFunction
		{
			FPerfSourceSet* Owner = nullptr;
			virtual void ExecuteTick(float DeltaTime, ELevelTick TickType, ENamedThreads::Type CurrentThread, const FGraphEventRef& MyCompletionGraphEvent) override;
			virtual FString DiagnosticMessage() override;
		};

		void Step(float DeltaTime);

		TArray<TStrongObjectPtr<UCadencePerfTrackedObject>> Objects;
		TArray<int32> SourceIds;
		TWeakObjectPtr<UWorld> World;
		TWeakObjectPtr<UCadenceSubsystem> Cadence;
		TWeakObjectPtr<UCadenceStateCacheSubsystem> StateCache;
		FStepTick StepTick;
		FDelegateHandle PredictedStepHandle;
		double Speed = 0.0;
		TSharedRef<FSwitches> Switches = MakeShared<FSwitches>();
	};

	/** Synthetic remote players on a server world: every frame one Triggered entry per player and action goes straight into the input rings. */
	class CADENCETESTS_API FPerfInputFeeder
	{
	public:
		bool Create(UWorld* ServerWorld, int32 NumPlayers, int32 NumActions);
		void Destroy();

		/** Ingests this frame's entries for the server's next frame; returns how many it ingested. */
		int32 IngestFrame();

	private:
		TArray<TStrongObjectPtr<UInputAction>> Actions;
		TWeakObjectPtr<UWorld> World;
		int32 NumPlayers = 0;
		uint64 Counter = 0;
	};
}
