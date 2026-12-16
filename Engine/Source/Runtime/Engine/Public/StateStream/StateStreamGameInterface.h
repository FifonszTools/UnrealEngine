// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Set.h"
#include "Engine/World.h"
#include "EntityStateStream.h"
#include "Misc/App.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "SceneInterface.h"
#include "StateStream/StateStreamSubsystem.h"
#include "StateStream/StateStreamTypes.h"
#include "StateStreamManager.h"
#include "StateStreamProducer.h"
#include "Templates/UnrealTemplate.h"

namespace UE::StateStream
{
	/** Open while the render-thread body of an ENQUEUE_SCENE_UPDATE command runs, so FScene::Update can tell it was
	 *  enqueued after the game tick was sealed. Render thread only. */
	class FSceneUpdateScope
	{
	public:
		FSceneUpdateScope()
		:	bWasActive(bActive)
		{
			bActive = true;
		}

		~FSceneUpdateScope()
		{
			bActive = bWasActive;
		}

		static bool IsActive()
		{
			return bActive;
		}

	private:
		static ENGINE_API bool bActive;

		// Without a separate render thread, a scene update enqueued from inside another executes inline.
		bool bWasActive;
	};

	namespace Private
	{
		/** Extract the scene pointer from a range element. Two forms:
		 *   - the element IS a scene pointer (TArray<FSceneInterface*>, TSet<FScene*>): return as-is;
		 *   - the element is a key/value pair (TMap<FScene*, V> yields TPair<FScene*, V>): return Element.Key.
		 *  Selected by overload resolution on the element type. */
		template<typename ElementType>
		FORCEINLINE auto GetSceneFromRangeElement(ElementType&& Element) -> decltype(Element->GetWorld(), Element)
		{
			return Element; // element is already a scene pointer
		}

		template<typename PairType>
		FORCEINLINE auto GetSceneFromRangeElement(PairType&& Element) -> decltype(Element.Key->GetWorld(), Element.Key)
		{
			return Element.Key; // element is a TMap pair keyed by the scene pointer
		}

		/** What an ENQUEUE_SCENE_UPDATE sealed: the producers' tick locks, held until its scene update is enqueued, or from closed
		 *  (AutoRTFM) code the subsystems to seal at commit, where the enqueue goes too */
		struct FSceneTickLocks
		{
			/** Seals Subsystem's producer now, or at commit from closed code: an abort then seals nothing, and the seal comes just
			 *  before the enqueue, under the tick lock, as outside a transaction */
			void SealSubsystemTicks(UStateStreamSubsystem& Subsystem)
			{
				if (AutoRTFM::IsClosed())
				{
					CommitSubsystems.Add(&Subsystem);
				}
				else
				{
					TickLocks.Add(Subsystem.SubmitProducerTicks());
				}
			}

			/** The sealed producers' tick locks */
			TArray<FProducerTickLock, TInlineAllocator<1>> TickLocks;

			/** The subsystems to seal at commit */
			TArray<TWeakObjectPtr<UStateStreamSubsystem>, TInlineAllocator<1>> CommitSubsystems;
		};

		/** ENQUEUE_SCENE_UPDATE overload for a single scene pointer. Templated so this header only needs a
		 *  forward declaration of FSceneInterface. */
		template<typename SceneType, typename = decltype(std::declval<SceneType*>()->GetWorld())>
		inline FSceneTickLocks CloseScenesTicks(SceneType* Scene)
		{
			FSceneTickLocks TickLocks;
			if (UWorld* World = Scene ? Scene->GetWorld() : nullptr)
			{
				if (UStateStreamSubsystem* Subsystem = World->GetSubsystem<UStateStreamSubsystem>())
				{
					TickLocks.SealSubsystemTicks(*Subsystem);
				}
			}
			return TickLocks;
		}

		/** ENQUEUE_SCENE_UPDATE implementation: submit the current tick once per distinct world in Scenes, a
		 *  range of scene pointers or of pairs keyed by one. The dedup is per call; several calls per frame are expected. */
		template<typename SceneRangeType>
		inline FSceneTickLocks CloseScenesTicks(const SceneRangeType& Scenes)
		{
			FSceneTickLocks TickLocks;
			TSet<UWorld*> SeenWorlds;
			for (auto&& Element : Scenes)
			{
				auto* Scene = GetSceneFromRangeElement(Element);
				if (!Scene)
				{
					continue;
				}
				if (UWorld* World = Scene->GetWorld())
				{
					bool bAlreadySeen = false;
					SeenWorlds.Add(World, &bAlreadySeen);
					if (!bAlreadySeen)
					{
						if (UStateStreamSubsystem* Subsystem = World->GetSubsystem<UStateStreamSubsystem>())
						{
							TickLocks.SealSubsystemTicks(*Subsystem);
						}
					}
				}
			}
			return TickLocks;
		}

		/**
		 * ENQUEUE_SCENE_UPDATE implementation: enqueues the render-thread body inside an FSceneUpdateScope, with the sealed producers' tick
		 * locks held until it is in the queue. A write scope off the game thread then lands in the next tick only after the enqueue, with
		 * the render commands it enqueues: a release and its remove command reach the same scene update. From closed (AutoRTFM) code
		 * the seal and the enqueue both run at commit, in that order and under the tick locks; an abort runs neither.
		 */
		template<typename TagType>
		class TSceneUpdateEnqueuer
		{
		public:
			explicit TSceneUpdateEnqueuer(FSceneTickLocks&& InTickLocks)
			:	TickLocks(MoveTemp(InTickLocks))
			{
			}

			/** Enqueues Function, then lets the tick locks go. From closed code, seals and enqueues at commit. */
			void operator()(TUniqueFunction<void(FRHICommandListImmediate&)>&& Function)
			{
				if (AutoRTFM::IsClosed())
				{
					// A TUniqueFunction can't move into a commit handler, which is copied: shared instead, as FRenderCommandDispatcher does
					AutoRTFM::OnCommit([CommitSubsystems = MoveTemp(TickLocks.CommitSubsystems),
						SharedFunction = MakeShared<TUniqueFunction<void(FRHICommandListImmediate&)>>(MoveTemp(Function))]()
					{
						FSceneTickLocks CommitLocks;
						for (const TWeakObjectPtr<UStateStreamSubsystem>& CommitSubsystem : CommitSubsystems)
						{
							if (UStateStreamSubsystem* Subsystem = CommitSubsystem.Get())
							{
								CommitLocks.SealSubsystemTicks(*Subsystem);
							}
						}
						EnqueueSceneUpdate(MoveTemp(*SharedFunction));
					});
					return;
				}

				EnqueueSceneUpdate(MoveTemp(Function));
				TickLocks.TickLocks.Reset();
			}

		private:
			/** Enqueues the render-thread body inside an FSceneUpdateScope */
			static void EnqueueSceneUpdate(TUniqueFunction<void(FRHICommandListImmediate&)>&& Function)
			{
				FRenderCommandDispatcher::Enqueue<TagType>(
					[Function = MoveTemp(Function)](FRHICommandListImmediate& RHICmdList) mutable
					{
						FSceneUpdateScope SceneUpdateScope;
						Function(RHICmdList);
					});
			}

			/** The sealed producers' tick locks, held until the enqueue, or the subsystems to seal at commit */
			FSceneTickLocks TickLocks;
		};
	}

	/** This world's game-lane producer, or null when the world has no state stream subsystem (or it is
	 *  not initialized yet) or its scene has no renderer. The single entry point from world-scoped code into state stream: entity
	 *  creation and tick boundaries hang off the producer, so lane ownership and thread affinity can be
	 *  asserted at the point of use rather than assumed. */
	inline FStateStreamProducer* GetGameProducer(UWorld* World)
	{
		// A scene without a renderer (FNullScene: PIE's purged editor scene, -nullrhi) would never read nor free an entity, and the scene
		// it replaced may still subscribe to the streams until the render thread deletes it.
		if (World && World->Scene && World->Scene->GetRenderScene())
		{
			if (UStateStreamSubsystem* Subsystem = World->GetSubsystem<UStateStreamSubsystem>())
			{
				return Subsystem->GetGameProducer();
			}

			// Only warn where the subsystem should exist: ShouldCreateSubsystem skips processes that can never render.
			const EWorldType::Type WorldType = World->WorldType.GetValue();
			const bool bExpectsSubsystem = FApp::CanEverRender()
				&& (WorldType == EWorldType::Editor
					|| WorldType == EWorldType::Game
					|| WorldType == EWorldType::PIE);
			if (bExpectsSubsystem && CanDebugStateStream())
			{
				UE_LOGF(LogStateStream, Warning, "[GT]-State stream subsystem missing for world=[%p|%ls] with type=%d and initialized=%d - producer unavailable",
					World, *GetNameSafe(World), static_cast<int32>(WorldType), World->bIsWorldInitialized ? 1 : 0);
			}
		}
		return nullptr;
	}

	namespace Private
	{
		/** Enqueue the query system the handle's entity runs on the render consumer: the last argument, a lambda, called there
		 *  with the arguments before it */
		template<TFixedString Name, int32 NumArgs, typename EntityType, typename TupleType, uint32... CapturedIndices>
		void EnqueueQueryDispatch(const TStateStreamHandle<EntityType>& Handle, TupleType&& ArgsTuple, TIntegerSequence<uint32, CapturedIndices...>)
		{
			auto&& Op = ArgsTuple.template Get<NumArgs - 1>();
			static_assert(std::is_empty_v<std::decay_t<decltype(Op)>>,
				"Lambda must not capture any variables. Pass all data as preceding arguments.");

			// Wrap user lambda to skip EntityData: EnqueueQuerySystem provides it but user doesn't need it
			Handle.template EnqueueQuerySystem<Name, FRenderConsumerType>(
				Forward<decltype(ArgsTuple.template Get<CapturedIndices>())>(
					ArgsTuple.template Get<CapturedIndices>())...,
				[Op = Forward<decltype(Op)>(Op)](const EntityType&, auto&&... InArgs)
				{
					Op(Forward<decltype(InArgs)>(InArgs)...);
				});
		}

		/** ENQUEUE_RENDER_STATE implementation: enqueue a query update that will be executed on RT */
		template<TFixedString Name, typename EntityType, typename... AllArgs>
		void EnqueueQueryUpdate(const TStateStreamHandle<EntityType>& Handle, AllArgs&&... Args)
		{
			constexpr int32 NumArgs = sizeof...(AllArgs);
			static_assert(NumArgs > 0, "Requires at least a lambda argument.");

			EnqueueQueryDispatch<Name, NumArgs, EntityType>(
				Handle,
				ForwardAsTuple(Forward<AllArgs>(Args)...),
				TMakeIntegerSequence<uint32, NumArgs - 1>{});
		}
	}
}

#define ENQUEUE_RENDER_STATE(Name, Handle, ...) \
UE::StateStream::Private::EnqueueQueryUpdate<#Name>(Handle, __VA_ARGS__)

/**
 * Enqueue a render command whose render-thread body will (directly or transitively) run FScene::Update.
 *
 * Same call shape as ENQUEUE_RENDER_COMMAND: the macro takes the name and the scenes, and the caller
 * appends the render-thread lambda as the trailing call, e.g.
 *
 *   ENQUEUE_SCENE_UPDATE(FApplyWorldOffset, Scene)(
 *       [Scene](FRHICommandListImmediate& RHICmdList)
 *       {
 *           Scene->UpdateAllPrimitiveSceneInfos(RHICmdList);
 *       });
 *
 * Before the command is enqueued, this seals the state-stream game tick on the game thread for every
 * distinct world referenced by Scenes: the currently open game tick is closed and a new one opened, so
 * all game-thread writes that preceded this enqueue are published before the render thread consumes
 * them in FScene::Update. Game thread only, since sealing advances the game thread's producer tick. The sealed producers' tick locks
 * are held until the command is enqueued, so a write scope off the game thread (a release and its remove command) lands either in the
 * sealed tick or after the command: every scene update after a primitive's remove command consumes its release. From closed
 * (AutoRTFM) code the seal and the enqueue both run at commit, in that order and under the tick locks; an abort runs neither.
 *
 *   Name   - render command name (as for ENQUEUE_RENDER_COMMAND).
 *   Scenes - a single scene pointer, or a named forward-iterable range of them (a TArray<FSceneInterface*>,
 *            the TSet used by UpdateAllPrimitiveSceneInfosForScenes, or a TMap keyed by scene). Not a braced
 *            list: { Scene } cannot be deduced, and { SceneA, SceneB } splits into extra macro arguments.
 *            FSceneInterface must be a complete type at the call site (include SceneInterface.h).
 *
 * Like ENQUEUE_RENDER_COMMAND this expands to more than one statement and is not
 * wrapped in do/while(0); use it as a standalone statement (or inside braces), never as the unbraced body
 * of an if/for/while.
 */
#define ENQUEUE_SCENE_UPDATE(Name, Scenes) \
DECLARE_RENDER_COMMAND_TAG(UE_JOIN(FRenderCommandTag_, Name, __LINE__), Name) \
check(IsInGameThread()); \
UE::StateStream::Private::TSceneUpdateEnqueuer<UE_JOIN(FRenderCommandTag_, Name, __LINE__)>{ UE::StateStream::Private::CloseScenesTicks(Scenes) }
