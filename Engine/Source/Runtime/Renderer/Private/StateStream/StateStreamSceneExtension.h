// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once
#include "EntityStateStream.h"
#include "SceneExtensions.h"
#include "StateStreamManager.h"
#include "StateStreamTypeId.h"
#include "RenderStateStreamConsumer.h"
#include "SceneData.h"
#include "StateStream/StateStreamGameInterface.h"

class FScene;

namespace UE::StateStream
{
	inline FRenderStateStreamConsumer* GetRenderConsumer(FScene* Scene);
}

/** The scene's open consumer frame, as a SceneData resource: a task reading the stream declares a read on it, and garbage collection writes it. */
struct FStateStreamConsumerFrame
{
	const UE::StateStream::FRenderStateStreamConsumer& Get() const
	{
		return *Consumer;
	}

	UE::StateStream::FRenderStateStreamConsumer& Get()
	{
		return *Consumer;
	}

	/** Null when the scene consumes no streams. */
	UE::StateStream::FRenderStateStreamConsumer* Consumer = nullptr;
};

/** State stream scene extension to manage the scene updates */
class FStateStreamSceneExtension : public ISceneExtension
{
	DECLARE_SCENE_EXTENSION(RENDERER_API, FStateStreamSceneExtension);

	/** The one accessor of the scene's consumer (StateStreamRenderInterface.h) */
	friend UE::StateStream::FRenderStateStreamConsumer* UE::StateStream::GetRenderConsumer(FScene* Scene);

public:
	explicit FStateStreamSceneExtension(FScene& InScene);
	static bool ShouldCreateExtension(FScene& Scene);

	/** Open the consumer frame at the newest published tick, or the render loop's sub-frame time. Must
	 *  run BEFORE any consumer code (RemoveSceneLights, AllocateSceneLights, primitive equivalents) that
	 *  iterates ForeachDeletedEntities/ForeachCreatedEntities, so the (LastTickIndex, InterpolatedTick]
	 *  window contains all destroys/creates the consumers need to observe this frame. Then runs the registered systems. */
	void InterpolateStateStreamData();

	/**
	 * Close the consumer frame, retiring ticks older than the interpolated one, in a task that writes ConsumerFrame.
	 * It runs after every task launched before this call that declared a read of ConsumerFrame; every reader, inline or task, comes before this call.
	 * Retiring earlier would drop destroyed entities before consumers iterate them, leaking scene state (FLightSceneInfo etc.) until next add.
	 */
	void GarbageCollectStateStreamData();

	//~ Begin ISceneExtension interface
	virtual void InitExtension(FScene& InScene) override;
	virtual ISceneExtensionUpdater* CreateUpdater() override;
	virtual ISceneExtensionRenderer* CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags) override;
	//~ End ISceneExtension interface

	TSharedPtr<UE::StateStream::FStateStreamManager, ESPMode::ThreadSafe> GetStreamManager() const
	{
		return StateStreamManager;
	}

	/** Subscribe this scene to streams, for any scene extension reading them. Call on the game thread from
	 *  InitExtension: the consumer exists before any InitExtension runs, and reads the streams from the next
	 *  render frame. Does nothing for a scene without a manager. EntityTypeIds: the entity types of entity streams,
	 *  whose render data bindings the subscription makes room for before any of their entities binds. */
	RENDERER_API void AddStateStreams(TConstArrayView<uint32> StreamIds, TConstArrayView<int32> EntityTypeIds = {});

	void AddStateStream(uint32 StreamId)
	{
		AddStateStreams({StreamId});
	}

	void AddStateStream(UE::StateStream::IStateStream* StateStream)
	{
		check(StateStream);
		AddStateStreams({StateStream->GetStreamId()});
	}

	template<typename... EntityTypes>
	void AddStateStreams()
	{
		AddStateStreams({UE::StateStream::TEntityStateStream<EntityTypes>::Id...}, {UE::StateStream::GetEntityTypeId<EntityTypes>()...});
	}

	/** For a reader task to declare .Read() and reach the consumer through GetReadView(). */
	const SceneData::TResource<FStateStreamConsumerFrame>& GetConsumerFrame() const
	{
		return ConsumerFrame;
	}

private:
	class FUpdater : public ISceneExtensionUpdater
	{
		DECLARE_SCENE_EXTENSION_UPDATER(FUpdater, FStateStreamSceneExtension);

	public:
		explicit FUpdater(FStateStreamSceneExtension& InStateStreamSceneExtension)
			: StateStreamSceneExtension(InStateStreamSceneExtension)
		{
		}

		//~ Begin ISceneExtensionUpdater interface
		virtual void PostSceneUpdate(FRDGBuilder& GraphBuilder, const FScenePostUpdateChangeSet& ChangeSet) override
		{
		}
		//~ End ISceneExtensionUpdater interface

	private:
		FStateStreamSceneExtension& StateStreamSceneExtension;
	};

	class FRenderer : public ISceneExtensionRenderer
	{
		DECLARE_SCENE_EXTENSION_RENDERER(FRenderer, FStateStreamSceneExtension);

	public:
		FRenderer(FSceneRendererBase& InSceneRenderer, FStateStreamSceneExtension& InSceneExtension)
			: ISceneExtensionRenderer(InSceneRenderer)
			, StateStreamSceneExtension(InSceneExtension)
		{
		}

	private:
		FStateStreamSceneExtension& StateStreamSceneExtension;
	};

	/** Shared state stream manager in between world/scene */
	TSharedPtr<UE::StateStream::FStateStreamManager, ESPMode::ThreadSafe> StateStreamManager = nullptr;

	/** Reads the streams this scene renders, and owns the entity -> scene data binding (GetRenderConsumer). Declared after
	 *  StateStreamManager so it is destroyed first, while the manager it unsubscribes from is still alive. */
	TUniquePtr<UE::StateStream::FRenderStateStreamConsumer> StateStreamConsumer;

	/** The consumer frame, in the scene's synchronization domain. Declared after StateStreamConsumer, which it points to, so it is destroyed first. */
	SceneData::TResource<FStateStreamConsumerFrame> ConsumerFrame;
};
