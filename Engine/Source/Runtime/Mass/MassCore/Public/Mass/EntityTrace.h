// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Mass/ProcessingTypes.h"
#include "Misc/NotNull.h"
#include "UObject/NameTypes.h"
#include "Trace/Config.h"
#include "Trace/Trace.h"

#define UE_API MASSCORE_API

#ifndef UE_MASS_TRACE_ENABLED
#define UE_MASS_TRACE_ENABLED (UE_TRACE_ENABLED && WITH_MASSENTITY_DEBUG && !IS_PROGRAM && !UE_BUILD_SHIPPING)
#endif

#if UE_MASS_TRACE_ENABLED

#include "UObject/WeakObjectPtr.h"
#include <atomic>

class UObject;
struct FMassEntityHandle;
struct FMassEntityManager;
struct FMassEntityQuery;
struct FMassArchetypeData;
struct FMassArchetypeHandle;
struct FMassArchetypeCompositionDescriptor;
class UMassProcessor;

namespace UE::Mass::Trace
{
	/**
	 * Co-owned trace metadata shared between an FMassEntityManager and its FMassArchetypeData instances.
	 * Shared ownership keeps externally retained archetypes safe past manager destruction without pinning the manager.
	 */
	struct FTraceOwnerInfo
	{
		/** Sentinel indicating no manager-specific recording time has been stored yet. */
		static constexpr double UnsetRecordingTime = -1.0;

		/** Sentinel indicating OwnerId has not yet been resolved and emitted for the current generation. */
		static constexpr uint64 UnresolvedOwnerIdGeneration = 0;

		void SetOwner(UObject* InOwner)
		{
			Owner = InOwner;
		}

		UObject* GetOwner() const
		{
			return Owner.Get();
		}

		void SetIsEditorWorld(const bool bInIsEditorWorld)
		{
			bIsEditorWorld.store(bInIsEditorWorld, std::memory_order_relaxed);
		}

		bool IsEditorWorld() const
		{
			return bIsEditorWorld.load(std::memory_order_relaxed);
		}

		void SetIsFilteredOut(const bool bInIsFilteredOut)
		{
			bIsFilteredOut.store(bInIsFilteredOut, std::memory_order_relaxed);
		}

		bool IsFilteredOut() const
		{
			return bIsFilteredOut.load(std::memory_order_relaxed);
		}

		void SetRecordingTime(const double InRecordingTime)
		{
			RecordingTime.store(InRecordingTime, std::memory_order_relaxed);
		}

		double GetRecordingTime() const
		{
			return RecordingTime.load(std::memory_order_relaxed);
		}

		void ResetRecordingTime()
		{
			RecordingTime.store(UnsetRecordingTime, std::memory_order_relaxed);
		}

		/**
		 * Sets or clears an explicit OwnerId override.
		 * Release-stores OwnerId before enabling bHasExplicitOwnerId so concurrent readers acquiring bHasExplicitOwnerId see the new ID.
		 * When clearing (InOwnerId == 0), resets generation and ID before releasing bHasExplicitOwnerId so hook resolution resumes cleanly.
		 */
		void SetExplicitOwnerId(const uint64 InOwnerId)
		{
			bIsFilteredOut.store(false, std::memory_order_relaxed);
			if (InOwnerId != 0)
			{
				OwnerId.store(InOwnerId, std::memory_order_release);
				bHasExplicitOwnerId.store(true, std::memory_order_release);
			}
			else
			{
				OwnerIdGeneration.store(UnresolvedOwnerIdGeneration, std::memory_order_release);
				OwnerId.store(0, std::memory_order_release);
				bHasExplicitOwnerId.store(false, std::memory_order_release);
			}
		}

		bool HasExplicitOwnerId() const
		{
			return bHasExplicitOwnerId.load(std::memory_order_acquire);
		}

		uint64 GetCachedOwnerId() const
		{
			return OwnerId.load(std::memory_order_acquire);
		}

		uint64 GetOwnerIdGeneration() const
		{
			return OwnerIdGeneration.load(std::memory_order_acquire);
		}

		/**
		 * Publishes a hook-resolved OwnerId and optionally stamps OwnerIdGeneration.
		 * Release-stores OwnerId and clears bPendingTraceObjectEmit before stamping OwnerIdGeneration so readers
		 * acquiring OwnerIdGeneration observe the published OwnerId and cleared pending flag.
		 */
		void StoreResolvedOwnerId(const uint64 InOwnerId, const bool bStampGeneration, const uint64 InGeneration)
		{
			OwnerId.store(InOwnerId, std::memory_order_release);
			if (bStampGeneration)
			{
				bPendingTraceObjectEmit.store(false, std::memory_order_release);
				OwnerIdGeneration.store(InGeneration, std::memory_order_release);
			}
		}

		void MarkPendingTraceObjectEmit()
		{
			bPendingTraceObjectEmit.store(true, std::memory_order_release);
		}

		bool IsPendingTraceObjectEmit() const
		{
			return bPendingTraceObjectEmit.load(std::memory_order_acquire);
		}

		/**
		 * Resets per-session recording time and pending-emit state.
		 * When bClearOwnerId is true and no explicit override is active, resets OwnerIdGeneration and OwnerId with release ordering.
		 */
		void ResetSessionState(const bool bClearOwnerId)
		{
			RecordingTime.store(UnsetRecordingTime, std::memory_order_relaxed);
			bPendingTraceObjectEmit.store(false, std::memory_order_release);
			if (bClearOwnerId && !bHasExplicitOwnerId.load(std::memory_order_acquire))
			{
				bIsFilteredOut.store(false, std::memory_order_relaxed);
				OwnerIdGeneration.store(UnresolvedOwnerIdGeneration, std::memory_order_release);
				OwnerId.store(0, std::memory_order_release);
			}
		}

	private:
		std::atomic<uint64> OwnerId{ 0 };
		std::atomic<uint64> OwnerIdGeneration{ UnresolvedOwnerIdGeneration };
		std::atomic<bool> bPendingTraceObjectEmit{ false };
		std::atomic<double> RecordingTime{ UnsetRecordingTime };
		TWeakObjectPtr<UObject> Owner;
		std::atomic<bool> bIsEditorWorld{ false };
		std::atomic<bool> bIsFilteredOut{ false };
		std::atomic<bool> bHasExplicitOwnerId{ false };
	};

	/**
	 * Hook bridging MassCore to Engine's FObjectTrace without adding an Engine dependency to MassCore.
	 * Bound by the MassEntity module on startup and cleared on shutdown.
	 * When bEmitTraceObject is false, only FObjectTrace::GetObjectId(Owner) and world trace filtering are queried so silent worlds stay out of Rewind Debugger.
	 * bOutDidEmitTraceObject is set true only when Owner is known to be recorded in ObjectTrace for this session.
	 * bOutIsFilteredOut is set true when Owner's world is excluded by FTraceFilter (CANNOT_TRACE_OBJECT).
	 */
	using FGetOwnerTraceIdFn = uint64 (*)(const UObject* Owner, bool bEmitTraceObject, bool& bOutDidEmitTraceObject, bool& bOutIsFilteredOut);
	UE_API extern std::atomic<FGetOwnerTraceIdFn> GetOwnerTraceIdHook;
} // namespace UE::Mass::Trace

UE_TRACE_CHANNEL_EXTERN(MassChannel, UE_API);

class FMassTrace : public FNoncopyable
{
public:
	struct FScopedQueryForEachTrace
	{
		FScopedQueryForEachTrace(const FMassEntityQuery* InQuery);
		~FScopedQueryForEachTrace();

		void ReportArchetype(const FMassArchetypeData& Archetype);
		const FMassEntityQuery* Query = nullptr;
		int32 ArchetypeCount = 0;
		int32 ChunkCount = 0;
		int32 EntityCount = 0;
		bool bShouldTrace = false;
	};

	/** Set the current world elapsed time (recording time) for subsequent trace events.
	 *  Should be called once per frame/phase from code that has UWorld access.
	 *  This allows Mass trace events to be aligned with the RewindDebugger's
	 *  ElapsedTime-based scrub time, which pauses when the simulation pauses. */
	UE_API static void SetRecordingTime(double InRecordingTime);

	/**
	 * Sets the recording time scoped to EntityManager's trace metadata so multiple worlds do not clobber each other.
	 * No-op when EntityManager is gated off by mass.TraceEditorWorlds.
	 */
	UE_API static void SetRecordingTime(const FMassEntityManager& EntityManager, double InRecordingTime);

	/** Resets the global fallback recording time back to the unset sentinel (-1.0). */
	UE_API static void ResetRecordingTime();

	/** Returns whether the mass.TraceEditorWorlds console variable is enabled. */
	UE_API static bool IsEditorWorldTracingEnabled();

	/** Returns whether EntityManager is permitted to emit trace events under mass.TraceEditorWorlds, independent of MassChannel state. */
	UE_API static bool IsManagerAllowedToTrace(const FMassEntityManager& EntityManager);

	/** Returns whether MassChannel is enabled and EntityManager is permitted to emit trace events. */
	UE_API static bool ShouldTraceManager(const FMassEntityManager& EntityManager);

	/**
	 * Advance the owner-id generation counter so cached per-manager ObjectTrace IDs are refreshed.
	 * Must be called whenever FObjectTrace::Reset() invalidates existing object-id annotations.
	 */
	UE_API static void AdvanceOwnerIdGeneration();

	/** Returns the current owner-id generation counter (starts at 1, skips 0 on wrap). */
	UE_API static uint64 GetOwnerIdGeneration();

	/**
	 * Resolves OwnerInfo's ObjectTrace ID for an entity trace emit.
	 * Returns 0 when OwnerInfo is null.
	 * On the game thread, invokes GetOwnerTraceIdHook to emit TRACE_OBJECT(Owner) and stamps OwnerIdGeneration on success.
	 * Off the game thread, marks a pending emit for the next game-thread PrewarmOwnerId or ResolveAndEmitOwnerId call and returns the cached ID.
	 */
	UE_API static uint64 ResolveAndEmitOwnerId(UE::Mass::Trace::FTraceOwnerInfo* OwnerInfo);

	/**
	 * Prewarms OwnerInfo's cached ObjectTrace ID on the game thread without emitting TRACE_OBJECT(Owner) for silent worlds.
	 * If a worker thread previously flagged a pending emit via ResolveAndEmitOwnerId, flushes TRACE_OBJECT(Owner) and stamps OwnerIdGeneration.
	 * Returns 0 when OwnerInfo is null.
	 */
	UE_API static uint64 PrewarmOwnerId(UE::Mass::Trace::FTraceOwnerInfo* OwnerInfo);

	UE_API static uint64 OutputBeginPhaseWithID(const TCHAR* PhaseName);
	UE_API static void OutputBeginPhaseRegion(const TCHAR* PhaseName);
	UE_API static void OutputEndPhaseRegion(const TCHAR* PhaseName);
	UE_API static void OutputEndPhaseRegion(uint64 PhaseId);

	/** Only valid for the canonical phases - PhaseId is interpreted as an EMassProcessingPhase value. */
	UE_API static void OnPhaseBegin(uint64 PhaseId);
	UE_API static void OnPhaseEnd(uint64 PhaseId);

	UE_API static void OnPhaseBegin(FName PhaseName);
	UE_API static void OnPhaseEnd(FName PhaseName);

	UE_API static uint64 OutputRegisterArchetype(uint64 ArchetypeID, const FMassArchetypeCompositionDescriptor& CompositionDescriptor);
	UE_API static uint64 RegisterArchetype(const FMassArchetypeHandle& ArchetypeHandle);
	UE_API static uint64 RegisterArchetype(const FMassArchetypeData& Data);

	/**
	 * Advance the per-trace-session generation counter so subsequent FMassTrace::RegisterArchetype
	 * calls will emit a RegisterMassArchetype event the first time they see each archetype.
	 * Must be called by trace-session lifecycle hooks (e.g. FTraceAuxiliary::OnTraceStarted)
	 * BEFORE any bulk archetype re-registration so the emitted events carry the new generation.
	 */
	UE_API static void AdvanceRegistrationGeneration();

	UE_API static void OutputRegisterFragment(const UScriptStruct* Struct);
	UE_API static void RegisterFragment(const UScriptStruct* Struct);

	UE_API static void EntityCreated(FMassEntityHandle Entity, const FMassArchetypeData& Archetype);

	/** Emits bulk entity creation events for Entities in fixed-size chunks tagged with Archetype's owner ID. */
	UE_API static void EntitiesCreated(TConstArrayView<FMassEntityHandle> Entities, const FMassArchetypeData& Archetype);

	UE_API static void EntityMoved(FMassEntityHandle Entity, const FMassArchetypeData& NewArchetype);

	/** Emits entity move events for Entities into NewArchetype, resolving the owner ID and recording time once for the batch. */
	UE_API static void EntitiesMoved(TConstArrayView<FMassEntityHandle> Entities, const FMassArchetypeData& NewArchetype);

	/** Emits a destroy event for Entity tagged with EntityManager's owner ID and gated by mass.TraceEditorWorlds. */
	UE_API static void EntityDestroyed(FMassEntityHandle Entity, const FMassEntityManager& EntityManager);

	/** Emits bulk destroy events for Entities in fixed-size chunks tagged with EntityManager's owner ID and gated by mass.TraceEditorWorlds. */
	UE_API static void EntitiesDestroyed(TConstArrayView<FMassEntityHandle> Entities, const FMassEntityManager& EntityManager);

	UE_API static void QueryCreated(const FMassEntityQuery* Query);
	UE_API static void QueryDestroyed(const FMassEntityQuery* Query);
	UE_API static void QueryRegisteredToProcessor(const FMassEntityQuery* Query, TNotNull<const UMassProcessor*> Processor);
	UE_API static void QueryArchetypeAdded(const FMassEntityQuery* Query, const FMassArchetypeHandle& Archetype);
};

#define UE_TRACE_MASS_ARCHETYPE_CREATED(Archetype) \
	FMassTrace::RegisterArchetype(Archetype);

#define UE_TRACE_MASS_ENTITY_CREATED(Entity, Archetype) \
	FMassTrace::EntityCreated(Entity, Archetype);

#define UE_TRACE_MASS_ENTITIES_CREATED(EntityHandles, Archetype) \
	FMassTrace::EntitiesCreated(EntityHandles, Archetype);

#define UE_TRACE_MASS_ENTITY_MOVED(Entity, NewArchetype) \
	FMassTrace::EntityMoved(Entity, NewArchetype);

#define UE_TRACE_MASS_ENTITIES_MOVED(EntityHandles, NewArchetype) \
	FMassTrace::EntitiesMoved(EntityHandles, NewArchetype);

#define UE_TRACE_MASS_ENTITY_DESTROYED(Entity, EntityManager) \
	FMassTrace::EntityDestroyed(Entity, EntityManager);

#define UE_TRACE_MASS_ENTITIES_DESTROYED(EntityHandles, EntityManager) \
	FMassTrace::EntitiesDestroyed(EntityHandles, EntityManager);
#define UE_TRACE_MASS_PHASE_BEGIN(PhaseID) \
	FMassTrace::OnPhaseBegin(PhaseID);

#define UE_TRACE_MASS_PHASE_END(PhaseID) \
	FMassTrace::OnPhaseEnd(PhaseID);

#define UE_TRACE_MASS_PHASE_BEGIN_NAMED(PhaseName) \
	FMassTrace::OnPhaseBegin(PhaseName);

#define UE_TRACE_MASS_PHASE_END_NAMED(PhaseName) \
	FMassTrace::OnPhaseEnd(PhaseName);

#define UE_TRACE_MASS_QUERY_CREATED() \
	FMassTrace::QueryCreated(this);

#define UE_TRACE_MASS_QUERY_DESTROYED() \
	FMassTrace::QueryDestroyed(this);

#define UE_TRACE_MASS_QUERY_REGISTERED_TO_PROCESSOR(Processor) \
	FMassTrace::QueryRegisteredToProcessor(this, Processor);

#define UE_TRACE_MASS_QUERY_ARCHETYPE_ADDED(Archetype) \
	FMassTrace::QueryArchetypeAdded(this, Archetype);

#define UE_TRACE_MASS_SET_RECORDING_TIME(RecordingTime) \
	FMassTrace::SetRecordingTime(RecordingTime);

#define UE_TRACE_MASS_SET_MANAGER_RECORDING_TIME(EntityManager, RecordingTime) \
	FMassTrace::SetRecordingTime(EntityManager, RecordingTime);

#define UE_TRACE_SCOPED_MASS_QUERY_FOR_EACH() \
	FMassTrace::FScopedQueryForEachTrace _ScopedQueryForEachTrace(this);

#define UE_TRACE_SCOPED_MASS_QUERY_FOR_EACH_REPORT_ARCHETYPE(Archetype) \
	_ScopedQueryForEachTrace.ReportArchetype(Archetype);

#else //UE_MASS_TRACE_ENABLED

#define UE_TRACE_MASS_ARCHETYPE_CREATED(PhaseID)
#define UE_TRACE_MASS_ENTITY_CREATED(Entity, Archetype)
#define UE_TRACE_MASS_ENTITIES_CREATED(EntityHandles, Archetype)
#define UE_TRACE_MASS_ENTITY_MOVED(Entity, NewArchetype)
#define UE_TRACE_MASS_ENTITIES_MOVED(EntityHandles, NewArchetype)
#define UE_TRACE_MASS_ENTITY_DESTROYED(Entity, EntityManager)
#define UE_TRACE_MASS_ENTITIES_DESTROYED(EntityHandles, EntityManager)
#define UE_TRACE_MASS_PHASE_BEGIN(PhaseID)
#define UE_TRACE_MASS_PHASE_END(PhaseID)
#define UE_TRACE_MASS_PHASE_BEGIN_NAMED(PhaseName)
#define UE_TRACE_MASS_PHASE_END_NAMED(PhaseName)
#define UE_TRACE_MASS_QUERY_CREATED()
#define UE_TRACE_MASS_QUERY_DESTROYED()
#define UE_TRACE_MASS_QUERY_REGISTERED_TO_PROCESSOR(Processor)
#define UE_TRACE_MASS_QUERY_ARCHETYPE_ADDED(Archetype)
#define UE_TRACE_MASS_SET_RECORDING_TIME(RecordingTime)
#define UE_TRACE_MASS_SET_MANAGER_RECORDING_TIME(EntityManager, RecordingTime)
#define UE_TRACE_SCOPED_MASS_QUERY_FOR_EACH()
#define UE_TRACE_SCOPED_MASS_QUERY_FOR_EACH_REPORT_ARCHETYPE(Archetype)

#endif //UE_MASS_TRACE_ENABLED

#undef UE_API
