// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Concepts/DerivedFrom.h"
#include "Containers/ArrayView.h"
#include "Mass/EntityElementTypes.h"
#include "Mass/EntityHandle.h"
#include "Mass/ExternalSubsystemTraits.h"
#include "Misc/EnumClassFlags.h"
#include "Misc/NotNull.h"
#include "Templates/SharedPointer.h"
#include "Templates/UnrealTypeTraits.h"
#include "UObject/NameTypes.h"

#include "MassRenderStateHelper.generated.h"

#define UE_API MASSENGINE_API

class FSceneInterface;
class UScriptStruct;
class UWorld;
struct FMassCreateRenderStateContext;
struct FMassDestroyRenderStateContext;
struct FMassEntityManager;
struct FMassRenderStateHelper;
struct FMassUpdateRenderStateContext;

namespace UE::Mass::Signals
{
	/** The entity-wide primitive rebuild sweep, raised by FMassPrimitiveRenderStateHelper::PostInvalidateRenderState. */
	inline const FName RenderStateDirty = FName(TEXT("RenderStateDirty"));
} // UE::Mass::Signals

enum class EMassSceneProxyCreationError
{
	None,
	WaitingPSOs,
	InvalidMesh
};

/**
 * The authored changes a render state can be told about, one bit per signal the render-state passes subscribe to.
 * UE::MassEngine::RenderState::GetChangeForSignal maps the signal names onto these bits.
 * A helper declares the bits it acts on through FMassRenderStateHelper::GetHandledChanges and never sees the others.
 * RenderStateDirty is the exception by design: it is the entity-wide primitive rebuild sweep, so every primitive kind on the entity handles it.
 */
enum class EMassRenderStateChange : uint16
{
	None = 0,
	Transform = 1 << 0,
	Mesh = 1 << 1,
	MeshVisualProperty = 1 << 2,
	Selection = 1 << 3,
	LevelEditingState = 1 << 4,
	RenderStateDirty = 1 << 5,
	LightDynamicProperty = 1 << 6,
	LightRenderStateInvalidated = 1 << 7,
	DecalVisualProperty = 1 << 8,
	DecalRenderStateInvalidated = 1 << 9,
};
ENUM_CLASS_FLAGS(EMassRenderStateChange);

/** What a kind's FMassRenderStateHelper::PreCreateRenderState tells the create rule before it looks at the gate. */
enum class EMassRenderStatePreCreateResult : uint8
{
	/** Nothing stands in the way: the create rule goes on. */
	Ready,
	/** Creation waits on something outside Mass: TryCreateRenderState answers Pending. */
	Pending,
	/** The entity has nothing left to present: TryCreateRenderState answers DestroyEntity. */
	NothingToPresent,
};

/** What the create pass does with an entity after FMassRenderStateHelper::TryCreateRenderState. */
enum class EMassRenderStateCreateResult : uint8
{
	/**
	 * Nothing is left to do, whether the render state was created, none is wanted, or none could be created:
	 * the entity gets the kind's created tag (GetSceneProxyCreatedTagType) and leaves the create query.
	 */
	Done,
	/**
	 * Creation waits on something outside Mass, PSO precaching for one:
	 * the entity stays untagged and is examined again next pass.
	 */
	Pending,
	/** The entity has nothing left to present and no other owner: the create pass destroys it. */
	DestroyEntity,
};

/** What the dirty pass does with an entity after FMassRenderStateHelper::ApplyChanges. */
enum class EMassRenderStateApplyResult : uint8
{
	/** The live proxy took the change in place, or there was nothing to push. */
	Applied,
	/**
	 * The proxy takes the change at construction only:
	 * the dirty pass destroys it and, if the entity carries the kind's created tag, clears it for the next create pass.
	 */
	RebuildProxy,
};

/**
 * Base of the fragments through which an entity carries render state.
 * Never added to an entity itself: each kind of render state derives its own fragment type,
 * which is how kinds coexist on one entity (an entity can carry a mesh, a light and a decal)
 * and how the generic passes query one kind at a time.
 * Nothing queries this base type and no derived type adds a member, which each derived type asserts on its size.
 * The C++ inheritance only shares the helper pointer and its accessors, and lets a pass view any kind's column through this type.
 * Each kind derives its own and names it in its binding (FMassRenderStateBinding::RenderStateFragmentType).
 * FMassPrimitiveRenderStateFragment below is the primitive kinds'.
 * A kind's setup adds its fragment holding a helper.
 * A bare one would fail the checks in every pass.
 */
USTRUCT()
struct FMassRenderStateFragmentBase : public FMassFragment
{
	GENERATED_BODY()

	FMassRenderStateFragmentBase() = default;

	/**
	 * Steals the helper so its destruction can be deferred.
	 * The render scene holds a raw pointer to a primitive helper's PrimitiveSceneData
	 * for as long as the removed FPrimitiveSceneInfo lives,
	 * which outlasts the removal render command itself, so ordering the release behind a render command is not sufficient.
	 * Hand the returned reference to the deferred-cleanup fence instead (see UMassDestroyRenderStateProcessor::Execute).
	 * That fence narrows the window rather than closing it - the FPrimitiveSceneInfo is not destroyed until the next FScene::Update,
	 * which the cleanup flush does not run - so do not treat it as a guarantee; the call site documents what remains.
	 */
	UE_API TSharedPtr<FMassRenderStateHelper> ReleaseRenderStateHelper();

	bool HasRenderStateHelper() const
	{
		return RenderStateHelper.IsValid();
	}

	template<UE::CDerivedFrom<FMassRenderStateHelper> T = FMassRenderStateHelper>
	const T& GetRenderStateHelper() const
	{
		checkf(RenderStateHelper, TEXT("Expecting the ptr to be set"));
		// The fragment type is the kind, so the helper it holds is the kind's helper.
		// Instanced structs are not an option because of the atomic members.
		return static_cast<T&>(*RenderStateHelper);
	}

	template<UE::CDerivedFrom<FMassRenderStateHelper> T = FMassRenderStateHelper>
	T& GetRenderStateHelper()
	{
		checkf(RenderStateHelper, TEXT("Expecting the ptr to be set"));
		return static_cast<T&>(*RenderStateHelper);
	}

	template<UE::CDerivedFrom<FMassRenderStateHelper> T, typename... TArgs>
	T* CreateRenderStateHelper(TArgs&&... InArgs)
	{
		checkf(!RenderStateHelper, TEXT("Render State Helper already exist"));
		TSharedPtr<T> CreatedRenderState = MakeShared<T>(Forward<TArgs>(InArgs)...);
		RenderStateHelper = CreatedRenderState;
		return CreatedRenderState.Get();
	}

private:
	TSharedPtr<FMassRenderStateHelper> RenderStateHelper = nullptr;
};

/**
 * The TSharedPtr makes the fragment non-trivially copyable.
 * A raw memcpy still relocates it correctly since the control block is heap-side.
 */
template<>
struct TMassFragmentTraits<FMassRenderStateFragmentBase> final
{
	enum
	{
		AuthorAcceptsItsNotTriviallyCopyable = true
	};
};

/**
 * The render state of an entity presenting one primitive:
 * a static mesh, or the instanced static mesh of an ISM group entity.
 * Holds an FMassPrimitiveRenderStateHelper,
 * beside the FMassRenderPrimitiveFragment and mesh desc fragments the mesh path derives with it.
 */
USTRUCT()
struct FMassPrimitiveRenderStateFragment : public FMassRenderStateFragmentBase
{
	GENERATED_BODY()
};

template<>
struct TMassFragmentTraits<FMassPrimitiveRenderStateFragment> final
{
	enum
	{
		AuthorAcceptsItsNotTriviallyCopyable = true
	};
};

/** The generic passes view every kind's fragment through the base type, so a derived fragment must add no members. */
static_assert(sizeof(FMassPrimitiveRenderStateFragment) == sizeof(FMassRenderStateFragmentBase)
	, "FMassPrimitiveRenderStateFragment must not add members to FMassRenderStateFragmentBase");

/**
 * One kind of render state, owned by the entity's render-state fragment and driven by the generic render-state passes.
 *
 * The passes know nothing about kinds: UMassCreateRenderStateProcessor, UMassRenderStateDirtyUpdateProcessor
 * and UMassDestroyRenderStateProcessor call this contract on whatever helper a render-state fragment holds.
 * The lifecycle rules are the same for every kind and live here, in the non-virtual entry points:
 * when a create is done, when a change is a rebuild, and what an invalidation releases.
 * TryCreateRenderState, ApplyChanges and DestroyRenderState leave the kind's created tag to their caller, which for the generic passes is the pass.
 * InvalidateRenderState and ReleaseRenderStateForRecreate clear it themselves, unless the kind refuses through PreInvalidateRenderState.
 * A kind implements the operations the rules call: its gate, whether it holds render state,
 * and how that state is created, updated in place and released.
 * Everything kind-specific is behind those,
 * from the renderer handle (a scene proxy or a state stream entity) to which changes it takes in place.
 * This base holds no lifecycle state: each kind keeps its gate and its handle.
 * A helper reads the entity's authored fragments by handle through the entity manager.
 * The derived fragments its setup added are present by the time any pass runs.
 *
 * Shared-from-this so the PSO precache completion task holds a weak reference across the helper's destruction.
 * Pin only guarantees the helper OBJECT is alive, not its entity.
 * The destroy path keeps released helpers alive until the render thread drains,
 * so the continuation may run against a dead EntityHandle;
 * it is safe only because it checks plain proxy-state members before any entity access.
 *
 * Every virtual is exported, not just the ones a derived class calls:
 * a subclass built in another module emits its own vtable, which references the base implementation of every slot it does not override.
 */
struct FMassRenderStateHelper : public TSharedFromThis<FMassRenderStateHelper>
{
public:
	UE_API FMassRenderStateHelper(FMassEntityHandle InEntityHandle, TNotNull<FMassEntityManager*> InEntityManager);
	virtual ~FMassRenderStateHelper() = default;

	//~ Begin entry points
	// Not virtual: the rules are the same for every kind.
	// A kind implements the operations further down.

	/**
	 * The create rule, batching through Context.
	 * Done when the kind already holds render state or its gate refuses one, and the kind's CreateRenderStateAfterGate otherwise.
	 * PreCreateRenderState runs first and can answer Pending or DestroyEntity ahead of both.
	 * The create pass calls this on every entity of the kind not yet carrying the kind's created tag.
	 */
	UE_API EMassRenderStateCreateResult TryCreateRenderState(FMassCreateRenderStateContext& Context);

	/**
	 * The change rule.
	 * The kind re-derives its state from the entity's authored fragments for Changes
	 * and pushes what its render state takes in place through Context.
	 * Returns RebuildProxy when the rest needs the render state rebuilt.
	 * The dirty pass then destroys it and clears the created tag if the entity carries it.
	 * A rebuild request is dropped when the kind holds no render state and its gate is closed:
	 * there is nothing to destroy and nothing to create.
	 */
	UE_API EMassRenderStateApplyResult ApplyChanges(EMassRenderStateChange Changes, FMassUpdateRenderStateContext& Context);

	/**
	 * Releases the render state, through Context when one is given and directly otherwise.
	 * The created tag is the caller's to clear.
	 */
	UE_API void DestroyRenderState(FMassDestroyRenderStateContext* Context);

	/**
	 * The invalidation rule: releases the render state now and clears the created tag,
	 * so the next create pass rebuilds it (see UE::MassEngine::Mesh::RefreshAllRenderStateEntities).
	 * The tag is cleared even with nothing held, so a kind that could not create when it was last tagged gets another look.
	 * A kind refuses an invalidation through PreInvalidateRenderState.
	 * Called for engine-wide invalidations no signal carries, such as a shader-map recompile completing.
	 * Synchronous on purpose: the caller may be reacting to a recompile the live render state must not dispatch through again.
	 */
	UE_API void InvalidateRenderState(FMassDestroyRenderStateContext* Context);

	/**
	 * The recreate rule: releases the render state now and clears the created tag, so the next create pass builds it again.
	 * PostInvalidateRenderState does not run: a primitive kind keeps its PSO precache and raises no RenderStateDirty.
	 * For a change that leaves what the kind derived from the entity's authored fragments current.
	 * The ISM processors call it when an instance is removed from its group or re-keyed.
	 * Returns whether the kind accepted, which it refuses through PreInvalidateRenderState.
	 * True does not mean render state was held: a kind that never refuses accepts with nothing to release.
	 */
	UE_API bool ReleaseRenderStateForRecreate(FMassDestroyRenderStateContext* Context);
	//~ End entry points

	/**
	 * The gate: whether the entity gets render state at all, from what it authors and what the process can render.
	 * Read by the create rule, and by the change rule once ApplyChangesInPlace returns, so it must be current by then.
	 */
	virtual bool ShouldCreateRenderState() const = 0;

	/** Whether the kind holds render state right now. */
	virtual bool IsRenderStateCreated() const = 0;

	/**
	 * The changes this kind acts on.
	 * The dirty pass hands a helper only these bits, so a light's radiance change never touches a mesh beside it.
	 */
	virtual EMassRenderStateChange GetHandledChanges() const = 0;

	/**
	 * The tag marking that this kind's create pass has run on the entity.
	 * It is the one the kind's binding names (FMassRenderStateBinding::SceneProxyCreatedTagType).
	 * One per kind because kinds coexist on one entity:
	 * a kind still Pending must not leave the create query because another kind finished,
	 * and a rebuild of one kind must not re-run the others.
	 */
	virtual TNotNull<const UScriptStruct*> GetSceneProxyCreatedTagType() const = 0;

	/**
	 * Called by FMassRenderStateFragmentBase::ReleaseRenderStateHelper right before the helper is handed off for deferred deletion.
	 * It drops every external registration that points back at the helper.
	 * Afterwards GetStaticMesh answers nullptr for the editor object-cache drain.
	 * The other getters still resolve the entity's fragments.
	 */
	UE_API virtual void OnReleased();

#if WITH_EDITOR
	/**
	 * Called when rendering comes up after this render state was set up (FCoreRenderDelegates::GetOnRenderingAvailable).
	 * The default clears the created tag if there is no proxy, so the next create pass retries. Kinds caching the rendering check re-derive it first.
	 */
	UE_API virtual void OnRenderingAvailable();
#endif // WITH_EDITOR

	UE_API virtual UWorld* GetWorld() const;
	UE_API virtual FSceneInterface* GetScene() const;

	UE_API FMassEntityManager& GetEntityManager() const;

	FMassEntityHandle GetEntityHandle() const
	{
		return EntityHandle;
	}

protected:
	/**
	 * Creates the render state, batching through Context.
	 * Called once the create rule found none held and the gate open.
	 * Done when nothing is left to do, even if nothing could be created, and Pending to be asked again next pass.
	 */
	virtual EMassRenderStateCreateResult CreateRenderStateAfterGate(FMassCreateRenderStateContext& Context) = 0;

	/**
	 * Re-derives the kind's state from the entity's authored fragments for Changes,
	 * and pushes what the render state takes in place through Context.
	 * Returns RebuildProxy when the rest is only taken at creation.
	 * A kind answers for the change alone: ApplyChanges drops a rebuild that has nothing to destroy and nothing to create.
	 */
	virtual EMassRenderStateApplyResult ApplyChangesInPlace(EMassRenderStateChange Changes, FMassUpdateRenderStateContext& Context) = 0;

	/**
	 * Releases the render state, through Context when one is given and directly otherwise.
	 * Called whether or not any is held.
	 */
	virtual void ReleaseRenderState(FMassDestroyRenderStateContext* Context) = 0;

	/**
	 * Optional, first in the create rule and ahead of the gate.
	 * Pending makes the pass retry, for a creation waiting on something outside Mass.
	 * NothingToPresent has the create pass destroy the entity.
	 * Ready unless a kind overrides it.
	 */
	UE_API virtual EMassRenderStatePreCreateResult PreCreateRenderState();

	/**
	 * Optional, called when the create rule answers Done because the gate refused the render state.
	 * For a kind that must remember the entity is tagged without render state.
	 */
	UE_API virtual void OnCreateGatedOut();

	/**
	 * Optional, called first by InvalidateRenderState and ReleaseRenderStateForRecreate.
	 * Returning false refuses either: nothing is released and the created tag stays.
	 * True unless a kind overrides it.
	 */
	UE_API virtual bool PreInvalidateRenderState();

	/**
	 * Optional, called last by an InvalidateRenderState that was not refused.
	 * The render state is released by then, and the created tag's removal is issued: deferred inside a processing window.
	 */
	UE_API virtual void PostInvalidateRenderState();

	/**
	 * Clears the kind's created tag: deferred inside a processing window, immediately outside one.
	 * InvalidateRenderState can be reached from engine callbacks outside any Mass processing window
	 * (FStaticMeshCompilingManager -> PostStaticMeshCompilation for one),
	 * where nothing is guaranteed to flush a deferred command.
	 * Removing the tag synchronously there is what keeps the recreate from being lost.
	 */
	UE_API void RemoveSceneProxyCreatedTag();

	FMassEntityHandle EntityHandle;
	TSharedRef<FMassEntityManager> EntityManager;
};

namespace UE::MassEngine::RenderState
{
	/** The signal names the dirty pass subscribes to, editor-only ones included only in editor builds. */
	UE_API TConstArrayView<FName> GetSubscribedSignals();

	/**
	 * The change bit a signal stands for.
	 * None for a signal the render-state passes do not subscribe to.
	 */
	UE_API EMassRenderStateChange GetChangeForSignal(FName SignalName);
}

#undef UE_API
