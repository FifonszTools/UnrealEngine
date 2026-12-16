// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Engine/World.h"
#include "Subsystems/WorldSubsystem.h"

#include "StateStreamProducer.h"

#include "StateStreamSubsystem.generated.h"

#define UE_API ENGINE_API

/** State stream subsystem that will be used to access the manager from the world and the scene*/
UCLASS(MinimalAPI)
class UStateStreamSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()

	UStateStreamSubsystem()
	{
	}
	virtual ~UStateStreamSubsystem() override = default;

public:

	/** Get a state stream given an interface type */
	template<typename InterfaceType>
	InterfaceType* GetStateStream()
	{
		return static_cast<InterfaceType*>(InternalGetStateStream(InterfaceType::Id));
	}

	/** Returns the shared state stream manager used by the world and the scene */
	TSharedPtr<UE::StateStream::FStateStreamManager, ESPMode::ThreadSafe> GetStreamManager() const
	{
		return StateStreamManager;
	}

	/** Close the game tick and reopen a new one in order not to miss any state stream updates. No-op
	 *  outside Initialize/Deinitialize. Returns the producer's tick lock, still held (empty without a seal): ENQUEUE_SCENE_UPDATE keeps it
	 *  until its scene update is enqueued, so a write off the game thread to the next tick (a release and its remove command) comes after.
	 *  Released from closed (AutoRTFM) code (see FStateStreamProducer::SealProducerTick). */
	UE_API UE::StateStream::FProducerTickLock SubmitProducerTicks();

	/** This world's game-lane producer: what creates entities and opens/closes its ticks. Null before
	 *  Initialize and after Deinitialize. Reach it through UE::StateStream::GetGameProducer(World). */
	UE::StateStream::FStateStreamProducer* GetGameProducer()
	{
		return GameProducer.Get();
	}

	/** Debug: true when the latest tick sealed on this world's streams was published and every consumer interpolated to it.
	 *  Game thread, with the render thread flushed; readbacks assert it so their pixels mean what the producer state says. */
	UE_API bool HaveConsumersReachedLatestTick() const;

protected:
	//~ Begin UWorldSubsystem interface
	UE_API virtual bool ShouldCreateSubsystem(UObject* Outer) const override;
	UE_API virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	UE_API virtual void Deinitialize() override;
	UE_API virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;
	//~ End UWorldSubsystem interface

private:

	/** Get the state stream pointer given an interface id. Exported: GetStateStream() inlines a call to it. */
	UE_API UE::StateStream::IStateStream* InternalGetStateStream(const uint32 InterfaceId) const;

	/** Shared state stream manager in between world/scene */
	TSharedPtr<UE::StateStream::FStateStreamManager, ESPMode::ThreadSafe> StateStreamManager = nullptr;

	/** Drives this world's game-thread lane: owns the lane, the streams declared for it, and the
	 *  tick boundary. */
	TUniquePtr<UE::StateStream::FStateStreamProducer> GameProducer;
};

#undef UE_API
