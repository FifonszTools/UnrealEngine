// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_EDITOR

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Queue.h"
#include "Containers/Set.h"
#include "Delegates/IDelegateInstance.h"
#include "HAL/CriticalSection.h"
#include "Misc/Guid.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/WeakObjectPtr.h"
#include <atomic>

#define UE_API MATERIALBUILD_API

class FEditPropertyChain;
class FMaterial;
class FMaterialShaderMapId;
class UMaterial;
class UMaterialInterface;
class UObject;
struct FMaterialTranslationAsyncLookup;

/**
 * Tracks material resources whose shader caching has begun but waits on asynchronous work (e.g. a DDC lookup) before
 * FMaterial::FinishCacheShaders can run without blocking. Such a resource is pending until FinishCacheShaders runs for it,
 * either once its work is done (ProcessReady), when something needs it (FinishPendingFor, FinishAll), or directly.
 *
 * Threading: everything is game thread only, except MarkReady (called by the asynchronous work) and GetNumPending.
 * Only game thread resources are ever pending, so queries made on other threads report nothing pending and removals
 * are no-ops there. Asynchronous work refers to a pending resource by token only, so it never touches an FMaterial
 * that may have been destroyed or cached again in the meantime.
 *
 * Once a pending resource is finished, its owner is published on the next ProcessReady or FinishAll: uniform expressions
 * are recached, primitives using it recreate their render state, and owners that deferred their shader map derived data
 * (see DeferShaderMapDerivedData) update it.
 *
 * Edits never finish a pending resource. Finishing translates the current source under the shader map id computed when the
 * cache began, which is only valid while nothing that id covers has changed. Edit notifications do not tell whether the change
 * happened yet: UObject::PreEditChange calls Modify, and UMaterialExpression::PostEditChangeProperty calls PreEditChange on its
 * material after changing the expression. So any edit notification of something a pending resource reads cancels it instead,
 * see CancelForEdit. Its owner caches again when the edit is done, or on the next ProcessReady, see RecacheCancelledFor and
 * RecacheCancelledOwners.
 */
class FMaterialAsyncCacheTracker
{
public:
	UE_API static FMaterialAsyncCacheTracker& Get();

	/** While alive, lets FMaterial::BeginCacheShaders leave the caches it begins pending. Has no effect off the game thread. */
	class FAllowPendingScope
	{
	public:
		// Exported for Engine's MaterialAsyncCacheRecoveryTests.
		UE_API FAllowPendingScope();
		UE_API ~FAllowPendingScope();
		UE_NONCOPYABLE(FAllowPendingScope);

	private:
		const bool bActive;
	};

	/** Keeps deferred derived data intact while old resources are replaced, including calls re-entered through getters. */
	class FResourceCacheScope
	{
	public:
		UE_API explicit FResourceCacheScope(const UMaterialInterface& InOwner);
		UE_API ~FResourceCacheScope();
		UE_NONCOPYABLE(FResourceCacheScope);

	private:
		const UMaterialInterface& Owner;
		bool bAddedOwner = false;
	};

	UE_API bool EnterAllowPendingScope();
	UE_API void LeaveAllowPendingScope(bool bActive);
	UE_API bool EnterResourceCacheScope(const UMaterialInterface& Owner);
	UE_API void LeaveResourceCacheScope(const UMaterialInterface& Owner, bool bAddedOwner);

	/**
	 * Used by FMaterial::FinishCacheShaders around running the completion of a material.
	 *
	 * On construction, a pending material stops being pending, so FinishPendingFor, ProcessReady and FinishAll do not finish it
	 * again while its completion runs. Its entry stays, because the translation in the completion takes the lookup from it.
	 * On destruction, the entry is dropped, which cancels the lookup if the completion did not take it, and the owner is queued
	 * for publishing.
	 *
	 * Anything the completion calls (getters, compile job submission) can re-enter FinishCacheShaders for the same material. That
	 * nested scope finds the material no longer pending and does nothing, so only the outermost scope drops the entry, once the
	 * completion is done with the lookup.
	 */
	class FFinishScope
	{
	public:
		UE_API explicit FFinishScope(const FMaterial& InMaterial);
		UE_API ~FFinishScope();
		UE_NONCOPYABLE(FFinishScope);

	private:
		const FMaterial& Material;
		const bool bWasPending;
	};

	/** Whether a FAllowPendingScope is alive. */
	UE_API bool IsPendingAllowed() const;

	/**
	 * Leaves Material pending on an asynchronous lookup of its MIR translation with ShaderMapId, which its translation consumes
	 * once FinishCacheShaders runs. Returns false, without starting anything, when the translation is not read from the DDC.
	 */
	UE_API bool BeginTranslationLookup(FMaterial& Material, const FMaterialShaderMapId& ShaderMapId);

	/** Whether Material is pending. */
	UE_API bool IsPending(const FMaterial& Material) const;

	/**
	 * Whether any resource Interface renders with is pending: its own, or for an instance without a static permutation, those
	 * of its parents up to the first one that has its own resources. Answers on the game thread and the parallel game thread, false
	 * elsewhere. On the parallel game thread, resources being finished count as pending too: their shader maps are not installed
	 * until their completion is done.
	 */
	UE_API bool HasPendingDependency(const UMaterialInterface& Interface) const;

	/** Whether finishing Material would not block on its asynchronous work, which is the case for any resource that is not pending. */
	UE_API bool IsAsyncWorkComplete(const FMaterial& Material) const;

	/** Forgets Material and cancels its asynchronous work, e.g. because its compilation is cancelled or it is destroyed. */
	UE_API void Remove(const FMaterial& Material);

	/** Records a rejected attempt before it stops being counted. Never recaches or calls back on the active finish stack. */
	UE_API void QueueRejectedCacheAttempt(const FMaterial& Material, UMaterialInterface* Owner, UMaterial* BaseMaterial, const FGuid& BaseMaterialId);

	/** The translation lookup of Material, while it is pending or being finished. Exported for Engine's MaterialAsyncCacheRecoveryTests. */
	UE_API FMaterialTranslationAsyncLookup* FindTranslationLookup(const FMaterial& Material) const;

	/** Takes the translation lookup of Material away from it, for its translation to consume. */
	TSharedPtr<FMaterialTranslationAsyncLookup> TakeTranslationLookup(const FMaterial& Material);

	/**
	 * Defers UMaterialInterface::UpdateShaderMapDerivedData while a dependency is pending, cancelled or being recached.
	 * Returns false, without deferring, when none of those states applies or off the game thread.
	 */
	UE_API bool DeferShaderMapDerivedData(UMaterialInterface& Interface);

	/** Whether the shader map derived data of Interface is deferred and not updated yet. Game thread only, false elsewhere. */
	UE_API bool IsDerivedDataDeferred(const UMaterialInterface& Interface) const;

	/**
	 * Finishes the pending resources Interface renders with (see HasPendingDependency), blocking on their asynchronous work, and
	 * updates its deferred shader map derived data. See UMaterialInterface::FinishPendingShaderMaps. Outside a completion or recache,
	 * fails a check (see CheckFinished) if anything is left, since callers read the results right after.
	 */
	UE_API void FinishPendingFor(const UMaterialInterface& Interface);

	/**
	 * Names what keeps the shader maps Interface renders with, or its own shader map derived data, from being final: a pending,
	 * cancelled or recaching resource, or deferred derived data. Null when they are final. Game thread only, null elsewhere.
	 * Exported for Engine's MaterialAsyncCacheRecoveryTests.
	 */
	UE_API const TCHAR* FindUnfinishedState(const UMaterialInterface& Interface) const;

	/** Fails a check naming Context, Interface and the state when FindUnfinishedState reports one. */
	UE_API void CheckFinished(const UMaterialInterface& Interface, const TCHAR* Context) const;

	/**
	 * Finishes the pending resources whose asynchronous work is done and publishes them. With a TimeSlice in seconds above zero, stops
	 * finishing once it is used (after at least one, if any is ready) and leaves the rest for the next call.
	 */
	UE_API void ProcessReady(float TimeSlice = 0.0f);

	/** Finishes every pending resource, blocking on its asynchronous work, and publishes them. */
	UE_API void FinishAll();

	/** Cancels all asynchronous work and stops tracking. Called by the shader compiling manager on shutdown, before the DDC is torn down. */
	UE_API void Shutdown();

	/**
	 * Cancels the pending resources that read Object, because it is about to change or has changed: for a material interface,
	 * its own resources and those of the instances inheriting from it; for a material's expressions or editor only data, those
	 * of the material; for a material function or parameter collection, those whose shader map id references it. Their owners
	 * stay without shader maps for those resources until they cache them again: at the end of the edit (see RecacheCancelledFor),
	 * or on the next ProcessReady. Game thread only. Called for every UObject::Modify and pre edit change notification, and by edits
	 * that bypass both.
	 */
	UE_API void CancelForEdit(const UObject& Object);

	/**
	 * Changes on every edit CancelForEdit observes, whether or not it cancelled anything. Zero while edits are not observed (before
	 * the first tracked resource registers the edit delegates), so an unchanged non-zero value means no notified edit happened.
	 * Game thread only.
	 */
	UE_API uint64 GetEditGeneration() const;

	/**
	 * Caches again the owners Interface or its inheriting instances whose resources were cancelled by an edit and not cached since.
	 * Called once an edit of Interface is done, which is only known where it ends, in its PostEditChangeProperty.
	 */
	UE_API void RecacheCancelledFor(const UMaterialInterface& Interface);

	/**
	 * Validates cancelled source identities before acquiring resources or building keys. When bCanRegenerateBaseId is true,
	 * Interface must be a base material whose BeginCacheResourceShadersForRendering will regenerate its id if this returns true.
	 * Otherwise any required base-material renewal is performed here. Game thread only.
	 */
	UE_API bool PrepareForResourceCache(UMaterialInterface& Interface, bool bCanRegenerateBaseId = false);

	/** Called after source identity validation, while a replacement scope protects the resources being cached. */
	UE_API void NotifyResourcesCached(const UMaterialInterface& Interface);

	/**
	 * Number of resources that are pending or being finished, plus owners of finished ones that are not published yet and owners whose
	 * cancelled resources are not cached again yet, plus deferred derived-data updates until those updates return. Any thread.
	 */
	int32 GetNumPending() const
	{
		return NumOutstanding.load(std::memory_order_acquire);
	}

private:
	struct FEntry
	{
		uint64 Token = 0;
		const UMaterialInterface* Owner = nullptr;
		TSharedPtr<FMaterialTranslationAsyncLookup> TranslationLookup;
		/** State ids of the functions and parameter collections in the shader map id, see CancelForEdit. */
		TArray<FGuid> ReferencedFunctions;
		TArray<FGuid> ReferencedParameterCollections;
		/** The graph identity the cache began with, before an edit or reparent can change the owner. */
		TWeakObjectPtr<UMaterial> BaseMaterial;
		FGuid BaseMaterialId;
		/** Set while FinishCacheShaders runs for the resource, which then is no longer pending but its translation can still take the lookup. */
		bool bFinishing = false;
		/** Rejected during translation; EndFinish must not publish it as a completed cache. */
		bool bRejected = false;
	};

	/** Source identity of a cancelled resource, retained even if its instance changes parent or loses its own resources. */
	struct FCancelledResource
	{
		TWeakObjectPtr<UMaterial> BaseMaterial;
		FGuid BaseMaterialId;
	};

	/**
	 * The cancelled resources of an owner. Caching them under an unchanged shader map id is only safe if the edit cannot have changed
	 * source the id does not capture yet, e.g. a material graph whose state id is only renewed by its PostEditChangeProperty. That is
	 * the case for instance-only edits: inherited static parameters and overrides are part of the id.
	 */
	struct FCancelledOwner
	{
		TArray<FCancelledResource> Resources;
		bool bSourceMayHaveChanged = false;
	};

	/** Signals that the asynchronous work of the resource pending with Token is done. Any thread. */
	void MarkReady(uint64 Token);

	/** Starts finishing Material, see FFinishScope. Returns whether it was pending, which it no longer is. */
	bool BeginFinish(const FMaterial& Material);

	/** Ends finishing Material with what BeginFinish returned, see FFinishScope. */
	void EndFinish(const FMaterial& Material, bool bWasPending);

	/**
	 * Removes Material from the pending lookups, leaving its entry. When bFinishing, it moves to FinishingByOwner and stays counted
	 * in NumPending until EndFinish.
	 */
	void RemovePending(const FMaterial& Material, const FEntry& Entry, bool bFinishing);

	/** Finishes the resources of Tokens that are still pending. */
	void FinishMaterials(TConstArrayView<uint64> Tokens);

	/** Publishes the owners of the resources finished since the last call and updates the deferred derived data that became ready. */
	void Publish();

	/** Gathers the interfaces whose resources Interface renders with, see HasPendingDependency. */
	static void GatherResourceOwners(const UMaterialInterface& Interface, TArray<const UMaterialInterface*, TInlineAllocator<4>>& OutOwners);

	/** Whether Owner is Interface or an instance inheriting from it. */
	static bool InheritsFrom(const UMaterialInterface& Owner, const UMaterialInterface& Interface);

	/** Queues Owner for publishing, see Publish. */
	void QueueForPublish(UMaterialInterface& Owner);

	void RegisterEditDelegates();
	void HandlePreEditChange(UObject* Object, const FEditPropertyChain& PropertyChain);
	void HandleObjectModified(UObject* Object);

	/** Records further source edits even when all affected lookups were already cancelled. Null means a conservative dependency edit. */
	void InvalidateCancelledSources(const UMaterial* EditedBase = nullptr);

	/** Cancels the pending resources whose entry matches Predicate, see CancelForEdit. EditedInstance is the edited object if it is an instance. */
	void CancelPendingForEdit(TFunctionRef<bool(const FEntry&)> Predicate, const UMaterialInterface* EditedInstance = nullptr);

	/** Whether a resource Interface renders with (see HasPendingDependency) was cancelled by an edit and not cached since. Game thread only. */
	bool HasCancelledDependency(const UMaterialInterface& Interface) const;

	/** Collects every captured base graph identity that still needs renewal, not just the first resource whose full key changed. */
	static void GatherMaterialsToRenew(const FCancelledOwner& CancelledOwner, TArray<UMaterial*, TInlineAllocator<4>>& OutMaterials);

	/** Recaches all cancelled owners, the rendering dependencies of Interface, or its descendants at edit end. */
	void RecacheCancelledOwners(const UMaterialInterface* Interface = nullptr, bool bIncludeDescendants = false);

	/** Whether a dependency is inside a cancelled-owner recache, before its replacement shaders are ready. Game thread only. */
	bool HasRecachingDependency(const UMaterialInterface& Interface) const;

	/** Whether a resource Interface renders with is running its completion, before its shader map is installed. Game thread only. */
	bool HasFinishingDependency(const UMaterialInterface& Interface) const;

	/** Recaches a batch without letting nested getters consume its deferred derived data before replacement shaders are ready. */
	void RecacheOwners(TConstArrayView<UMaterialInterface*> Owners, TConstArrayView<UMaterial*> MaterialsToRenew);

	/** Caches Owner again and queues it for publishing. */
	void Recache(UMaterialInterface& Owner);

	TMap<const FMaterial*, FEntry> Entries;
	TMap<uint64, FMaterial*> PendingByToken;
	TMultiMap<const UMaterialInterface*, FMaterial*> PendingByOwner;
	/** Resources being finished, see FFinishScope. */
	TMultiMap<const UMaterialInterface*, const FMaterial*> FinishingByOwner;
	/** Only the game thread writes PendingByOwner and FinishingByOwner, under this lock: the parallel game thread reads them in HasPendingDependency while the game thread can run iterations of the same parallel for. */
	mutable FRWLock PendingByOwnerLock;
	TQueue<uint64, EQueueMode::Mpsc> ReadyTokens;
	TSet<TWeakObjectPtr<UMaterialInterface>> FinishedOwners;
	TSet<TWeakObjectPtr<UMaterialInterface>> DeferredDerivedData;
	TMap<TWeakObjectPtr<UMaterialInterface>, FCancelledOwner> CancelledOwners;
	/** Stack-scoped recache batches, game thread only. Nested batches remove only their own marks. */
	TSet<const UMaterialInterface*> RecachingOwners;
	FDelegateHandle PreEditChangeHandle;
	FDelegateHandle ObjectModifiedHandle;
	/** Resources that are pending or being finished, for HasPendingDependency. */
	std::atomic<int32> NumPending = 0;
	/**
	 * Same, plus owners in FinishedOwners, being published or in CancelledOwners, and deferred derived-data updates (including those
	 * currently running), for GetNumPending. A zero count must not let parallel readers copy an empty deferred sampling cache.
	 */
	std::atomic<int32> NumOutstanding = 0;
	uint64 NextToken = 1;
	uint64 EditGeneration = 1;
	int32 AllowPendingDepth = 0;
	/**
	 * Number of FinishCacheShaders completions on the game thread stack, untracked full-map and prefetch ones included. While
	 * non-zero, recovery is deferred (bCheckCancelledOwners): recaching an owner can destroy the FMaterialResource whose completion
	 * is running. A count, not a flag, because completions nest through getters that finish other resources.
	 */
	int32 FinishDepth = 0;
	/** Set when a resource stops being pending or a cancelled one is cached again, which can make deferred derived data ready. */
	bool bPendingRemoved = false;
	/** Set when resources are cancelled, for the next ProcessReady to cache them again if no edit did by then. */
	bool bCheckCancelledOwners = false;
	bool bShutDown = false;
};

#undef UE_API

#endif // WITH_EDITOR
