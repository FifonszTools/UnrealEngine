// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StateStreamSceneExtension.h"
#include "ScenePrivate.h"
#include "RenderingThread.h"
#include "StateStream/StateStreamSubsystem.h"

IMPLEMENT_SCENE_EXTENSION(FStateStreamSceneExtension);

static TSharedPtr<UE::StateStream::FStateStreamManager, ESPMode::ThreadSafe> FindStreamManager(FScene& InScene)
{
	if (UWorld* World = InScene.GetWorld())
	{
		if (UStateStreamSubsystem* Subsystem = World->GetSubsystem<UStateStreamSubsystem>())
		{
			return Subsystem->GetStreamManager();
		}
	}
	return nullptr;
}

// The consumer is made here rather than in InitExtension, so other extensions can subscribe from theirs whatever order they init in.
FStateStreamSceneExtension::FStateStreamSceneExtension(FScene& InScene)
	: ISceneExtension(InScene)
	, StateStreamManager(FindStreamManager(InScene))
	, StateStreamConsumer(StateStreamManager ? MakeUnique<UE::StateStream::FRenderStateStreamConsumer>(StateStreamManager) : TUniquePtr<UE::StateStream::FRenderStateStreamConsumer>())
	, ConsumerFrame(InScene.PrimitiveData.GetLifetimeDomain(), FStateStreamConsumerFrame{ StateStreamConsumer.Get() })
{
}

bool FStateStreamSceneExtension::ShouldCreateExtension(FScene& Scene)
{
	// A scene consumes the stream exactly when its world produces it: the world has a subsystem whenever the process can
	// render and supports its world type, so a recreated scene still pairs with the world's producer.
	UWorld* World = Scene.GetWorld();
	return World && World->GetSubsystem<UStateStreamSubsystem>();
}

ISceneExtensionRenderer* FStateStreamSceneExtension::CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags)
{
	return new FRenderer(InSceneRenderer, *this);
}

void FStateStreamSceneExtension::InitExtension(FScene& InScene)
{
	// No stream is subscribed here: each reader subscribes its own through AddStateStreams.
	if (!StateStreamConsumer)
	{
		// Only expected once the world's subsystem has released its manager in Deinitialize: such a scene gets no primitive
		// (see FPrimitiveSceneExtension).
		UE_LOGF(LogStateStream, Log,
			"[Scene=%p]-No state stream manager at scene extension init; this scene will not consume state streams",
			&InScene);
	}
}

void FStateStreamSceneExtension::AddStateStreams(TConstArrayView<uint32> StreamIds, TConstArrayView<int32> EntityTypeIds)
{
	if (!StateStreamConsumer)
	{
		return;
	}

	// Reserved here, on the game thread, so ticks closed before the claim runs are queued behind it
	// rather than delivered ahead of the render commands already in flight.
	StateStreamConsumer->ReserveStateStreams(StreamIds);

	// Claimed on the render thread: a recreated scene's predecessor releases its streams there, when it is deleted.
	// The scene is deleted through the same queue, so the consumer outlives this command. A command of its own, never inside a scene
	// update, so the render data bindings grow while no scene extension task reads them.
	ENQUEUE_RENDER_COMMAND(ClaimStateStreams)(
		[Consumer = StateStreamConsumer.Get(), ClaimedIds = TArray<uint32>(StreamIds), EntityTypes = TArray<int32>(EntityTypeIds), ScenePtr = &Scene](FRHICommandListImmediate&)
		{
			Consumer->AddStateStreams(ClaimedIds);
			Consumer->AddRenderEntityTypes(EntityTypes);

			if (UE::StateStream::CanDebugStateStream())
			{
				UE_LOGF(LogStateStream, Log, "[Scene=%p]-State stream consumer subscribed to %d streams", ScenePtr, ClaimedIds.Num());
			}
		});
}

ISceneExtensionUpdater* FStateStreamSceneExtension::CreateUpdater()
{
	return new FUpdater(*this);
}

void FStateStreamSceneExtension::InterpolateStateStreamData()
{
	if (StateStreamConsumer)
	{
		// Note: Since this is done on the render thread, it waits on any outstanding tasks WRT ConsumerFrame
		auto ConsumerFrameRW = ConsumerFrame.GetWriteView();

		// The target is the newest published tick, or the render loop's sub-frame, never the view family's time:
		// preview viewports, locked views and captures can render with times no tick was stamped at.
		ConsumerFrameRW->Get().BeginConsumerFrame();

		// Here rather than in an updater, so it runs before any updater launches a reader task, which this write view would wait on.
		ConsumerFrameRW->Get().ExecuteRegisteredSystems();
	}
}

void FStateStreamSceneExtension::GarbageCollectStateStreamData()
{
	if (!StateStreamConsumer)
	{
		return;
	}

	auto Params = Scene.PrimitiveData.MakeParameters()
		.Write(ConsumerFrame);

	SceneData::AddProcessingTask(Params, [this]
	{
		auto ConsumerFrameRW = ConsumerFrame.GetWriteView();
		ConsumerFrameRW->Get().EndConsumerFrame();
	});
}
