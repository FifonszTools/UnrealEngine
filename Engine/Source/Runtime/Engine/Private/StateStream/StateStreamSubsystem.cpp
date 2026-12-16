// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StateStream/StateStreamSubsystem.h"

#include "StateStream/StateStreamGameInterface.h"
#include "StateStreamManager.h"
#include "StateStreamProducer.h"
#include "Engine/World.h"
#include "Misc/App.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "RenderingAvailable.h"
#include "StateStream/StateStreamTypes.h"
#include "Subsystems/SubsystemCollection.h"

bool UE::StateStream::FSceneUpdateScope::bActive = false;

#if WITH_EDITOR
static UE::RenderCore::FOnRenderingAvailableRegistration GStateStreamRenderingAvailable(ERenderingAvailablePhase::Resources, []()
{
	FSubsystemCollectionBase::ActivateExternalSubsystem(UStateStreamSubsystem::StaticClass());
});
#endif

bool UStateStreamSubsystem::ShouldCreateSubsystem(UObject* Outer) const
{
	// A process that never renders gets null scenes, so no consumer would ever reclaim what the producer writes.
	// Not gated on r.StateStream.EnableStateStream: a rendering world's lights only reach the renderer through the stream.
	return FApp::CanEverRender() && Super::ShouldCreateSubsystem(Outer);
}

void UStateStreamSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);

	StateStreamManager = MakeShared<UE::StateStream::FStateStreamManager>();

	// Constructing the producer only claims the lane: each declared stream is created when a consumer first
	// subscribes to it, so a world nothing reads produces nothing.
	GameProducer = MakeUnique<UE::StateStream::FStateStreamProducer>(
		StateStreamManager, UE::StateStream::FGameProducerType());

	GameProducer->BeginProducerTick();
}

void UStateStreamSubsystem::Deinitialize()
{
	Super::Deinitialize();

	if (UWorld* World = GetWorld())
	{
		if (GameProducer && GameProducer->IsInTick())
		{
			GameProducer->EndProducerTick(World->GetTimeSeconds());
		}
	}

	// Destroying the producer releases its lane, so it has to go before the manager it borrows.
	GameProducer.Reset();

	// The scene's consumer keeps the manager, and so the streams, alive until the world finishes destroying.
	if (StateStreamManager)
	{
		StateStreamManager->DisableStreamHandleAccess();
	}
	StateStreamManager.Reset();
}

bool UStateStreamSubsystem::DoesSupportWorldType(EWorldType::Type WorldType) const
{
	// EWorldType::None and Inactive too: such a world can still have a renderer scene, and its lights and primitives only reach it through the
	// stream. An inactive editor world keeps its subsystems when the editor opens it, so it needs the stream from the start.
	return Super::DoesSupportWorldType(WorldType) || WorldType == EWorldType::None || WorldType == EWorldType::Inactive
		|| WorldType == EWorldType::EditorPreview || WorldType == EWorldType::GamePreview || WorldType == EWorldType::GameRPC;
}

UE::StateStream::FProducerTickLock UStateStreamSubsystem::SubmitProducerTicks()
{
	// The collection only drops this subsystem after every Deinitialize has run, so a scene update issued
	// during that teardown still finds it, with the producer already gone.
	UWorld* World = GetWorld();
	if (GameProducer && World)
	{
		// The whole seal, its waits included: StateStream/OpenTick and CloseTick are the producer's share of it
		CSV_SCOPED_TIMING_STAT(StateStream, Seal);
		CSV_CUSTOM_STAT(StateStream, SealsPerFrame, 1, ECsvCustomStatOp::Accumulate);

		// Async end-of-frame updates write the tick from task threads (light transforms, render state recreation) while the
		// game thread goes on to render: the tick closes once they are done, so it holds their writes and none races the close.
		World->WaitForEndOfFrameUpdateTasks();

		// Closing the tick hands the snapshot to whatever consumer reads the producer's lane, and moves its
		// interpolation target to this tick's time. Waits for the write scopes in flight: async render state jobs, and the synchronous
		// end-of-frame workers when the game thread seals from its own end-of-frame work (re-entered while a render update waits on a resource).
		return GameProducer->SealProducerTick(World->GetTimeSeconds());
	}
	return UE::StateStream::FProducerTickLock();
}

UE::StateStream::IStateStream* UStateStreamSubsystem::InternalGetStateStream(const uint32 InterfaceId) const
{
	return StateStreamManager.IsValid() ? StateStreamManager->GetStreamPointer(InterfaceId) : nullptr;
}

bool UStateStreamSubsystem::HaveConsumersReachedLatestTick() const
{
	return !StateStreamManager.IsValid() || StateStreamManager->HaveConsumersReachedLatestTick();
}

