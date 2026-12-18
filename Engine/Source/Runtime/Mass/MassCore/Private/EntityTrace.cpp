// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Mass/EntityTrace.h"

#if UE_MASS_TRACE_ENABLED

#include "MassArchetypeData.h"
#include "Mass/ArchetypeTypes.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityQuery.h"
#include "Mass/EntityUtils.h"
#include "Mass/Processor.h"
#include "Mass/Debugger.h"
#include "CoreGlobals.h"
#include "HAL/IConsoleManager.h"

#include "Trace/Trace.inl"

#include <atomic>

namespace UE::Mass::Trace
{
std::atomic<FGetOwnerTraceIdFn> GetOwnerTraceIdHook{ nullptr };

static bool bTraceEditorWorldsCVar = false;
static std::atomic<bool> GTraceEditorWorlds{ false };
static FAutoConsoleVariableRef CVarTraceEditorWorlds(
	TEXT("mass.TraceEditorWorlds")
	, bTraceEditorWorldsCVar
	, TEXT("When true, Mass trace events are emitted for Editor/EditorPreview worlds and UMassEntityEditorSubsystem. Defaults to false.")
	, FConsoleVariableDelegate::CreateLambda([](IConsoleVariable* Var)
	{
		GTraceEditorWorlds.store(Var->GetBool(), std::memory_order_relaxed);
	})
	, ECVF_Default);
static const bool bInitTraceEditorWorlds = []()
{
	GTraceEditorWorlds.store(bTraceEditorWorldsCVar, std::memory_order_relaxed);
	return true;
}();

static std::atomic<double> GMassRecordingTime{ -1.0 };

/**
 * Monotonically increasing owner-id generation bumped whenever FObjectTrace::Reset() clears UObject trace-id annotations.
 * Starts at 1 and skips 0 on wrap so 0 remains the never-resolved sentinel.
 */
static std::atomic<uint64> GOwnerIdGeneration{ 1 };

static FORCEINLINE bool IsOwnerAllowedToTrace(const FTraceOwnerInfo* OwnerInfo)
{
	return GTraceEditorWorlds.load(std::memory_order_relaxed) || OwnerInfo == nullptr || !OwnerInfo->IsEditorWorld();
}

static FORCEINLINE bool ShouldTraceOwner(const FTraceOwnerInfo* OwnerInfo)
{
	return UE_TRACE_CHANNELEXPR_IS_ENABLED(MassChannel)
		&& IsOwnerAllowedToTrace(OwnerInfo)
		&& (OwnerInfo == nullptr || !OwnerInfo->IsFilteredOut());
}

static FORCEINLINE double GetEffectiveRecordingTime(const FTraceOwnerInfo* OwnerInfo)
{
	if (OwnerInfo != nullptr)
	{
		const double ManagerTime = OwnerInfo->GetRecordingTime();
		if (ManagerTime >= 0.0)
		{
			return ManagerTime;
		}
	}
	return GMassRecordingTime.load(std::memory_order_relaxed);
}

static uint64 ResolveOwnerIdInternal(FTraceOwnerInfo* OwnerInfo, const bool bEmitTraceObject)
{
	if (OwnerInfo == nullptr)
	{
		return 0;
	}
	if (OwnerInfo->HasExplicitOwnerId())
	{
		return OwnerInfo->GetCachedOwnerId();
	}

	const uint64 CurrentGeneration = GOwnerIdGeneration.load(std::memory_order_acquire);
	const bool bGenerationStale = OwnerInfo->GetOwnerIdGeneration() != CurrentGeneration;
	if (bGenerationStale)
	{
		if (IsInGameThread())
		{
			if (const FGetOwnerTraceIdFn Hook = GetOwnerTraceIdHook.load(std::memory_order_acquire))
			{
				const bool bShouldEmit = bEmitTraceObject || OwnerInfo->IsPendingTraceObjectEmit();
				bool bDidEmitTraceObject = false;
				bool bIsFilteredOut = false;
				const uint64 ResolvedId = Hook(OwnerInfo->GetOwner(), bShouldEmit, bDidEmitTraceObject, bIsFilteredOut);
				OwnerInfo->SetIsFilteredOut(bIsFilteredOut);
				OwnerInfo->StoreResolvedOwnerId(ResolvedId, bShouldEmit && bDidEmitTraceObject, CurrentGeneration);
				return ResolvedId;
			}
		}
		else if (bEmitTraceObject)
		{
			// Defer TRACE_OBJECT(Owner) until the next game-thread PrewarmOwnerId or ResolveAndEmitOwnerId call so worker-only worlds still appear in Rewind Debugger.
			OwnerInfo->MarkPendingTraceObjectEmit();
		}
	}
	else if (!bEmitTraceObject && IsInGameThread())
	{
		// Refresh cached world trace-filter state at frame/phase prewarm boundaries so mid-session TraceFilter toggles take effect.
		if (const FGetOwnerTraceIdFn Hook = GetOwnerTraceIdHook.load(std::memory_order_acquire))
		{
			bool bDidEmitTraceObject = false;
			bool bIsFilteredOut = false;
			Hook(OwnerInfo->GetOwner(), /*bEmitTraceObject=*/false, bDidEmitTraceObject, bIsFilteredOut);
			OwnerInfo->SetIsFilteredOut(bIsFilteredOut);
		}
	}

	return OwnerInfo->GetCachedOwnerId();
}

static constexpr int32 MaxEntitiesPerTraceEvent = 512;

/**
 * Monotonically increasing trace-session generation. Bumped by each FMassDebugger::FEnvironment's
 * OnTraceStarted hook (one bump per hook, i.e. one bump per active entity manager per trace start)
 * so that per-archetype registration flags from a previous session automatically invalidate on the
 * next one. Starts at 1 because FMassArchetypeData's stored generation defaults to 0 - the initial
 * mismatch forces a registration on first use. The bump path skips 0 on wrap to preserve that
 * invariant indefinitely.
 *
 * Note on multi-entity-manager setups: if N entity managers exist at trace start, the generation
 * is bumped N times during the OnTraceStarted broadcast. Archetypes of earlier-fired managers end
 * up with a slightly stale stored generation and will re-emit a RegisterMassArchetype on their next
 * entity operation. This is harmless - FMassTraceProvider::AddArchetype deduplicates on the analyzer
 * side via an "already present" guard - but does produce a handful of redundant registration events.
 * Accepting that cost is preferable to relying on TMulticastDelegate::Broadcast firing delegates in
 * any specific order (it fires in reverse registration order, which would defeat a naive single-bumper
 * registered at module init).
 */
static std::atomic<uint64> GRegistrationGeneration{1};
}

UE_TRACE_CHANNEL_DEFINE(MassChannel, "Mass Entity system archetypes, queries, and chunk execution.");

UE_TRACE_EVENT_BEGIN(MassTrace, MassPhaseBegin)
	UE_TRACE_EVENT_FIELD(uint64, Cycle)
	UE_TRACE_EVENT_FIELD(UE::Trace::WideString, PhaseName)
	UE_TRACE_EVENT_FIELD(uint64, PhaseId)
UE_TRACE_EVENT_END()

UE_TRACE_EVENT_BEGIN(MassTrace, MassPhaseEnd)
	UE_TRACE_EVENT_FIELD(uint64, Cycle)
	UE_TRACE_EVENT_FIELD(UE::Trace::WideString, PhaseName)
	UE_TRACE_EVENT_FIELD(uint64, PhaseId)
UE_TRACE_EVENT_END()

UE_TRACE_EVENT_BEGIN(MassTrace, RegisterMassArchetype)
	UE_TRACE_EVENT_FIELD(uint64, ArchetypeID)
	UE_TRACE_EVENT_FIELD(uint64[], Fragments)
UE_TRACE_EVENT_END()

UE_TRACE_EVENT_BEGIN(MassTrace, RegisterMassFragment)
	UE_TRACE_EVENT_FIELD(uint64, FragmentId)
	UE_TRACE_EVENT_FIELD(UE::Trace::WideString, FragmentName)
	UE_TRACE_EVENT_FIELD(uint32, FragmentSize)
	UE_TRACE_EVENT_FIELD(uint8, FragmentType)
UE_TRACE_EVENT_END()

UE_TRACE_EVENT_BEGIN(MassTrace, MassPhaseExecutionBegin)
	UE_TRACE_EVENT_FIELD(uint64, PhaseId)
	UE_TRACE_EVENT_FIELD(uint64, Cycle)
UE_TRACE_EVENT_END()

UE_TRACE_EVENT_BEGIN(MassTrace, MassPhaseExecutionEnd)
	UE_TRACE_EVENT_FIELD(uint64, PhaseId)
	UE_TRACE_EVENT_FIELD(uint64, Cycle)
UE_TRACE_EVENT_END()

UE_TRACE_EVENT_BEGIN(MassTrace, MassExecuteChunk)
	UE_TRACE_EVENT_FIELD(uint64, Cycle)
	UE_TRACE_EVENT_FIELD(uint64, ChunkId)
	UE_TRACE_EVENT_FIELD(uint64, QueryID)
	UE_TRACE_EVENT_FIELD(int32, EntityCount)
UE_TRACE_EVENT_END()

UE_TRACE_EVENT_BEGIN(MassTrace, MassExecuteChunkEnd)
	UE_TRACE_EVENT_FIELD(uint64, Cycle)
	UE_TRACE_EVENT_FIELD(uint64, ChunkId)
	UE_TRACE_EVENT_FIELD(uint64, QueryID)
UE_TRACE_EVENT_END()

UE_TRACE_EVENT_BEGIN(MassTrace, MassBulkAddEntity)
	UE_TRACE_EVENT_FIELD(uint64, Cycle)
	UE_TRACE_EVENT_FIELD(double, RecordingTime)
	UE_TRACE_EVENT_FIELD(uint64, OwnerId)
	UE_TRACE_EVENT_FIELD(uint64[], Entities)
	UE_TRACE_EVENT_FIELD(uint64[], ArchetypeIDs)
UE_TRACE_EVENT_END()

UE_TRACE_EVENT_BEGIN(MassTrace, MassBulkEntityDestroyed)
	UE_TRACE_EVENT_FIELD(uint64, Cycle)
	UE_TRACE_EVENT_FIELD(double, RecordingTime)
	UE_TRACE_EVENT_FIELD(uint64, OwnerId)
	UE_TRACE_EVENT_FIELD(uint64[], Entities)
UE_TRACE_EVENT_END()

UE_TRACE_EVENT_BEGIN(MassTrace, MassEntityMoved)
	UE_TRACE_EVENT_FIELD(uint64, Cycle)
	UE_TRACE_EVENT_FIELD(double, RecordingTime)
	UE_TRACE_EVENT_FIELD(uint64, OwnerId)
	UE_TRACE_EVENT_FIELD(uint64, Entity)
	UE_TRACE_EVENT_FIELD(uint64, NewArchetypeID)
UE_TRACE_EVENT_END()

// Query / chunk / phase-execution trace events.
//
// Note: as of this change none of the events below (QueryCreated, QueryDestroyed,
// QueryRegisteredToProcessor, QueryArchetypeAdded, QueryForEachStarted, QueryForEachComplete,
// MassExecuteChunk / MassExecuteChunkEnd, MassPhaseExecutionBegin / MassPhaseExecutionEnd) are
// consumed by FMassTraceAnalyzer - it only routes RegisterMassFragment, RegisterMassArchetype,
// MassBulkAddEntity, MassEntityMoved, MassBulkEntityDestroyed, MassPhaseBegin and MassPhaseEnd.
// They still surface in the raw Insights event/log view, but nothing in the Mass provider caches
// or correlates them.
//
// The defensive RegisterArchetype call inside QueryArchetypeAdded is nevertheless doing real work:
// it guarantees a RegisterMassArchetype lands in the stream before the archetype id is first
// referenced, so a future analyzer wired to QueryArchetypeAdded inherits a consistent stream
// without further changes on the emit side.
//
// TODO: either finish the analyzer side (query-visualiser / chunk timeline) or gate these emits
// behind a more specific channel so the default MassChannel only carries events that have a
// consumer. Tracking this would also let us revisit the per-event defensive RegisterArchetype
// calls - they are only needed where a consumer actually references archetype ids.
UE_TRACE_EVENT_BEGIN(MassTrace, QueryCreated)
	UE_TRACE_EVENT_FIELD(uint64, Cycle)
	UE_TRACE_EVENT_FIELD(uint64, QueryID)
	UE_TRACE_EVENT_FIELD(UE::Trace::WideString, Name)
UE_TRACE_EVENT_END()

UE_TRACE_EVENT_BEGIN(MassTrace, QueryDestroyed)
	UE_TRACE_EVENT_FIELD(uint64, Cycle)
	UE_TRACE_EVENT_FIELD(uint64, QueryID)
UE_TRACE_EVENT_END()

UE_TRACE_EVENT_BEGIN(MassTrace, QueryRegisteredToProcessor)
	UE_TRACE_EVENT_FIELD(uint64, QueryID)
	UE_TRACE_EVENT_FIELD(uint64, ProcessorID)
	UE_TRACE_EVENT_FIELD(UE::Trace::WideString, ProcessorName)
UE_TRACE_EVENT_END()

UE_TRACE_EVENT_BEGIN(MassTrace, QueryArchetypeAdded)
	UE_TRACE_EVENT_FIELD(uint64, QueryID)
	UE_TRACE_EVENT_FIELD(uint64, ArchetypeID)
UE_TRACE_EVENT_END()

UE_TRACE_EVENT_BEGIN(MassTrace, QueryForEachStarted)
	UE_TRACE_EVENT_FIELD(uint64, Cycle)
	UE_TRACE_EVENT_FIELD(uint64, QueryID)
UE_TRACE_EVENT_END()

UE_TRACE_EVENT_BEGIN(MassTrace, QueryForEachComplete)
	UE_TRACE_EVENT_FIELD(uint64, Cycle)
	UE_TRACE_EVENT_FIELD(uint64, QueryID)
	UE_TRACE_EVENT_FIELD(int32, ArchetypeCount)
	UE_TRACE_EVENT_FIELD(int32, ChunkCount)
	UE_TRACE_EVENT_FIELD(int32, EntityCount)
UE_TRACE_EVENT_END()

enum class EFragmentType : uint8
{
	Unknown = 0,
	Fragment,
	Tag,
	SharedFragment,
	Sparse,
	ConstSharedFragment,
	SparseTag
};

//----------------------------------------------------------------//
//  FMassTrace
//----------------------------------------------------------------//
void FMassTrace::QueryCreated(const FMassEntityQuery* Query)
{
	UE_TRACE_LOG(MassTrace, QueryCreated, MassChannel)
		<< QueryCreated.Cycle(FPlatformTime::Cycles64())
		<< QueryCreated.QueryID(reinterpret_cast<uint64>(Query));
}

void FMassTrace::QueryDestroyed(const FMassEntityQuery* Query)
{
	UE_TRACE_LOG(MassTrace, QueryDestroyed, MassChannel)
		<< QueryDestroyed.Cycle(FPlatformTime::Cycles64())
		<< QueryDestroyed.QueryID(reinterpret_cast<uint64>(Query));
}

void FMassTrace::QueryRegisteredToProcessor(const FMassEntityQuery* Query, TNotNull<const UMassProcessor*> Processor)
{
	UE_TRACE_LOG(MassTrace, QueryRegisteredToProcessor, MassChannel)
		<< QueryRegisteredToProcessor.QueryID(reinterpret_cast<uint64>(Query))
		<< QueryRegisteredToProcessor.ProcessorID(reinterpret_cast<uint64>(static_cast<const UMassProcessor*>(Processor)))
		<< QueryRegisteredToProcessor.ProcessorName(*Processor->GetProcessorName());
}

void FMassTrace::QueryArchetypeAdded(const FMassEntityQuery* Query, const FMassArchetypeHandle& Archetype)
{
	if (UE_TRACE_CHANNELEXPR_IS_ENABLED(MassChannel))
	{
		const FMassArchetypeData* Data = FMassArchetypeHelper::ArchetypeDataFromHandle(Archetype);
		if (!Data || !UE::Mass::Trace::ShouldTraceOwner(Data->GetTraceOwnerInfo()))
		{
			return;
		}

		// Defensive: guarantee the analyzer will have a RegisterMassArchetype in the stream
		// for this archetype in the current trace session before a QueryArchetypeAdded references it.
		RegisterArchetype(*Data);

		const uint64 ArchetypeID = reinterpret_cast<uint64>(Data);
		UE_TRACE_LOG(MassTrace, QueryArchetypeAdded, MassChannel)
			<< QueryArchetypeAdded.QueryID(reinterpret_cast<uint64>(Query))
			<< QueryArchetypeAdded.ArchetypeID(ArchetypeID);
	}
}

//----------------------------------------------------------------//
//  FMassTrace::FScopedQueryForEachTrace
//----------------------------------------------------------------//
FMassTrace::FScopedQueryForEachTrace::FScopedQueryForEachTrace(const FMassEntityQuery* InQuery)
	: Query(InQuery)
{
	if (UE_TRACE_CHANNELEXPR_IS_ENABLED(MassChannel))
	{
		const TSharedPtr<FMassEntityManager> EntityManager = Query != nullptr ? Query->GetEntityManager() : nullptr;
		bShouldTrace = EntityManager == nullptr || FMassTrace::ShouldTraceManager(*EntityManager);
		if (bShouldTrace)
		{
			UE_TRACE_LOG(MassTrace, QueryForEachStarted, MassChannel)
				<< QueryForEachStarted.Cycle(FPlatformTime::Cycles64())
				<< QueryForEachStarted.QueryID(reinterpret_cast<uint64>(Query));
		}
	}
}

FMassTrace::FScopedQueryForEachTrace::~FScopedQueryForEachTrace()
{
	if (bShouldTrace)
	{
		UE_TRACE_LOG(MassTrace, QueryForEachComplete, MassChannel)
			<< QueryForEachComplete.Cycle(FPlatformTime::Cycles64())
			<< QueryForEachComplete.QueryID(reinterpret_cast<uint64>(Query))
			<< QueryForEachComplete.ArchetypeCount(ArchetypeCount)
			<< QueryForEachComplete.ChunkCount(ChunkCount)
			<< QueryForEachComplete.EntityCount(EntityCount);
	}
}

void FMassTrace::FScopedQueryForEachTrace::ReportArchetype(const FMassArchetypeData& Archetype)
{
	if (bShouldTrace)
	{
		++ArchetypeCount;
		ChunkCount += Archetype.GetChunkCount();
		EntityCount += Archetype.GetNumEntities();
	}
}

void FMassTrace::OutputRegisterFragment(const UScriptStruct* Struct)
{
	// Determine the element type for tracing. Checks derived types before base types
	// since FMassSparseFragment/FMassSparseTag inherit from FMassFragment/FMassTag.
	const EFragmentType FragmentType = [](const UScriptStruct* Struct) -> EFragmentType
		{
			if (Struct->IsChildOf<FMassSparseFragment>())
			{
				return EFragmentType::Sparse;
			}
			if (Struct->IsChildOf<FMassConstSharedFragment>())
			{
				return EFragmentType::ConstSharedFragment;
			}
			else if (Struct->IsChildOf<FMassSharedFragment>())
			{
				return EFragmentType::SharedFragment;
			}
			else if (Struct->IsChildOf<FMassFragment>())
			{
				return EFragmentType::Fragment;
			}
			else if (Struct->IsChildOf<FMassSparseTag>())
			{
				return EFragmentType::SparseTag;
			}
			else if (Struct->IsChildOf<FMassTag>())
			{
				return EFragmentType::Tag;
			}
			else
			{
				return EFragmentType::Unknown;
			}
		}(Struct);

	UE_TRACE_LOG(MassTrace, RegisterMassFragment, MassChannel)
		<< RegisterMassFragment.FragmentId(reinterpret_cast<uint64>(Struct))
		<< RegisterMassFragment.FragmentName(*Struct->GetName())
		<< RegisterMassFragment.FragmentSize(Struct->GetStructureSize())
		<< RegisterMassFragment.FragmentType(static_cast<uint8>(FragmentType));
}

void FMassTrace::OnPhaseBegin(uint64 PhaseId)
{
	if (UE_TRACE_CHANNELEXPR_IS_ENABLED(MassChannel))
	{
		const FString EnumName = StaticEnum<EMassProcessingPhase>()->GetNameStringByValue(PhaseId);
		OutputBeginPhaseRegion(*EnumName);
	}
}

void FMassTrace::OnPhaseEnd(uint64 PhaseId)
{
	if (UE_TRACE_CHANNELEXPR_IS_ENABLED(MassChannel))
	{
		const FString EnumName = StaticEnum<EMassProcessingPhase>()->GetNameStringByValue(PhaseId);
		OutputEndPhaseRegion(*EnumName);
	}
}

void FMassTrace::OnPhaseBegin(const FName PhaseName)
{
	if (UE_TRACE_CHANNELEXPR_IS_ENABLED(MassChannel))
	{
		OutputBeginPhaseRegion(*FNameBuilder(PhaseName));
	}
}

void FMassTrace::OnPhaseEnd(const FName PhaseName)
{
	if (UE_TRACE_CHANNELEXPR_IS_ENABLED(MassChannel))
	{
		OutputEndPhaseRegion(*FNameBuilder(PhaseName));
	}
}

uint64 FMassTrace::OutputRegisterArchetype(uint64 ArchetypeID, const FMassArchetypeCompositionDescriptor& CompositionDescriptor)
{
	TArray<uint64> FragmentsScratch;
	const FMassElementBitSet& AllElements = CompositionDescriptor.GetElementsBitSet();

	// Include fragments, tags, shared fragments, AND sparse elements
	const FMassElementBitSet FragmentsAndTags = AllElements.GetFragmentsAndTags();
	const FMassElementBitSet SharedFragments = AllElements.GetSharedFragments();
	const FMassElementBitSet SparseElements = AllElements.GetSparseElements();

	FragmentsScratch.Reserve(FragmentsAndTags.CountStoredTypes() + SharedFragments.CountStoredTypes() + SparseElements.CountStoredTypes());

	auto RegisterElements = [&FragmentsScratch](const FMassElementBitSet& Elements)
	{
		for (auto It = Elements.GetIndexIterator(); It; ++It)
		{
			const UScriptStruct* FragmentStruct = Elements.GetTypeAtIndex(*It);
			OutputRegisterFragment(FragmentStruct);
			FragmentsScratch.Add(reinterpret_cast<uint64>(FragmentStruct));
		}
	};

	RegisterElements(FragmentsAndTags);
	RegisterElements(SharedFragments);
	RegisterElements(SparseElements);

	UE_TRACE_LOG(MassTrace, RegisterMassArchetype, MassChannel)
		<< RegisterMassArchetype.ArchetypeID(ArchetypeID)
		<< RegisterMassArchetype.Fragments(FragmentsScratch.GetData(), FragmentsScratch.Num());

	return ArchetypeID;
}

uint64 FMassTrace::RegisterArchetype(const FMassArchetypeHandle& ArchetypeHandle)
{
	if (!ArchetypeHandle.IsValid())
	{
		return 0;
	}
	// Route through the FMassArchetypeData overload so the per-session dedupe guard is applied once.
	return RegisterArchetype(FMassArchetypeHelper::ArchetypeDataFromHandleChecked(ArchetypeHandle));
}

uint64 FMassTrace::RegisterArchetype(const FMassArchetypeData& Data)
{
	if (!UE::Mass::Trace::ShouldTraceOwner(Data.GetTraceOwnerInfo()))
	{
		return 0;
	}

	const uint64 ArchetypeID = FMassDebugger::GetArchetypeTraceID(Data);

	const uint64 CurrentGeneration = UE::Mass::Trace::GRegistrationGeneration.load(std::memory_order_acquire);
	const uint64 StoredGeneration = Data.GetTraceRegistrationGeneration();

	// Fast path: we already emitted a RegisterMassArchetype for this archetype in the current trace session.
	if (StoredGeneration == CurrentGeneration)
	{
		return ArchetypeID;
	}

	// Emit BEFORE stamping the generation. This preserves the invariant that any thread which then
	// fast-path-skips (observes our stamp via an acquire load) will have seen the RegisterMassArchetype
	// already flushed into its local trace buffer, minimising the window where an entity-carrying event
	// can land in the stream before the corresponding registration. Note that trace events are batched
	// per-thread and flushed by a worker, so strict stream ordering is still not formally guaranteed -
	// but reader-side dedup in FMassTraceProvider::AddArchetype already tolerates that.
	//
	// Not using the compare-exchange means concurrent callers can both pass the fast-path check and
	// both emit a registration. That is harmless: the analyzer deduplicates via an "already present"
	// guard, producing at most a handful of redundant events.
	//
	// Composition is safely observable here because callers reach this FMassArchetypeData through
	// a TSharedPtr (see FMassArchetypeHelper::ArchetypeDataFromHandle) - the release/acquire edge of
	// that shared pointer is the actual publication mechanism. CompositionBitSet also happens to be
	// immutable after Initialize / InitializeWithSimilar, so no further synchronisation is required
	// for GetCompositionDescriptor().
	OutputRegisterArchetype(ArchetypeID, Data.GetCompositionDescriptor());

	// Publish with release so any thread that subsequently observes this stamp via an acquire load
	// on the fast path sees the emit above happen-before its decision to skip.
	Data.SetTraceRegistrationGeneration(CurrentGeneration);

	return ArchetypeID;
}

void FMassTrace::RegisterFragment(const UScriptStruct* Struct)
{
	if (UE_TRACE_CHANNELEXPR_IS_ENABLED(MassChannel))
	{
		OutputRegisterFragment(Struct);
	}
}

void FMassTrace::AdvanceRegistrationGeneration()
{
	// Bump the generation so that the next RegisterArchetype for any archetype emits a fresh
	// RegisterMassArchetype event into the current trace stream. Skip 0 on wrap because archetypes
	// default their stored generation to 0 and we need the "never registered" state to stay distinct
	// from any live generation value.
	uint64 Previous = UE::Mass::Trace::GRegistrationGeneration.fetch_add(1, std::memory_order_acq_rel);
	if (Previous + 1 == 0)
	{
		UE::Mass::Trace::GRegistrationGeneration.fetch_add(1, std::memory_order_acq_rel);
	}
}

bool FMassTrace::IsEditorWorldTracingEnabled()
{
	return UE::Mass::Trace::GTraceEditorWorlds.load(std::memory_order_relaxed);
}

bool FMassTrace::IsManagerAllowedToTrace(const FMassEntityManager& EntityManager)
{
	return UE::Mass::Trace::IsOwnerAllowedToTrace(&EntityManager.GetTraceOwnerInfo().Get());
}

bool FMassTrace::ShouldTraceManager(const FMassEntityManager& EntityManager)
{
	return UE::Mass::Trace::ShouldTraceOwner(&EntityManager.GetTraceOwnerInfo().Get());
}

void FMassTrace::AdvanceOwnerIdGeneration()
{
	const uint64 Previous = UE::Mass::Trace::GOwnerIdGeneration.fetch_add(1, std::memory_order_acq_rel);
	if (Previous + 1 == 0)
	{
		UE::Mass::Trace::GOwnerIdGeneration.fetch_add(1, std::memory_order_acq_rel);
	}
}

uint64 FMassTrace::GetOwnerIdGeneration()
{
	return UE::Mass::Trace::GOwnerIdGeneration.load(std::memory_order_acquire);
}

uint64 FMassTrace::ResolveAndEmitOwnerId(UE::Mass::Trace::FTraceOwnerInfo* OwnerInfo)
{
	return UE::Mass::Trace::ResolveOwnerIdInternal(OwnerInfo, /*bEmitTraceObject=*/true);
}

uint64 FMassTrace::PrewarmOwnerId(UE::Mass::Trace::FTraceOwnerInfo* OwnerInfo)
{
	return UE::Mass::Trace::ResolveOwnerIdInternal(OwnerInfo, /*bEmitTraceObject=*/false);
}

void FMassTrace::EntityCreated(const FMassEntityHandle Entity, const FMassArchetypeData& Archetype)
{
	UE::Mass::Trace::FTraceOwnerInfo* OwnerInfo = Archetype.GetTraceOwnerInfo();
	if (UE::Mass::Trace::ShouldTraceOwner(OwnerInfo))
	{
		// Defensive: guarantee the analyzer will have a RegisterMassArchetype in the stream
		// for this archetype in the current trace session, even if upstream code missed it.
		RegisterArchetype(Archetype);

		const uint64 Cycle = FPlatformTime::Cycles64();
		const double RecordingTime = UE::Mass::Trace::GetEffectiveRecordingTime(OwnerInfo);
		const uint64 OwnerId = ResolveAndEmitOwnerId(OwnerInfo);
		const uint64 EntityAsU64 = Entity.AsNumber();
		const uint64 ArchetypeID = FMassDebugger::GetArchetypeTraceID(Archetype);
		UE_TRACE_LOG(MassTrace, MassBulkAddEntity, MassChannel)
			<< MassBulkAddEntity.Cycle(Cycle)
			<< MassBulkAddEntity.RecordingTime(RecordingTime)
			<< MassBulkAddEntity.OwnerId(OwnerId)
			<< MassBulkAddEntity.Entities(&EntityAsU64, 1)
			<< MassBulkAddEntity.ArchetypeIDs(&ArchetypeID, 1);
	}
}

namespace UE::Mass::Trace
{
static FORCENOINLINE void EmitEntitiesCreatedChunks(
	const TConstArrayView<FMassEntityHandle> Entities
	, const uint64 Cycle
	, const double RecordingTime
	, const uint64 OwnerId
	, const uint64 ArchetypeID)
{
	uint64 EntityIds[MaxEntitiesPerTraceEvent];
	uint64 ArchetypeIds[MaxEntitiesPerTraceEvent];
	const int32 FirstChunkSize = FMath::Min(Entities.Num(), MaxEntitiesPerTraceEvent);
	for (int32 Idx = 0; Idx < FirstChunkSize; ++Idx)
	{
		ArchetypeIds[Idx] = ArchetypeID;
	}

	for (int32 Offset = 0; Offset < Entities.Num(); Offset += MaxEntitiesPerTraceEvent)
	{
		const int32 ChunkCount = FMath::Min(Entities.Num() - Offset, MaxEntitiesPerTraceEvent);
		for (int32 Idx = 0; Idx < ChunkCount; ++Idx)
		{
			EntityIds[Idx] = Entities[Offset + Idx].AsNumber();
		}

		UE_TRACE_LOG(MassTrace, MassBulkAddEntity, MassChannel)
			<< MassBulkAddEntity.Cycle(Cycle)
			<< MassBulkAddEntity.RecordingTime(RecordingTime)
			<< MassBulkAddEntity.OwnerId(OwnerId)
			<< MassBulkAddEntity.Entities(EntityIds, ChunkCount)
			<< MassBulkAddEntity.ArchetypeIDs(ArchetypeIds, ChunkCount);
	}
}

static FORCENOINLINE void EmitEntitiesDestroyedChunks(
	const TConstArrayView<FMassEntityHandle> Entities
	, const uint64 Cycle
	, const double RecordingTime
	, const uint64 OwnerId)
{
	uint64 EntityIds[MaxEntitiesPerTraceEvent];
	for (int32 Offset = 0; Offset < Entities.Num(); Offset += MaxEntitiesPerTraceEvent)
	{
		const int32 ChunkCount = FMath::Min(Entities.Num() - Offset, MaxEntitiesPerTraceEvent);
		for (int32 Idx = 0; Idx < ChunkCount; ++Idx)
		{
			EntityIds[Idx] = Entities[Offset + Idx].AsNumber();
		}

		UE_TRACE_LOG(MassTrace, MassBulkEntityDestroyed, MassChannel)
			<< MassBulkEntityDestroyed.Cycle(Cycle)
			<< MassBulkEntityDestroyed.RecordingTime(RecordingTime)
			<< MassBulkEntityDestroyed.OwnerId(OwnerId)
			<< MassBulkEntityDestroyed.Entities(EntityIds, ChunkCount);
	}
}
} // namespace UE::Mass::Trace

void FMassTrace::EntitiesCreated(const TConstArrayView<FMassEntityHandle> Entities, const FMassArchetypeData& Archetype)
{
	if (Entities.IsEmpty())
	{
		return;
	}

	UE::Mass::Trace::FTraceOwnerInfo* OwnerInfo = Archetype.GetTraceOwnerInfo();
	if (!UE::Mass::Trace::ShouldTraceOwner(OwnerInfo))
	{
		return;
	}

	RegisterArchetype(Archetype);

	const uint64 Cycle = FPlatformTime::Cycles64();
	const double RecordingTime = UE::Mass::Trace::GetEffectiveRecordingTime(OwnerInfo);
	const uint64 OwnerId = ResolveAndEmitOwnerId(OwnerInfo);
	const uint64 ArchetypeID = FMassDebugger::GetArchetypeTraceID(Archetype);
	UE::Mass::Trace::EmitEntitiesCreatedChunks(Entities, Cycle, RecordingTime, OwnerId, ArchetypeID);
}

void FMassTrace::EntityMoved(const FMassEntityHandle Entity, const FMassArchetypeData& NewArchetype)
{
	UE::Mass::Trace::FTraceOwnerInfo* OwnerInfo = NewArchetype.GetTraceOwnerInfo();
	if (UE::Mass::Trace::ShouldTraceOwner(OwnerInfo))
	{
		// Defensive: guarantee the analyzer will have a RegisterMassArchetype in the stream
		// for this archetype in the current trace session, even if upstream code missed it.
		RegisterArchetype(NewArchetype);

		const uint64 Cycle = FPlatformTime::Cycles64();
		const double RecordingTime = UE::Mass::Trace::GetEffectiveRecordingTime(OwnerInfo);
		const uint64 OwnerId = ResolveAndEmitOwnerId(OwnerInfo);
		const uint64 EntityAsU64 = Entity.AsNumber();
		UE_TRACE_LOG(MassTrace, MassEntityMoved, MassChannel)
			<< MassEntityMoved.Cycle(Cycle)
			<< MassEntityMoved.RecordingTime(RecordingTime)
			<< MassEntityMoved.OwnerId(OwnerId)
			<< MassEntityMoved.Entity(EntityAsU64)
			<< MassEntityMoved.NewArchetypeID(FMassDebugger::GetArchetypeTraceID(NewArchetype));
	}
}

void FMassTrace::EntitiesMoved(const TConstArrayView<FMassEntityHandle> Entities, const FMassArchetypeData& NewArchetype)
{
	if (Entities.IsEmpty())
	{
		return;
	}

	UE::Mass::Trace::FTraceOwnerInfo* OwnerInfo = NewArchetype.GetTraceOwnerInfo();
	if (!UE::Mass::Trace::ShouldTraceOwner(OwnerInfo))
	{
		return;
	}

	RegisterArchetype(NewArchetype);

	const uint64 Cycle = FPlatformTime::Cycles64();
	const double RecordingTime = UE::Mass::Trace::GetEffectiveRecordingTime(OwnerInfo);
	const uint64 OwnerId = ResolveAndEmitOwnerId(OwnerInfo);
	const uint64 NewArchetypeID = FMassDebugger::GetArchetypeTraceID(NewArchetype);
	for (const FMassEntityHandle& Entity : Entities)
	{
		const uint64 EntityAsU64 = Entity.AsNumber();
		UE_TRACE_LOG(MassTrace, MassEntityMoved, MassChannel)
			<< MassEntityMoved.Cycle(Cycle)
			<< MassEntityMoved.RecordingTime(RecordingTime)
			<< MassEntityMoved.OwnerId(OwnerId)
			<< MassEntityMoved.Entity(EntityAsU64)
			<< MassEntityMoved.NewArchetypeID(NewArchetypeID);
	}
}

void FMassTrace::EntityDestroyed(const FMassEntityHandle Entity, const FMassEntityManager& EntityManager)
{
	UE::Mass::Trace::FTraceOwnerInfo* OwnerInfo = &EntityManager.GetTraceOwnerInfo().Get();
	if (UE::Mass::Trace::ShouldTraceOwner(OwnerInfo))
	{
		const uint64 Cycle = FPlatformTime::Cycles64();
		const double RecordingTime = UE::Mass::Trace::GetEffectiveRecordingTime(OwnerInfo);
		const uint64 OwnerId = ResolveAndEmitOwnerId(OwnerInfo);
		const uint64 EntityAsU64 = Entity.AsNumber();
		UE_TRACE_LOG(MassTrace, MassBulkEntityDestroyed, MassChannel)
			<< MassBulkEntityDestroyed.Cycle(Cycle)
			<< MassBulkEntityDestroyed.RecordingTime(RecordingTime)
			<< MassBulkEntityDestroyed.OwnerId(OwnerId)
			<< MassBulkEntityDestroyed.Entities(&EntityAsU64, 1);
	}
}

void FMassTrace::EntitiesDestroyed(const TConstArrayView<FMassEntityHandle> Entities, const FMassEntityManager& EntityManager)
{
	if (Entities.IsEmpty())
	{
		return;
	}

	UE::Mass::Trace::FTraceOwnerInfo* OwnerInfo = &EntityManager.GetTraceOwnerInfo().Get();
	if (!UE::Mass::Trace::ShouldTraceOwner(OwnerInfo))
	{
		return;
	}

	const uint64 Cycle = FPlatformTime::Cycles64();
	const double RecordingTime = UE::Mass::Trace::GetEffectiveRecordingTime(OwnerInfo);
	const uint64 OwnerId = ResolveAndEmitOwnerId(OwnerInfo);
	UE::Mass::Trace::EmitEntitiesDestroyedChunks(Entities, Cycle, RecordingTime, OwnerId);
}

void FMassTrace::SetRecordingTime(const double InRecordingTime)
{
	UE::Mass::Trace::GMassRecordingTime.store(InRecordingTime, std::memory_order_relaxed);
}

void FMassTrace::SetRecordingTime(const FMassEntityManager& EntityManager, const double InRecordingTime)
{
	const TSharedRef<UE::Mass::Trace::FTraceOwnerInfo>& OwnerInfo = EntityManager.GetTraceOwnerInfo();
	if (UE::Mass::Trace::IsOwnerAllowedToTrace(&OwnerInfo.Get()))
	{
		OwnerInfo->SetRecordingTime(InRecordingTime);
	}
}

void FMassTrace::ResetRecordingTime()
{
	UE::Mass::Trace::GMassRecordingTime.store(UE::Mass::Trace::FTraceOwnerInfo::UnsetRecordingTime, std::memory_order_relaxed);
}

uint64 FMassTrace::OutputBeginPhaseWithID(const TCHAR* PhaseName)
{
	if (UE_TRACE_CHANNELEXPR_IS_ENABLED(MassChannel))
	{
		const uint64 PhaseId = FPlatformTime::Cycles64();
		UE_TRACE_LOG(MassTrace, MassPhaseBegin, MassChannel)
			<< MassPhaseBegin.Cycle(FPlatformTime::Cycles64())
			<< MassPhaseBegin.PhaseName(PhaseName)
			<< MassPhaseBegin.PhaseId(PhaseId);
		return PhaseId;
	}
	return 0;
}

void FMassTrace::OutputBeginPhaseRegion(const TCHAR* PhaseName)
{
	UE_TRACE_LOG(MassTrace, MassPhaseBegin, MassChannel)
		<< MassPhaseBegin.Cycle(FPlatformTime::Cycles64())
		<< MassPhaseBegin.PhaseName(PhaseName)
		<< MassPhaseBegin.PhaseId(0);
}

void FMassTrace::OutputEndPhaseRegion(const TCHAR* PhaseName)
{
	UE_TRACE_LOG(MassTrace, MassPhaseEnd, MassChannel)
		<< MassPhaseEnd.Cycle(FPlatformTime::Cycles64())
		<< MassPhaseEnd.PhaseName(PhaseName)
		<< MassPhaseEnd.PhaseId(0);
}

void FMassTrace::OutputEndPhaseRegion(uint64 PhaseId)
{
	UE_TRACE_LOG(MassTrace, MassPhaseEnd, MassChannel)
		<< MassPhaseEnd.Cycle(FPlatformTime::Cycles64())
		<< MassPhaseEnd.PhaseId(PhaseId);
}

#endif //UE_MASS_TRACE_ENABLED