// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "Net/ReplicatedMovementHandler.h"

/** Per-world movement handler for every replicated object Cadence tracks, actors and entities alike: stamps outgoing movement with the simulation frame and routes received movement into the state cache. */
class FCadenceReplicatedMovementHandler : public IReplicatedMovementHandler
{
public:
	/**
	 * InCadence owns the handler, and keeps it only while it is running.
	 * InStateCache is the same world's. It outlives the handler: the world destroys its subsystems after InCadence has disengaged.
	 */
	FCadenceReplicatedMovementHandler(const UCadenceSubsystem& InCadence, UCadenceStateCacheSubsystem& InStateCache)
		: Cadence(InCadence)
		, StateCache(InStateCache)
	{
	}

	virtual int32 GetReplicatedServerFrame(const UObject* Replicated) const override
	{
		/** Tracked objects only, cheap otherwise (one map lookup for every replicated object per frame). */
		if (!StateCache.IsTracked(Replicated))
		{
			return INDEX_NONE;
		}

		return GetCurrentReplicatedServerFrame();
	}

	virtual int32 GetCurrentReplicatedServerFrame() const override
	{
		return Cadence.GetReplicatedStateFrame(nullptr);
	}

	virtual bool TryConsumeReplicatedMovement(EChannel Channel, UObject* Replicated, int32 ServerFrame, const FVector& Location, const FQuat& Rotation,
		const FVector* Scale, const FVector* LinearVelocity, const FVector* AngularVelocity, const bool* bSleeping, const bool* bSimulatingPhysics) override
	{
		/** A body Chaos now simulates belongs to the physics resim and the stock correction, not the game-thread state cache. */
		if (bSimulatingPhysics != nullptr && *bSimulatingPhysics)
		{
			return false;
		}

		/** Returns false (built-in apply unchanged) when client prediction is off (cadence.ClientPrediction) or the object is not tracked. */
		return StateCache.TryConsumeAuthoritativeState(Replicated, ServerFrame, Location, Rotation, Scale, LinearVelocity, AngularVelocity, bSleeping, Channel);
	}

	virtual void ConsumeReplicatedDependentChange(UObject* Replicated, int32 ServerFrame) override
	{
		StateCache.ConsumeAuthoritativeDependentChange(Replicated, ServerFrame);
	}

	virtual uint32 TrackPredictedState(UObject* Replicated, EPredictedAccess Access) override
	{
		if (!StateCache.TrackPredictedState(Replicated, Access))
		{
			return 0;
		}

		/**
		 * The Cadence frame, made odd so it is never 0. Cadence moves it only between predicted calls.
		 * A caller may skip a read it already reported at this frame:
		 * the state cache keeps nothing for a read, and a provider takes a repeated read as nothing new.
		 */
		return (static_cast<uint32>(Cadence.GetCadenceFrameNumber()) << 1) | 1;
	}

	virtual bool GetRenderTransform(const UObject* Replicated, FTransform& OutWorld) const override
	{
		return StateCache.GetRenderTransform(Replicated, OutWorld);
	}

private:
	const UCadenceSubsystem& Cadence;
	UCadenceStateCacheSubsystem& StateCache;
};
