// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassArchetypeData.h"
#include "Mass/ArchetypeTypes.h"
#include "Mass/ExecutionContext.h"
#include "Mass/Debugger.h"
#include "Mass/ElementStats.h"
#include "Mass/Requirements.h"
#include "Mass/EntityManager.h"
#include "Misc/StringBuilder.h"
#include "Misc/StringOutputDevice.h"
#include "Misc/MemStack.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

#if WITH_MASSENTITY_DEBUG
#include "Mass/TestableEnsures.h"
#include "AutoRTFM.h"
#include "CoreGlobals.h"
#include "HAL/PlatformStackWalk.h"
#include "HAL/PlatformTLS.h"
#include "HAL/IConsoleManager.h"
#include "Hash/xxhash.h"
#include "Misc/ScopeLock.h"
#include "Containers/Set.h"
#endif // WITH_MASSENTITY_DEBUG

DECLARE_CYCLE_STAT(TEXT("Mass Archetype BatchAdd"), STAT_Mass_ArchetypeBatchAdd, STATGROUP_Mass);

namespace UE::Mass
{
	namespace Private
	{
		constexpr int32 UninitializedInt32 = -1;
		constexpr uint32 MinChunkMemorySize = 1024;
		constexpr uint32 MaxChunkMemorySize = 512 * 1024;

#if WITH_MASSENTITY_DEBUG
		bool bValidateSkippedCompaction = false;
		FAutoConsoleVariableRef CVarValidateSkippedCompaction(TEXT("mass.ValidateSkippedCompaction"), bValidateSkippedCompaction
			, TEXT("Ensure that every archetype skipped by entity compaction holds at most one partially filled chunk per ")
			TEXT("shared-values group. Costs a full chunk scan per skipped archetype."));

		/** Once-per-unique-callstack throttle for mode-1 reports; reset whenever the detector mode changes. */
		static FCriticalSection GReportedAccessStacksLock;
		static TSet<uint64> GReportedAccessStacks;

		/**
		 * Cold path of FMassArchetypeData::DebugCheckExternalAccess: builds and emits the violation report.
		 * Mode 1 logs each unique offending callstack once per diagnostic session. Mode 2 fires a (testable) ensure
		 * per occurrence - outside of tests that self-latches per call site, i.e. one ensure per session; switch to
		 * mode 1 when a complete violation inventory is needed.
		 */
		static void ReportExternalFragmentAccess(const FMassArchetypeData& Archetype
			, const Debug::EFragmentAccessIntent Intent, const UScriptStruct* FragmentType, const int32 Mode, const TCHAR* WindowString)
		{
			constexpr int32 MaxStackDepth = 32;
			uint64 Backtrace[MaxStackDepth];
			uint32 Depth = 0;

			if (Mode == 1)
			{
				Depth = FPlatformStackWalk::CaptureStackBackTrace(Backtrace, MaxStackDepth);
				// A failed capture (a platform without stack walking) yields a constant hash; deduplicating on it
				// would collapse every violation into a single report, so such reports skip the throttle instead.
				if (Depth > 0)
				{
					const uint64 StackHash = FXxHash64::HashBuffer(Backtrace, Depth * sizeof(uint64)).Hash;

					FScopeLock Lock(&GReportedAccessStacksLock);
					bool bAlreadyReported = false;
					GReportedAccessStacks.Add(StackHash, &bAlreadyReported);
					if (bAlreadyReported)
					{
						return;
					}
				}
			}

			// Past the mode-1 throttle, so suppressed duplicates are never counted.
			Debug::IncrementExternalAccessReportCount();

			const FString Message = FString::Printf(
				TEXT("External fragment memory access: %s-intent acquisition of %s (archetype: %s) during entity manager %s's %s window, thread %u")
				, Intent == Debug::EFragmentAccessIntent::Read ? TEXT("read") : TEXT("write")
				, FragmentType ? *FragmentType->GetName() : TEXT("whole-chunk raw memory")
				, *Archetype.GetCombinedDebugNamesAsString()
				, *Archetype.DebugGetOwnerName()
				, WindowString
				, FPlatformTLS::GetCurrentThreadId());

			if (Mode >= 2)
			{
				// The ensure supplies its own callstack when it fires.
				testableEnsureMsgf(false, "%ls", *Message);
			}
			else
			{
				TStringBuilder<4096> StackString;
				for (uint32 FrameIndex = 0; FrameIndex < Depth; ++FrameIndex)
				{
					ANSICHAR HumanReadable[1024] = {};
					FPlatformStackWalk::ProgramCounterToHumanReadableString(static_cast<int32>(FrameIndex), Backtrace[FrameIndex]
						, HumanReadable, sizeof(HumanReadable));
					StackString << HumanReadable << TEXT("\n");
				}
				UE_LOGF(LogMass, Error, "%ls\n%ls", *Message, StackString.ToString());
			}
		}

		/** Number of UE::Mass::Debug::FScopedSparseElementCreation instances alive on the calling thread. */
		thread_local int32 GSparseElementCreationScopeCount = 0;

		/** @return the entry of Entries for TypeIndex, appended when there is none yet */
		template<typename TChurn>
		static TChurn& FindOrAddSparseElementChurn(TArray<TChurn>& Entries, const int32 TypeIndex)
		{
			for (TChurn& Entry : Entries)
			{
				if (Entry.TypeIndex == TypeIndex)
				{
					return Entry;
				}
			}
			TChurn& NewEntry = Entries.AddDefaulted_GetRef();
			NewEntry.TypeIndex = TypeIndex;
			return NewEntry;
		}
#endif // WITH_MASSENTITY_DEBUG
	}

#if WITH_MASSENTITY_DEBUG
	namespace Debug
	{
		FScopedSparseElementCreation::FScopedSparseElementCreation()
		{
			UE_AUTORTFM_OPEN
			{
				++Private::GSparseElementCreationScopeCount;
			};
			AutoRTFM::PushOnAbortHandler(this, []
				{
					--Private::GSparseElementCreationScopeCount;
				});
		}

		FScopedSparseElementCreation::~FScopedSparseElementCreation()
		{
			UE_AUTORTFM_OPEN
			{
				--Private::GSparseElementCreationScopeCount;
			};
			AutoRTFM::PopOnAbortHandler(this);
		}

		void ResetExternalAccessReportThrottle()
		{
			FScopeLock Lock(&UE::Mass::Private::GReportedAccessStacksLock);
			UE::Mass::Private::GReportedAccessStacks.Reset();
		}
	} // namespace Debug
#endif // WITH_MASSENTITY_DEBUG

	uint32 SanitizeChunkMemorySize(const uint32 InChunkMemorySize, const bool bLogMismatch)
	{
		const uint32 SanitizedSize = FMath::Clamp(InChunkMemorySize, UE::Mass::Private::MinChunkMemorySize, UE::Mass::Private::MaxChunkMemorySize);
		UE_CLOGF(bLogMismatch && SanitizedSize != InChunkMemorySize, LogMass, Warning
			, "ChunkMemorySize sanitization resulted in changing value. Old: %u, modified: %u"
			, InChunkMemorySize, SanitizedSize);
		return SanitizedSize;
	}

	//-----------------------------------------------------------------------------
	// FChunkSparseElements
	//-----------------------------------------------------------------------------
	FChunkSparseElements::FPresenceChange FChunkSparseElements::Add(const FMassRawEntityInChunkData& EntityInChunkHandle
		, TNotNull<const UScriptStruct*> ElementType)
	{
		check(IsEmpty() == false);

		const int32 TypeIndex = FMassElementBitSet::GetTypeIndex(ElementType);

		FPresenceChange Change;
#if WITH_MASSENTITY_DEBUG
		Change.DebugTypeIndex = TypeIndex;
#endif // WITH_MASSENTITY_DEBUG
		FMassElementBitSet& EntitySparseElements = PerEntityElements[EntityInChunkHandle.IndexWithinChunk];
		if (EntitySparseElements.IsBitSet(TypeIndex) == false)
		{
			EntitySparseElements.AddAtIndex(TypeIndex);
			Change.NumEntities = 1;
			if (SparseElementTypesCount.Get(TypeIndex)++ == 0)
			{
				SparseElementsPresent.AddAtIndex(TypeIndex);
				Change.bChunkPresenceChanged = true;
			}
		}
		return Change;
	}

	FChunkSparseElements::FPresenceChange FChunkSparseElements::Remove(const FMassRawEntityInChunkData& EntityInChunkHandle
		, TNotNull<const UScriptStruct*> ElementType)
	{
		check(IsEmpty() == false);

		FMassElementBitSet& EntitySparseElements = PerEntityElements[EntityInChunkHandle.IndexWithinChunk];

		FPresenceChange Change;
		const int32 TypeIndex = FMassElementBitSet::GetTypeIndex(ElementType);
#if WITH_MASSENTITY_DEBUG
		Change.DebugTypeIndex = TypeIndex;
#endif // WITH_MASSENTITY_DEBUG
		if (EntitySparseElements.IsBitSet(TypeIndex))
		{
			EntitySparseElements.RemoveAtIndex(TypeIndex);
			Change.NumEntities = 1;
			if (--SparseElementTypesCount.Get(TypeIndex) == 0)
			{
				SparseElementsPresent.RemoveAtIndex(TypeIndex);
				Change.bChunkPresenceChanged = true;
			}
		}

		return Change;
	}

	bool FChunkSparseElements::UpdateElementsPresenceOnEntityRemoval(const int32 IndexWithinChunk)
	{
		bool bSparseElementsPresentDirty = false;
		for (FMassElementBitSet::FIndexIterator It = PerEntityElements[IndexWithinChunk].GetIndexIterator(); It; ++It)
		{
			if (--SparseElementTypesCount.Get(*It) == 0)
			{
				SparseElementsPresent.RemoveAtIndex(*It);
				bSparseElementsPresentDirty = true;
			}
		}
		PerEntityElements[IndexWithinChunk].Reset();
		return bSparseElementsPresentDirty;
	}

	FChunkSparseElements::FPresenceChange FChunkSparseElements::BatchAdd(TNotNull<const UScriptStruct*> ElementType, const int32 SubchunkStart
		, const int32 RangeLength)
	{
		check(IsEmpty() == false);
		check(SubchunkStart >= 0 && SubchunkStart + RangeLength <= PerEntityElements.Num());

		uint16 NumAdded = 0;
		const int32 TypeIndex = FMassElementBitSet::GetTypeIndex(ElementType);
		for (int32 EntityIndex = SubchunkStart; EntityIndex < SubchunkStart + RangeLength; ++EntityIndex)
		{
			NumAdded += static_cast<int>(PerEntityElements[EntityIndex].IsBitSet(TypeIndex) == false);
			PerEntityElements[EntityIndex].AddAtIndex(TypeIndex);
		}

		FPresenceChange Change;
		Change.NumEntities = NumAdded;
#if WITH_MASSENTITY_DEBUG
		Change.DebugTypeIndex = TypeIndex;
#endif // WITH_MASSENTITY_DEBUG
		if (NumAdded)
		{
			uint16& TotalElementsCount = SparseElementTypesCount.Get(TypeIndex);
			if (TotalElementsCount == 0)
			{
				SparseElementsPresent.AddAtIndex(TypeIndex);
				Change.bChunkPresenceChanged = true;
			}
			TotalElementsCount += NumAdded;
		}
		return Change;
	}

	FChunkSparseElements::FPresenceChange FChunkSparseElements::BatchRemove(TNotNull<const UScriptStruct*> ElementType, const int32 SubchunkStart
		, const int32 RangeLength)
	{
		check(IsEmpty() == false);
		check(SubchunkStart >= 0 && SubchunkStart + RangeLength <= PerEntityElements.Num());

		uint16 NumRemoved = 0;
		const int32 TypeIndex = FMassElementBitSet::GetTypeIndex(ElementType);
		for (int32 EntityIndex = SubchunkStart; EntityIndex < SubchunkStart + RangeLength; ++EntityIndex)
		{
			NumRemoved += static_cast<int>(PerEntityElements[EntityIndex].IsBitSet(TypeIndex));
			PerEntityElements[EntityIndex].RemoveAtIndex(TypeIndex);
		}

		FPresenceChange Change;
		Change.NumEntities = NumRemoved;
#if WITH_MASSENTITY_DEBUG
		Change.DebugTypeIndex = TypeIndex;
#endif // WITH_MASSENTITY_DEBUG
		if (NumRemoved)
		{
			uint16& TotalElementsCount = SparseElementTypesCount.Get(TypeIndex);
			check(TotalElementsCount >= NumRemoved);
			TotalElementsCount -= NumRemoved;
			if (TotalElementsCount == 0)
			{
				SparseElementsPresent.RemoveAtIndex(TypeIndex);
				Change.bChunkPresenceChanged = true;
			}
		}
		return Change;
	}

	bool FChunkSparseElements::Contains(const FMassRawEntityInChunkData& EntityInChunkHandle, TNotNull<const UScriptStruct*> ElementType) const
	{
		return PerEntityElements.IsValidIndex(EntityInChunkHandle.IndexWithinChunk)
			&& PerEntityElements[EntityInChunkHandle.IndexWithinChunk].Contains(ElementType);
	}

	SIZE_T FChunkSparseElements::GetAllocatedSize() const
	{
		// PerEntityElements is empty when this instance has not been initialized for a chunk yet,
		// in which case nothing has been allocated and there's nothing to count.
		if (PerEntityElements.IsEmpty())
		{
			return 0;
		}

		SIZE_T TotalSize = SparseElementsPresent.GetAllocatedSize()
			+ PerEntityElements.GetAllocatedSize()
			+ SparseElementTypesCount.GetAllocatedSize();

		// Each element of PerEntityElements may carry its own bitset payload allocation
		for (const FMassElementBitSet& EntityElements : PerEntityElements)
		{
			TotalSize += EntityElements.GetAllocatedSize();
		}

		return TotalSize;
	}

	bool FChunkSparseElements::MoveElementsFrom(FChunkSparseElements& OriginalSparseElements, const int32 OriginalIndexWithinChunk, const int32 NewIndexWithinChunk, const int32 Num)
	{
		check(OriginalSparseElements.PerEntityElements.IsValidIndex(OriginalIndexWithinChunk)
			&& OriginalIndexWithinChunk + Num <= OriginalSparseElements.PerEntityElements.Num()
			&& PerEntityElements.IsValidIndex(NewIndexWithinChunk)
			&& NewIndexWithinChunk + Num <= PerEntityElements.Num());

		bool bSparseElementsPresentDirty = false;
		if (&OriginalSparseElements == this)
		{
			// we're moving inside a single chunk, so we need to check the bitsets we're overriding, since they belong to entities
			// that are being moved out of the chunk
			// using NewIndexWithinChunk as the index reference because that's the data that will get overridden
			for (int32 Index = NewIndexWithinChunk; Index < NewIndexWithinChunk + Num; ++Index)
			{
				bSparseElementsPresentDirty |= UpdateElementsPresenceOnEntityRemoval(Index);
			}
		}

		int32 OriginalIndex = OriginalIndexWithinChunk;
		int32 NewIndex = NewIndexWithinChunk;
		for (int32 ItemCount = 0; ItemCount < Num; ++ItemCount, ++OriginalIndex, ++NewIndex)
		{
			PerEntityElements[NewIndex] = MoveTemp(OriginalSparseElements.PerEntityElements[OriginalIndex]);
		}

		if (&OriginalSparseElements != this)
		{
			for (int32 Index = NewIndexWithinChunk; Index < NewIndexWithinChunk + Num; ++Index)
			{
				for (FMassElementBitSet::FIndexIterator It = PerEntityElements[Index].GetIndexIterator(); It; ++It)
				{
					if (SparseElementTypesCount.Get(*It)++ == 0)
					{
						SparseElementsPresent.AddAtIndex(*It);
						bSparseElementsPresentDirty = true;
					}
					if (--OriginalSparseElements.SparseElementTypesCount.Get(*It) == 0)
					{
						OriginalSparseElements.SparseElementsPresent.RemoveAtIndex(*It);
						bSparseElementsPresentDirty = true;
					}
				}
			}
		}
		return bSparseElementsPresentDirty;
	}

	bool FChunkSparseElements::RemoveElementsOfTypes(const FMassElementBitSet& ElementTypes)
	{
		const FMassElementBitSet PresentDyingElements = SparseElementsPresent.GetOverlap(ElementTypes);
		if (PresentDyingElements.IsEmpty())
		{
			return false;
		}

		for (FMassElementBitSet& EntityElements : PerEntityElements)
		{
			EntityElements -= PresentDyingElements;
		}
		for (FMassElementBitSet::FIndexIterator It = PresentDyingElements.GetIndexIterator(); It; ++It)
		{
			SparseElementTypesCount.Get(*It) = 0;
			SparseElementsPresent.RemoveAtIndex(*It);
		}
		return true;
	}
} // namespace UE::Mass

//-----------------------------------------------------------------------------
// FMassArchetypeData
//-----------------------------------------------------------------------------
FMassArchetypeData::FMassArchetypeData(const FMassArchetypeCreationParams& CreationParams, const uint32 FallbackChunkMemorySize)
	: NumEntitiesPerChunk(UE::Mass::Private::UninitializedInt32)
	, EntityListOffsetWithinChunk(UE::Mass::Private::UninitializedInt32)
	, ChunkMemorySize(UE::Mass::SanitizeChunkMemorySize(CreationParams.ChunkMemorySize ? CreationParams.ChunkMemorySize : FallbackChunkMemorySize))
{
#if WITH_MASSENTITY_DEBUG
	DebugNames.Add(CreationParams.DebugName);
	DebugColor = CreationParams.DebugColor;
#endif // WITH_MASSENTITY_DEBUG
}

void FMassArchetypeData::ForEachFragmentType(TFunction< void(const UScriptStruct* /*Fragment*/)> Function) const
{
	for (const FMassArchetypeFragmentConfig& FragmentData : FragmentConfigs)
	{
		Function(FragmentData.GetFragmentType());
	}
}

void FMassArchetypeData::Initialize(const FMassEntityManager& EntityManager, const FMassElementBitSet& InCompositionBitSet
	, const uint32 ArchetypeDataVersion, UE::Mass::FSparseElementsStorage& InSparseElementsStorage)
{
	if (!ensureMsgf(Chunks.Num() == 0, TEXT("Trying to re-initialize non-empty Mass Archetype is not supported")))
	{
		return;
	}
	if (!ensureMsgf(CreatedArchetypeDataVersion == 0, TEXT("MassArchetype has already been initialized")))
	{
		return;
	}

	CreatedArchetypeDataVersion = ArchetypeDataVersion;
	SparseElementsStorage = &InSparseElementsStorage;

#if WITH_MASSENTITY_DEBUG
	DebugOwnerWindowState = EntityManager.GetProcessingWindowState();
	DebugOwnerManagerPtr = &EntityManager;
	DebugOwnerName = EntityManager.DebugGetName();
	DebugElementStatsStartFrame = GFrameCounter;
#endif // WITH_MASSENTITY_DEBUG
#if UE_MASS_TRACE_ENABLED
	TraceOwnerInfo = EntityManager.GetTraceOwnerInfo();
#endif // UE_MASS_TRACE_ENABLED

	CompositionBitSet = InCompositionBitSet;
	CompositionSignature = CompositionBitSet.ComputeFoldedSignature();

	ConfigureFragments(EntityManager);

	// Create templates for chunk fragments, for quicker chunks creation.
	BuildChunkFragmentsTemplate();

	EntityListOffsetWithinChunk = 0;

#if WITH_MASSENTITY_DEBUG
	// For unnamed archetype (DebugNames[0] == NAME_None) we push an extra identifier to allow debug tools to differentiate them
	if (IsUnnamedArchetype())
	{
		DebugNames.Add(FName(FString::Printf(TEXT("0x%X"), GetTypeHash(CompositionBitSet))));
	}
	SetDebugColor(DebugColor);
#endif // WITH_MASSENTITY_DEBUG
}

void FMassArchetypeData::InitializeWithSimilar(const FMassEntityManager& EntityManager, const FMassArchetypeData& BaseArchetype
	, FMassElementBitSet&& InCompositionBitSet, const UE::Mass::FArchetypeGroups& InGroups, const uint32 ArchetypeDataVersion
	, UE::Mass::FSparseElementsStorage& InSparseElementsStorage)
{
	checkf(IsInitialized() == false, TEXT("Trying to InitializeWithSimilar but this archetype has already been initialized"));

	// The composition delta between InCompositionBitSet and BaseArchetype may include tags, fragments,
	// and shared fragments. Shared fragment changes don't affect fragment configs or chunk data layout,
	// so the similar-archetype optimization (copying fragment configs from base) is still valid.

	CreatedArchetypeDataVersion = ArchetypeDataVersion;
	SparseElementsStorage = &InSparseElementsStorage;

#if WITH_MASSENTITY_DEBUG
	DebugOwnerWindowState = EntityManager.GetProcessingWindowState();
	DebugOwnerManagerPtr = &EntityManager;
	DebugOwnerName = EntityManager.DebugGetName();
	DebugElementStatsStartFrame = GFrameCounter;
#endif // WITH_MASSENTITY_DEBUG
#if UE_MASS_TRACE_ENABLED
	TraceOwnerInfo = EntityManager.GetTraceOwnerInfo();
#endif // UE_MASS_TRACE_ENABLED

	CompositionBitSet = MoveTemp(InCompositionBitSet);
	CompositionSignature = CompositionBitSet.ComputeFoldedSignature();
	if (CompositionBitSet.Get<FMassFragmentBitSet>() != BaseArchetype.CompositionBitSet.Get<FMassFragmentBitSet>())
	{
		ConfigureFragments(EntityManager);
	}
	else
	{
		FragmentConfigs = BaseArchetype.FragmentConfigs;
		FragmentIndexMap = BaseArchetype.FragmentIndexMap;
		TotalBytesPerEntity = BaseArchetype.TotalBytesPerEntity;
		NumEntitiesPerChunk = BaseArchetype.NumEntitiesPerChunk;
	}
	if (CompositionBitSet.Get<FMassChunkFragmentBitSet>() != BaseArchetype.CompositionBitSet.Get<FMassChunkFragmentBitSet>())
	{
		// a template copied wholesale would keep entries for chunk-fragment types absent from this composition,
		// and GetRequirementsChunkFragmentMapping walks the template as the composition's authority
		BuildChunkFragmentsTemplate();
	}
	else
	{
		ChunkFragmentsTemplate = BaseArchetype.ChunkFragmentsTemplate;
	}

	Groups = InGroups;

	EntityListOffsetWithinChunk = 0;

#if WITH_MASSENTITY_DEBUG
	SetDebugColor(DebugColor);
#endif // WITH_MASSENTITY_DEBUG
}

void FMassArchetypeData::BuildChunkFragmentsTemplate()
{
	checkf(ChunkFragmentsTemplate.IsEmpty(), TEXT("Rebuilding a non-empty chunk fragments template is not supported"));
	TArray<const UScriptStruct*, TInlineAllocator<16>> ChunkFragmentList;
	CompositionBitSet.Get<FMassChunkFragmentBitSet>().ExportTypes(ChunkFragmentList);
	ChunkFragmentList.Sort(FScriptStructSortOperator());
	for (const UScriptStruct* ChunkFragmentType : ChunkFragmentList)
	{
		check(ChunkFragmentType);
		ChunkFragmentsTemplate.Emplace(ChunkFragmentType);
	}
}

void FMassArchetypeData::RemoveChunkFragmentTemplatesOfTypes(const FMassElementBitSet& ElementTypes)
{
	ChunkFragmentsTemplate.RemoveAll([&ElementTypes](const FInstancedStruct& TemplateEntry)
		{
			const UScriptStruct* ChunkFragmentType = TemplateEntry.GetScriptStruct();
			return ChunkFragmentType && ElementTypes.Contains(ChunkFragmentType);
		});
}

void FMassArchetypeData::RemoveSparseElementsPresence(const FMassElementBitSet& ElementTypes)
{
	UE_MT_SCOPED_WRITE_ACCESS(SparseElementsCacheDetector);
	UE_MT_SCOPED_WRITE_ACCESS(ChunkIterationDetector);

	for (FMassArchetypeChunk& Chunk : Chunks)
	{
		if (Chunk.HasSparseElements())
		{
			bSparseElementsBitSetDirty |= Chunk.GetSparseElementsUnsafe().RemoveElementsOfTypes(ElementTypes);
		}
	}
}

void FMassArchetypeData::ConfigureFragments(const FMassEntityManager& EntityManager)
{
	TArray<const UScriptStruct*, TInlineAllocator<16>> SortedFragmentList;
	CompositionBitSet.Get<FMassFragmentBitSet>().ExportTypes(SortedFragmentList);

	SortedFragmentList.Sort(FScriptStructSortOperator());

	// Figure out how many bytes all of the individual fragments (and metadata) will cost per entity
	SIZE_T FragmentSizeTallyBytes = 0;

	// Alignment padding computation is currently very conservative and over-estimated.
	SIZE_T AlignmentPadding = 0;

	// Save room for the 'metadata' (entity array)
	FragmentSizeTallyBytes += sizeof(FMassEntityHandle);

	// Tally up the fragment sizes and place them in the index map
	FragmentConfigs.AddDefaulted(SortedFragmentList.Num());
	FragmentIndexMap.Reserve(SortedFragmentList.Num());

	for (int32 FragmentIndex = 0; FragmentIndex < SortedFragmentList.Num(); ++FragmentIndex)
	{
		const UScriptStruct* FragmentType = SortedFragmentList[FragmentIndex];
		check(FragmentType);
		const int32 StructureSize = FragmentType->GetStructureSize();
		FragmentConfigs[FragmentIndex].SetFragmentType(FragmentType);

		AlignmentPadding += static_cast<SIZE_T>(FragmentType->GetMinAlignment());
		FragmentSizeTallyBytes += static_cast<SIZE_T>(FragmentConfigs[FragmentIndex].GetStructSize());

		FragmentIndexMap.Add(FragmentType, FragmentIndex);
	}

	checkf(FragmentSizeTallyBytes < TNumericLimits<uint32>::Max(), TEXT("Single entity's size exceeds 2^32. This is not supported."));
	TotalBytesPerEntity = static_cast<uint32>(FragmentSizeTallyBytes);
	const SIZE_T ChunkAvailableSize = GetChunkAllocSize() - AlignmentPadding;
	checkf(TotalBytesPerEntity <= ChunkAvailableSize, TEXT("Single entity's size is larger than max chunk size - no entities will be created."));

	NumEntitiesPerChunk = static_cast<int32>(ChunkAvailableSize / TotalBytesPerEntity);

	// Set up the offsets for each fragment into the chunk data
	int32 CurrentOffset = NumEntitiesPerChunk * sizeof(FMassEntityHandle);
	for (FMassArchetypeFragmentConfig& FragmentData : FragmentConfigs)
	{
		// GetFragmentData multiplies the entity index by StructureSize, so a zero here would quietly alias
		// every entity onto element 0 rather than failing. Verify before anything can depend on it.
		checkf(FragmentData.GetStructSize() > 0, TEXT("FMassArchetypeFragmentConfig::StructureSize must be cached before computing chunk offsets."));

		CurrentOffset = Align(CurrentOffset, FragmentData.GetFragmentType()->GetMinAlignment());
		FragmentData.SetArrayOffsetWithinChunk(CurrentOffset);
		const int32 SizeOfThisFragmentArray = NumEntitiesPerChunk * FragmentData.GetStructSize();
		CurrentOffset += SizeOfThisFragmentArray;
	}
}

void FMassArchetypeData::AddEntity(FMassEntityHandle Entity, const FMassArchetypeSharedFragmentValues& SharedFragmentValues)
{
	const int32 AbsoluteIndex = AddEntityInternal(Entity, SharedFragmentValues);

	// Initialize fragments
	const int32 ChunkIndex = AbsoluteIndex / NumEntitiesPerChunk;
	const int32 IndexWithinChunk = AbsoluteIndex - (NumEntitiesPerChunk * ChunkIndex);

	FMassArchetypeChunk& Chunk = Chunks[ChunkIndex];
	for (const FMassArchetypeFragmentConfig& FragmentConfig : FragmentConfigs)
	{
		void* FragmentPtr = FragmentConfig.GetFragmentData(Chunk.GetRawMemory(), IndexWithinChunk);
		FragmentConfig.GetFragmentType()->InitializeStruct(FragmentPtr);
	}
}

int32 FMassArchetypeData::AddEntityInternal(FMassEntityHandle Entity, const FMassArchetypeSharedFragmentValues& SharedFragmentValues)
{
	checkf(SharedFragmentValues.IsSorted(), TEXT("Expecting shared fragment values to be previously sorted"));
	checkfSlow(SharedFragmentValues.DoesMatchComposition(CompositionBitSet)
		, TEXT("Expecting values for every specified shared fragment in the archetype and only those"));

	++ArchetypeVersion;

	int32 IndexWithinChunk = 0;
	int32 AbsoluteIndex = 0;

	FMassArchetypeChunk& DestinationChunk = GetOrAddChunk(SharedFragmentValues, AbsoluteIndex, IndexWithinChunk);
	DestinationChunk.AddInstance();

	// Add to the table and map
	EntityMap.Add(Entity.Index, AbsoluteIndex);
	PeakEntityCount = FMath::Max(PeakEntityCount, EntityMap.Num());
	DestinationChunk.GetEntityArrayElementRef(EntityListOffsetWithinChunk, IndexWithinChunk) = Entity;

	return AbsoluteIndex;
}

FStructView FMassArchetypeData::AddSparseElementToEntity(FMassEntityHandle EntityHandle, TNotNull<const UScriptStruct*> ElementType)
{
	checkf(UE::Mass::IsSparse(ElementType), TEXT("%s is not a sparse element"), *ElementType->GetName());

	UE_MT_SCOPED_WRITE_ACCESS(SparseElementsCacheDetector);
	UE_MT_SCOPED_READ_ACCESS(ChunkIterationDetector);

	FMassEntityInChunkDataHandle EntityInChunkHandle = MakeEntityHandle(EntityHandle.Index);
	UE::Mass::FChunkSparseElements& SparseElements = Chunks[EntityInChunkHandle.ChunkIndex].GetSparseElements(NumEntitiesPerChunk);

	const UE::Mass::FChunkSparseElements::FPresenceChange Change = SparseElements.Add(EntityInChunkHandle, ElementType);
	bSparseElementsBitSetDirty |= Change.bChunkPresenceChanged;
	DebugCountSparseElementAdds(Change);

	// Sparse elements storage stores only fragments
	if (UE::Mass::IsA<FMassTag>(ElementType))
	{
		return {};
	}

	CA_ASSUME(SparseElementsStorage);
	return SparseElementsStorage->AddElementToEntity(EntityHandle, ElementType);
}

void FMassArchetypeData::RemoveSparseElementFromEntity(FMassEntityHandle EntityHandle, TNotNull<const UScriptStruct*> ElementType)
{
	UE_MT_SCOPED_WRITE_ACCESS(SparseElementsCacheDetector);
	UE_MT_SCOPED_READ_ACCESS(ChunkIterationDetector);

	FMassEntityInChunkDataHandle EntityInChunkHandle = MakeEntityHandle(EntityHandle.Index);
	UE::Mass::FChunkSparseElements& SparseElements = Chunks[EntityInChunkHandle.ChunkIndex].GetSparseElementsUnsafe();

	if (SparseElements.IsEmpty() == false)
	{
		if (UE::Mass::IsA<FMassTag>(ElementType) == false)
		{
			CA_ASSUME(SparseElementsStorage);
			SparseElementsStorage->RemoveElementFromEntity(EntityHandle, ElementType);
		}
		const UE::Mass::FChunkSparseElements::FPresenceChange Change = SparseElements.Remove(EntityInChunkHandle, ElementType);
		bSparseElementsBitSetDirty |= Change.bChunkPresenceChanged;
		DebugCountSparseElementRemoves(Change);
	}
}

void FMassArchetypeData::RemoveSparseElementFromEntity(FMassEntityHandle EntityHandle, const FMassElementBitSet& SparseElementsBitSet)
{
	UE_MT_SCOPED_WRITE_ACCESS(SparseElementsCacheDetector);
	UE_MT_SCOPED_READ_ACCESS(ChunkIterationDetector);

	FMassEntityInChunkDataHandle EntityInChunkHandle = MakeEntityHandle(EntityHandle.Index);
	UE::Mass::FChunkSparseElements& SparseElements = Chunks[EntityInChunkHandle.ChunkIndex].GetSparseElementsUnsafe();

	if (SparseElements.IsEmpty() == false)
	{
		for (FMassElementBitSet::FIndexIterator It = SparseElementsBitSet.GetIndexIterator(); It; ++It)
		{
			const UScriptStruct* ElementType = FMassElementBitSet::GetTypeAtIndex(*It);
			if (UE::Mass::IsA<FMassTag>(ElementType) == false)
			{
				CA_ASSUME(SparseElementsStorage);
				SparseElementsStorage->RemoveElementFromEntity(EntityHandle, ElementType);
			}
			const UE::Mass::FChunkSparseElements::FPresenceChange Change = SparseElements.Remove(EntityInChunkHandle, ElementType);
			bSparseElementsBitSetDirty |= Change.bChunkPresenceChanged;
			DebugCountSparseElementRemoves(Change);
		}
	}
}

FStructView FMassArchetypeData::GetMutableSparseElementDataForEntity(TNotNull<const UScriptStruct*> ElementType, const FMassEntityHandle EntityHandle) const
{
	check(UE::Mass::IsA<FMassTag>(ElementType) == false);
	CA_ASSUME(SparseElementsStorage);
	return SparseElementsStorage->GetMutableElementDataForEntity(EntityHandle, ElementType);
}

FConstStructView FMassArchetypeData::GetSparseElementDataForEntity(TNotNull<const UScriptStruct*> ElementType, const FMassEntityHandle EntityHandle) const
{
	check(UE::Mass::IsA<FMassTag>(ElementType) == false);
	CA_ASSUME(SparseElementsStorage);
	return SparseElementsStorage->GetElementDataForEntity(EntityHandle, ElementType);
}

FMassElementBitSet FMassArchetypeData::GetSparseElementsBitSetForEntity(const FMassEntityHandle EntityHandle) const
{
	FMassEntityInChunkDataHandle EntityInChunkHandle = MakeEntityHandle(EntityHandle.Index);
	checkSlow(Chunks.IsValidIndex(EntityInChunkHandle.ChunkIndex));
	return Chunks[EntityInChunkHandle.ChunkIndex].HasSparseElements()
		? Chunks[EntityInChunkHandle.ChunkIndex].GetSparseElementsUnsafe().GetElementsForEntity(EntityInChunkHandle)
		: FMassElementBitSet();
}

FMassArchetypeChunk& FMassArchetypeData::GetOrAddChunk(const FMassArchetypeSharedFragmentValues& SharedFragmentValues, int32& OutAbsoluteIndex, int32& OutIndexWithinChunk)
{
	UE_MT_SCOPED_WRITE_ACCESS(ChunkIterationDetector);

	const int32 NumChunks = Chunks.Num();

	int32 StartingChunk = GetCheckedFirstChunkWithSpaceHint();
	// No shared fragment values -> a single values group, so the per-hash hint would just mirror the global
	// one; skip the map and its hashing entirely for the common case (InvalidateChunkSpaceHint mirrors this).
	int32* PerHashHint = nullptr;
	if (!SharedFragmentValues.IsEmpty())
	{
		// The pointer stays valid only while nothing inserts into the map.
		// Neither the rest of this function nor AcquireChunkForPlacement inserts.
		PerHashHint = &FirstChunkWithSpaceHintByHash.FindOrAdd(GetTypeHash(SharedFragmentValues), 0);
		// local copy keeps the dereference out of the macro expansion, where /analyze flags it as ignored (C6269)
		const int32 PerHashHintValue = *PerHashHint;
		if (!testableEnsureMsgf(PerHashHintValue <= NumChunks
			, "FMassArchetypeData::FirstChunkWithSpaceHintByHash entry (%d) is past Chunks.Num() (%d)"
			, PerHashHintValue, NumChunks))
		{
			*PerHashHint = 0;
		}
		// Below the global hint is exactly full for every hash too, so raising the per-hash entry to it is a scan
		// cost saving only: a cold entry would otherwise start at 0 and get walked up by the scan regardless.
		*PerHashHint = FMath::Max(*PerHashHint, FirstChunkWithSpaceHint);
		StartingChunk = *PerHashHint;
	}

	const int32 ChunkIndex = AcquireChunkForPlacement(SharedFragmentValues, StartingChunk, PerHashHint
		, /*bStopAtMatchingEmptyChunk=*/false, OutIndexWithinChunk);
	OutAbsoluteIndex = ChunkIndex * NumEntitiesPerChunk + OutIndexWithinChunk;
	return Chunks[ChunkIndex];
}

int32 FMassArchetypeData::AcquireChunkForPlacement(const FMassArchetypeSharedFragmentValues& SharedFragmentValues, const int32 StartingChunk
	, int32* PerHashHint, const bool bStopAtMatchingEmptyChunk, int32& OutIndexWithinChunk)
{
	checkfSlow(PerHashHint == nullptr || StartingChunk == *PerHashHint
		, TEXT("Seed StartingChunk from the entry: above it the advance never fires for the whole scan, below it the ")
		  TEXT("entry's own lower bound is already wrong. Costs scanning either way, never a wrong placement."));

	OutIndexWithinChunk = 0;

	const int32 NumChunks = Chunks.Num();
	int32 EmptyChunkIndex = INDEX_NONE;

	// Check chunks for a free spot (trying to reuse the earlier ones first so later ones might get freed up)
	for (int32 ChunkIndex = StartingChunk; ChunkIndex < NumChunks; ++ChunkIndex)
	{
		FMassArchetypeChunk& Chunk = Chunks[ChunkIndex];
		if (Chunk.GetNumInstances() == 0)
		{
			// Remember the first empty chunk but continue looking for a chunk that has space and the same values group
			if (EmptyChunkIndex == INDEX_NONE)
			{
				EmptyChunkIndex = ChunkIndex;
			}
			if (bStopAtMatchingEmptyChunk && Chunk.GetSharedFragmentValues().IsEquivalent(SharedFragmentValues))
			{
				// The recycle below stays targeted at EmptyChunkIndex, the lowest empty index, not this chunk.
				// Recycle() rewrites the values either way, so a stale match buys nothing over the lower index.
				// Filling the earliest chunk keeps later ones removable once they become trailing.
				break;
			}
		}
		else if (Chunk.GetNumInstances() < NumEntitiesPerChunk && Chunk.GetSharedFragmentValues().IsEquivalent(SharedFragmentValues))
		{
			OutIndexWithinChunk = Chunk.GetNumInstances();
			return ChunkIndex;
		}
		else
		{
			// Full, or non-empty with different shared values - unusable for SharedFragmentValues either way
			// until it empties, which pulls the hints back down.
			if (PerHashHint && ChunkIndex == *PerHashHint)
			{
				*PerHashHint = ChunkIndex + 1;
			}
			if (ChunkIndex == FirstChunkWithSpaceHint && Chunk.GetNumInstances() == NumEntitiesPerChunk)
			{
				// Still an unbroken run of full chunks starting at the hint: push it past this one.
				FirstChunkWithSpaceHint = ChunkIndex + 1;
			}
		}
	}

	// opening a chunk can give its group a second partial chunk: bStopAtMatchingEmptyChunk ends the scan at an empty chunk below the partial one
	// raised on every open, not only after that early stop, as the conservative choice
	bMayHaveCompactableChunks = true;

	// No partial chunk of this group up to where the scan ended, so recycle the lowest empty chunk regardless of its stale values.
	if (EmptyChunkIndex != INDEX_NONE)
	{
		Chunks[EmptyChunkIndex].Recycle(ChunkFragmentsTemplate, SharedFragmentValues);
		return EmptyChunkIndex;
	}

	const int32 NewChunkIndex = Chunks.Emplace(GetChunkAllocSize(), ChunkFragmentsTemplate, SharedFragmentValues);
	PeakChunkCount = FMath::Max(PeakChunkCount, Chunks.Num());
	return NewChunkIndex;
}

int32 FMassArchetypeData::GetCheckedFirstChunkWithSpaceHint()
{
	if (!testableEnsureMsgf(FirstChunkWithSpaceHint <= Chunks.Num()
		, "FMassArchetypeData::FirstChunkWithSpaceHint (%d) is past Chunks.Num() (%d)"
		, FirstChunkWithSpaceHint, Chunks.Num()))
	{
		FirstChunkWithSpaceHint = 0;
	}
	return FirstChunkWithSpaceHint;
}

void FMassArchetypeData::InvalidateChunkSpaceHint(int32 ChunkIndex
	, const FMassArchetypeSharedFragmentValues& ChunkSharedFragmentValues, bool bChunkIsNowEmpty, int32 NumInstancesRemoved)
{
	const bool bChunkWasFull = ((Chunks[ChunkIndex].GetNumInstances() + NumInstancesRemoved) == NumEntitiesPerChunk);
	bMayHaveCompactableChunks = bMayHaveCompactableChunks || (bChunkWasFull && !bChunkIsNowEmpty);
	FirstChunkWithSpaceHint = FMath::Min(FirstChunkWithSpaceHint, ChunkIndex);
	if (bChunkIsNowEmpty)
	{
		// An empty chunk can be recycled by any shared-values group, so every entry that advanced past this
		// index comes back down, not just the chunk's own.
		for (TPair<uint32, int32>& HintEntry : FirstChunkWithSpaceHintByHash)
		{
			HintEntry.Value = FMath::Min(HintEntry.Value, ChunkIndex);
		}
	}
	else if (!ChunkSharedFragmentValues.IsEmpty())
	{
		if (int32* PerHashHint = FirstChunkWithSpaceHintByHash.Find(GetTypeHash(ChunkSharedFragmentValues)))
		{
			*PerHashHint = FMath::Min(*PerHashHint, ChunkIndex);
		}
	}
}

void FMassArchetypeData::TrimTrailingEmptyChunks()
{
	while ((Chunks.Num() > 0) && (Chunks.Last().GetNumInstances() == 0))
	{
		Chunks.RemoveAt(Chunks.Num() - 1, EAllowShrinking::No);
	}
}

void FMassArchetypeData::RemoveEntity(FMassEntityHandle Entity)
{
	const int32 AbsoluteIndex = EntityMap.FindAndRemoveChecked(Entity.Index);

	// Destroy fragments
	const int32 ChunkIndex = AbsoluteIndex / NumEntitiesPerChunk;
	const int32 IndexWithinChunk = AbsoluteIndex - (NumEntitiesPerChunk * ChunkIndex);
	FMassArchetypeChunk& Chunk = Chunks[ChunkIndex];

	for (const FMassArchetypeFragmentConfig& FragmentConfig : FragmentConfigs)
	{
		// Destroy the fragment data
		void* DyingFragmentPtr = FragmentConfig.GetFragmentData(Chunk.GetRawMemory(), IndexWithinChunk);
		FragmentConfig.GetFragmentType()->DestroyStruct(DyingFragmentPtr);
	}

	if (Chunk.HasSparseElements())
	{
		UE_MT_SCOPED_WRITE_ACCESS(SparseElementsCacheDetector);
		UE::Mass::FChunkSparseElements& SparseElements = Chunk.GetSparseElementsUnsafe();
		const FMassElementBitSet& ElementsBitSet = SparseElements.GetElementsForEntityUnsafe(IndexWithinChunk);
		SparseElementsStorage->RemoveEntity(Entity, ElementsBitSet);
		bSparseElementsBitSetDirty |= SparseElements.UpdateElementsPresenceOnEntityRemoval(IndexWithinChunk);
	}

	RemoveEntityInternal(AbsoluteIndex);
	HandleEntitiesRemoved();
}

void FMassArchetypeData::RemoveEntityInternal(const int32 AbsoluteIndex)
{
	UE_MT_SCOPED_WRITE_ACCESS(ChunkIterationDetector);

	++EntityOrderVersion;
	++ArchetypeVersion;

	const int32 ChunkIndex = AbsoluteIndex / NumEntitiesPerChunk;
	const int32 IndexWithinChunk = AbsoluteIndex - (NumEntitiesPerChunk * ChunkIndex);

	FMassArchetypeChunk& Chunk = Chunks[ChunkIndex];

	const int32 IndexToSwapFrom = Chunk.GetNumInstances() - 1;

	// Remove and swap the last entry in the chunk to the location of the removed item (if it's not the same as the dying entry)
	if (IndexToSwapFrom != IndexWithinChunk)
	{
		for (const FMassArchetypeFragmentConfig& FragmentConfig : FragmentConfigs)
		{
			void* DyingFragmentPtr = FragmentConfig.GetFragmentData(Chunk.GetRawMemory(), IndexWithinChunk);
			void* MovingFragmentPtr = FragmentConfig.GetFragmentData(Chunk.GetRawMemory(), IndexToSwapFrom);

			// Move last entry
			FMemory::Memcpy(DyingFragmentPtr, MovingFragmentPtr, FragmentConfig.GetStructSize());
		}

		if (Chunk.HasSparseElements())
		{
			UE::Mass::FChunkSparseElements& ChunkSparseElements = Chunk.GetSparseElementsUnsafe();
			ChunkSparseElements.GetElementsForEntityUnsafe(IndexWithinChunk) = MoveTemp(ChunkSparseElements.GetElementsForEntityUnsafe(IndexToSwapFrom));
		}

		// Update the entity table and map
		const FMassEntityHandle EntityBeingSwapped = Chunk.GetEntityArrayElementRef(EntityListOffsetWithinChunk, IndexToSwapFrom);
		Chunk.GetEntityArrayElementRef(EntityListOffsetWithinChunk, IndexWithinChunk) = EntityBeingSwapped;
		EntityMap.FindChecked(EntityBeingSwapped.Index) = AbsoluteIndex;
	}

	Chunk.RemoveInstance();
	InvalidateChunkSpaceHint(ChunkIndex, Chunk.GetSharedFragmentValues(), Chunk.GetNumInstances() == 0, /*NumInstancesRemoved=*/1);

	// If the chunk itself is empty now, see if we can remove it entirely
	TrimTrailingEmptyChunks();
}

void FMassArchetypeData::HandleEntitiesRemoved()
{
	if (Chunks.Num() == 0)
	{
		++DrainCount;
	}
}

int32 FMassArchetypeData::TryResolveRangeLength(
	const FMassArchetypeEntityCollection::FArchetypeEntityRange EntityRange, const ANSICHAR* CallerName) const
{
	if (!testableEnsureAlwaysMsgf(EntityRange.IsSet() && Chunks.IsValidIndex(EntityRange.ChunkIndex) && EntityRange.Length >= 0
		, "%hs: expecting valid entity ranges", CallerName))
	{
		return INDEX_NONE;
	}

	const FMassArchetypeChunk& Chunk = Chunks[EntityRange.ChunkIndex];
	const int32 RangeLength = CalculateRangeLength(EntityRange, Chunk);
	if (RangeLength != 0 && !testableEnsureAlwaysMsgf(Chunk.IsValidSubChunk(EntityRange.SubchunkStart, RangeLength)
		, "%hs: entity range extends past the chunk's current population, indicating a stale entity collection", CallerName))
	{
		return INDEX_NONE;
	}

	return RangeLength;
}

FMassArchetypeData::FResolvedEntityRange FMassArchetypeData::TryResolveEntityRange(
	const FMassArchetypeEntityCollection::FArchetypeEntityRange EntityRange, const ANSICHAR* CallerName)
{
	const int32 RangeLength = TryResolveRangeLength(EntityRange, CallerName);
	return RangeLength != INDEX_NONE ? FResolvedEntityRange(Chunks[EntityRange.ChunkIndex], RangeLength) : FResolvedEntityRange();
}

void FMassArchetypeData::BatchDestroyEntityChunks(FMassArchetypeEntityCollection::FConstEntityRangeArrayView EntityRangeContainer, TArray<FMassEntityHandle>& OutEntitiesRemoved)
{
	const int32 InitialOutEntitiesCount = OutEntitiesRemoved.Num();

	// Sorting the subchunks info so that subchunks of a given chunk are processed "from the back". Otherwise removing
	// a subchunk from the front of the chunk would inevitably invalidate following subchunks' information.
	FMassArchetypeEntityCollection::FEntityRangeArray SortedRangeCollection(EntityRangeContainer);
	SortedRangeCollection.Sort([](const FMassArchetypeEntityCollection::FArchetypeEntityRange& A, const FMassArchetypeEntityCollection::FArchetypeEntityRange& B)
		{
			return A.ChunkIndex < B.ChunkIndex || (A.ChunkIndex == B.ChunkIndex && A.SubchunkStart > B.SubchunkStart);
		});

	for (const FMassArchetypeEntityCollection::FArchetypeEntityRange& EntityRange : SortedRangeCollection)
	{
		const FResolvedEntityRange ResolvedRange = TryResolveEntityRange(EntityRange, __FUNCTION__);
		if (!ResolvedRange.IsValid() || ResolvedRange.IsEmpty())
		{
			continue;
		}
		FMassArchetypeChunk& Chunk = ResolvedRange.GetChunkChecked();
		const int32 RangeLength = ResolvedRange.GetLength();

		// gather entities we're about to remove
		FMassEntityHandle* DyingEntityPtr = &Chunk.GetEntityArrayElementRef(EntityListOffsetWithinChunk, EntityRange.SubchunkStart);
		OutEntitiesRemoved.Append(DyingEntityPtr, RangeLength);

		if (Chunk.HasSparseElements())
		{
			UE_MT_SCOPED_WRITE_ACCESS(SparseElementsCacheDetector);
			for (int32 RelativeIndex = 0; RelativeIndex < RangeLength; ++RelativeIndex)
			{
				UE::Mass::FChunkSparseElements& SparseElements = Chunk.GetSparseElementsUnsafe();
				FMassElementBitSet& ElementsBitSet = SparseElements.GetElementsForEntityUnsafe(EntityRange.SubchunkStart + RelativeIndex);
				SparseElementsStorage->RemoveEntity(DyingEntityPtr[RelativeIndex], ElementsBitSet);
				bSparseElementsBitSetDirty |= SparseElements.UpdateElementsPresenceOnEntityRemoval(EntityRange.SubchunkStart + RelativeIndex);
				ElementsBitSet.Reset();
			}
		}

		for (const FMassArchetypeFragmentConfig& FragmentConfig : FragmentConfigs)
		{
			// Destroy the fragment data
			void* DyingFragmentPtr = FragmentConfig.GetFragmentData(Chunk.GetRawMemory(), EntityRange.SubchunkStart);
			FragmentConfig.GetFragmentType()->DestroyStruct(DyingFragmentPtr, RangeLength);
		}

		BatchRemoveEntitiesInternal(EntityRange.ChunkIndex, EntityRange.SubchunkStart, RangeLength);
	}

	for (int i = InitialOutEntitiesCount; i < OutEntitiesRemoved.Num(); ++i)
	{
		EntityMap.FindAndRemoveChecked(OutEntitiesRemoved[i].Index);
	}

	// If the chunk itself is empty now, see if we can remove it entirely
	{
		// scoped separately since BatchRemoveEntitiesInternal called above claims the non-reentrant detector itself
		UE_MT_SCOPED_WRITE_ACCESS(ChunkIterationDetector);
		TrimTrailingEmptyChunks();
	}

	if (OutEntitiesRemoved.Num() > InitialOutEntitiesCount)
	{
		HandleEntitiesRemoved();
	}
}

bool FMassArchetypeData::HasSparseElementForEntity(TNotNull<const UScriptStruct*> ElementType, const FMassEntityHandle EntityHandle) const
{
	const FMassEntityInChunkDataHandle EntityInChunkHandle = MakeEntityHandle(EntityHandle.Index);
	return HasSparseElementForEntity(ElementType, EntityInChunkHandle);
}

bool FMassArchetypeData::HasSparseElementForEntity(TNotNull<const UScriptStruct*> ElementType, const FMassEntityInChunkDataHandle& EntityInChunkHandle) const
{
	checkf(Chunks.IsValidIndex(EntityInChunkHandle.ChunkIndex), TEXT("%hs: Invalid chunk index (%d out of %d)")
		, __FUNCTION__, EntityInChunkHandle.ChunkIndex, Chunks.Num());

	return Chunks[EntityInChunkHandle.ChunkIndex].HasSparseElements()
		&& Chunks[EntityInChunkHandle.ChunkIndex].GetSparseElementsUnsafe().Contains(EntityInChunkHandle, ElementType);
}

void* FMassArchetypeData::GetFragmentDataForEntityInternal(TNotNull<const UScriptStruct*> FragmentType, const FMassEntityHandle EntityHandle
	, const UE::Mass::Debug::EFragmentAccessIntent Intent)
{
	checkf(UE::Mass::IsA<FMassFragment>(FragmentType), TEXT("%s is not a fragment type"), *FragmentType->GetName());

	if (const int32* FragmentIndex = FragmentIndexMap.Find(FragmentType))
	{
#if WITH_MASSENTITY_DEBUG
		// Checked here rather than in the public wrappers so the sparse-element fallback below stays outside the
		// detector's coverage, as documented.
		if (UNLIKELY(UE::Mass::Debug::GDetectExternalFragmentAccessMode > 0))
		{
			DebugCheckExternalAccess(Intent, FragmentType);
		}
#endif // WITH_MASSENTITY_DEBUG
		FMassRawEntityInChunkData InternalIndex = MakeEntityHandle(EntityHandle.Index);
		return FragmentConfigs[*FragmentIndex].GetFragmentData(InternalIndex.ChunkRawMemory, InternalIndex.IndexWithinChunk);
	}

	// Not in the regular fragment map - look it up as a sparse fragment.
	// Note that it's fine to return the pointer from the resulting view, since worst-case-scenario
	// it returns a default-constructed FStructView whose GetMemory() returns nullptr.
	return UE::Mass::IsSparse(FragmentType) ? GetMutableSparseElementDataForEntity(FragmentType, EntityHandle).GetMemory() : nullptr;
}

void* FMassArchetypeData::GetMutableFragmentDataForEntityChecked(TNotNull<const UScriptStruct*> FragmentType, const FMassEntityHandle EntityHandle)
{
	void* ReturnPtr = GetMutableFragmentDataForEntity(FragmentType, EntityHandle);
	checkf(ReturnPtr, TEXT("Entity %s has neither a regular nor a sparse fragment of type %s"), *EntityHandle.DebugGetDescription(), *FragmentType->GetName());
	return ReturnPtr;
}

const void* FMassArchetypeData::GetFragmentDataForEntityChecked(TNotNull<const UScriptStruct*> FragmentType, const FMassEntityHandle EntityHandle) const
{
	const void* ReturnPtr = GetFragmentDataForEntity(FragmentType, EntityHandle);
	checkf(ReturnPtr, TEXT("Entity %s has neither a regular nor a sparse fragment of type %s")
		, *EntityHandle.DebugGetDescription(), *FragmentType->GetName());
	return ReturnPtr;
}

void* FMassArchetypeData::GetMutableFragmentDataForEntity(TNotNull<const UScriptStruct*> FragmentType, const FMassEntityHandle EntityHandle)
{
	return GetFragmentDataForEntityInternal(FragmentType, EntityHandle, UE::Mass::Debug::EFragmentAccessIntent::Write);
}

const void* FMassArchetypeData::GetFragmentDataForEntity(TNotNull<const UScriptStruct*> FragmentType, const FMassEntityHandle EntityHandle) const
{
	// const delegates to the shared internal lookup via const_cast to avoid code duplication. Safe because
	// the internal accessor's return value is not written through in the const call path.
	return const_cast<FMassArchetypeData*>(this)->GetFragmentDataForEntityInternal(FragmentType, EntityHandle
		, UE::Mass::Debug::EFragmentAccessIntent::Read);
}

bool FMassArchetypeData::DoesEntityMatchSparseComposition(const FMassEntityInChunkDataHandle& EntityInChunkHandle
	, const FMassElementBitSet& RequiredAllSparseElements, const FMassElementBitSet& RequiredAnySparseElements, const FMassElementBitSet& RequiredNoneSparseElements) const
{
	checkf(Chunks.IsValidIndex(EntityInChunkHandle.ChunkIndex), TEXT("%hs: Invalid chunk index (%d out of %d)")
		, __FUNCTION__, EntityInChunkHandle.ChunkIndex, Chunks.Num());

	if (Chunks[EntityInChunkHandle.ChunkIndex].HasSparseElements())
	{
		const FMassElementBitSet& ElementsCollection = Chunks[EntityInChunkHandle.ChunkIndex].GetSparseElementsUnsafe().GetElementsForEntity(EntityInChunkHandle);
		return (RequiredAllSparseElements.IsEmpty() || ElementsCollection.HasAll(RequiredAllSparseElements))
			&& (RequiredAnySparseElements.IsEmpty() || ElementsCollection.HasAny(RequiredAnySparseElements))
			&& ElementsCollection.HasNone(RequiredNoneSparseElements);
	}

	// no sparse elements, so the entity "matches" only if the requirements are empty
	return RequiredAllSparseElements.IsEmpty() && RequiredAnySparseElements.IsEmpty();
}

void FMassArchetypeData::SetSharedFragmentsData(const FMassEntityHandle Entity, const FMassEntityInChunkDataHandle EntityInChunkHandle, FMassArchetypeSharedFragmentValues&& SharedFragmentValues)
{
	int32 NewAbsoluteIndex = 0;
	int32 NewIndexWithinChunk = 0;
	FMassArchetypeChunk& NewChunk = GetOrAddChunk(SharedFragmentValues, NewAbsoluteIndex, NewIndexWithinChunk);
	FMassArchetypeChunk& OldChunk = Chunks[EntityInChunkHandle.ChunkIndex];

	if (ensureMsgf(&NewChunk != &OldChunk, TEXT("Found target chunk is the same as the source chunk. Probably "
		"caused by setting shared fragment values resulted in no change, meaning the target values equal the source values")))
	{
		NewChunk.AddInstance();

		// Update the new entity in the table and map
		EntityMap[Entity.Index] = NewAbsoluteIndex;
		NewChunk.GetEntityArrayElementRef(EntityListOffsetWithinChunk, NewIndexWithinChunk) = Entity;

		// Move the current entity fragments into the new chunk
		MoveFragmentsToNewLocationInternal({ NewChunk.GetRawMemory(), NewIndexWithinChunk }, { EntityInChunkHandle.ChunkRawMemory, EntityInChunkHandle.IndexWithinChunk }, 1);

		if (OldChunk.HasSparseElements())
		{
			// even though the cumulative bitset remains valid (see below) the per-chunk presence bitsets do change,
			// and a concurrent cache rebuild could observe them in a torn state, so we still claim write access
			UE_MT_SCOPED_WRITE_ACCESS(SparseElementsCacheDetector);
			UE::Mass::FChunkSparseElements& OldSparseElements = OldChunk.GetSparseElementsUnsafe();
			UE::Mass::FChunkSparseElements& NewSparseElements = NewChunk.GetSparseElements(NumEntitiesPerChunk);
			// note that we don't have to update bSparseElementsBitSetDirty since we're moving elements
			// between chunks of the same archetype so the archetype's cumulative CachedSparseElementsBitSet
			// won't be affected
			NewSparseElements.MoveElementsFrom(OldSparseElements, EntityInChunkHandle.IndexWithinChunk, NewIndexWithinChunk, 1);
		}

		// Clean up the old chunk
		RemoveEntityInternal(EntityInChunkHandle.GetAbsoluteIndex(NumEntitiesPerChunk));
	}
}

void FMassArchetypeData::MoveEntityToAnotherArchetype(const FMassEntityHandle Entity, FMassArchetypeData& NewArchetype, const FMassArchetypeSharedFragmentValues* SharedFragmentValuesOverride)
{
	check(&NewArchetype != this);

	const int32 AbsoluteIndex = EntityMap.FindAndRemoveChecked(Entity.Index);
	const int32 ChunkIndex = AbsoluteIndex / NumEntitiesPerChunk;
	const int32 IndexWithinChunk = AbsoluteIndex - (NumEntitiesPerChunk * ChunkIndex);
	FMassArchetypeChunk& Chunk = Chunks[ChunkIndex];

	const int32 NewAbsoluteIndex = NewArchetype.AddEntityInternal(Entity, SharedFragmentValuesOverride ? *SharedFragmentValuesOverride : Chunk.GetSharedFragmentValues());
	const int32 NewChunkIndex = NewAbsoluteIndex / NewArchetype.NumEntitiesPerChunk;
	const int32 NewIndexWithinChunk = NewAbsoluteIndex - (NewArchetype.NumEntitiesPerChunk * NewChunkIndex);
	FMassArchetypeChunk& NewChunk = NewArchetype.Chunks[NewChunkIndex];

	UE_TRACE_MASS_ARCHETYPE_CREATED(NewArchetype)
	UE_TRACE_MASS_ENTITY_MOVED(Entity, NewArchetype)

	MoveFragmentsToAnotherArchetypeInternal(NewArchetype, NewChunk, NewIndexWithinChunk, Chunk, IndexWithinChunk, /*Count=*/1);

	RemoveEntityInternal(AbsoluteIndex);
	HandleEntitiesRemoved();
}

int32 FMassArchetypeData::ExecuteForSubchunk(FMassExecutionContext& RunContext, const FMassExecuteFunction& Function
	, const FMassQueryRequirementIndicesMapping& RequirementMapping
	, const int32 ChunkIndex, const int32 SubchunkStart, const int32 SubchunkLength
	, const FMassQueryExecutionFilter& Filter, uint32* InOutPrevSharedHash)
{
	if (SubchunkLength == 0)
	{
		return 0;
	}

	FMassArchetypeChunk& Chunk = Chunks[ChunkIndex];
	checkf((SubchunkStart + SubchunkLength) <= Chunk.GetNumInstances()
		, TEXT("Invalid subchunk, it is going over the number of instances in the chunk."));

	// Shared fragment binding: hash-optimized when InOutPrevSharedHash is provided, unconditional otherwise
	if (InOutPrevSharedHash)
	{
		const uint32 SharedFragmentValuesHash = GetTypeHash(Chunk.GetSharedFragmentValues());
		if (*InOutPrevSharedHash != SharedFragmentValuesHash)
		{
			*InOutPrevSharedHash = SharedFragmentValuesHash;
			BindConstSharedFragmentRequirements(RunContext, Chunk.GetSharedFragmentValues(), RequirementMapping.ConstSharedFragments);
			BindSharedFragmentRequirements(RunContext, Chunk.GetMutableSharedFragmentValues(), RequirementMapping.SharedFragments);
		}
	}
	else
	{
		BindConstSharedFragmentRequirements(RunContext, Chunk.GetSharedFragmentValues(), RequirementMapping.ConstSharedFragments);
		BindSharedFragmentRequirements(RunContext, Chunk.GetMutableSharedFragmentValues(), RequirementMapping.SharedFragments);
	}

	BindChunkFragmentRequirements(RunContext, RequirementMapping.ChunkFragments, Chunk);
	if (!RunContext.BindLinkedEntity())
	{
		return 0;
	}

	if (!RunContext.SetCurrentChunk(ChunkIndex, Chunk)
		|| (Filter.HasChunkCondition() && !Filter.ChunkCondition(RunContext)))
	{
		return 0;
	}

	if (Filter.HasEntityFilter())
	{
		return ExecuteFilteredSubranges(RunContext, Function, RequirementMapping.EntityFragments
			, Chunk, SubchunkStart, SubchunkLength, Filter.EntityFilter);
	}

	BindEntityRequirements(RunContext, RequirementMapping.EntityFragments, Chunk, SubchunkStart, SubchunkLength);
	Function(RunContext);
	return SubchunkLength;
}

int32 FMassArchetypeData::ExecuteFilteredSubranges(FMassExecutionContext& RunContext, const FMassExecuteFunction& Function
	, const FMassFragmentIndicesMapping& EntityFragmentsMapping
	, FMassArchetypeChunk& Chunk, const int32 SubchunkStart, const int32 SubchunkLength
	, const FMassEntityFilterFunction& EntityFilter)
{
	const FMassEntityHandle* Entities = Chunk.GetEntityArray(EntityListOffsetWithinChunk) + SubchunkStart;

	// Bit array for filter results - one bit per entity, word-aligned for fast scanning.
	// TInlineAllocator<16> = 512 entities inline, avoiding heap allocation for most chunk sizes.
	FMassEntityFilterBitArray PassFlags(false, SubchunkLength);
	EntityFilter(MakeArrayView(Entities, SubchunkLength), PassFlags);

	// Scan word-by-word: zero-words skip entirely, all-ones words extend runs,
	// mixed words use CTZ to find set/clear transitions without per-bit iteration.
	const uint32* Words = PassFlags.GetData();
	const int32 NumWords = FMath::DivideAndRoundUp(SubchunkLength, static_cast<int32>(NumBitsPerDWORD));

	int32 TotalPassed = 0;
	int32 RunStart = INDEX_NONE;
	int32 GlobalBitIdx = 0;

	// Flush an active run of passing entities ending at EndBitIdx
	auto FlushRun = [this, &RunContext, &Function, &EntityFragmentsMapping, &Chunk, SubchunkStart, &TotalPassed, &RunStart](const int32 EndBitIdx)
	{
		if (RunStart != INDEX_NONE)
		{
			const int32 RunLength = EndBitIdx - RunStart;
			BindEntityRequirements(RunContext, EntityFragmentsMapping, Chunk, SubchunkStart + RunStart, RunLength);
			Function(RunContext);
			TotalPassed += RunLength;
			RunStart = INDEX_NONE;
		}
	};

	for (int32 WordIdx = 0; WordIdx < NumWords; ++WordIdx)
	{
		const int32 BitsThisWord = FMath::Min(static_cast<int32>(NumBitsPerDWORD), SubchunkLength - GlobalBitIdx);
		const uint32 LastWordMask = (BitsThisWord == static_cast<int32>(NumBitsPerDWORD)) ? ~0u : ((1u << BitsThisWord) - 1);
		const uint32 Word = Words[WordIdx] & LastWordMask;

		// Fast path: entire word is zero - all entities fail, flush any active run
		if (Word == 0)
		{
			FlushRun(GlobalBitIdx);
			GlobalBitIdx += BitsThisWord;
			continue;
		}

		// Fast path: entire word is all-ones - all entities pass, start or extend run
		if (Word == LastWordMask)
		{
			if (RunStart == INDEX_NONE)
			{
				RunStart = GlobalBitIdx;
			}
			GlobalBitIdx += BitsThisWord;
			continue;
		}

		// Mixed word: extract contiguous runs of set bits using CTZ
		uint32 Remaining = Word;
		int32 LocalBit = 0;

		while (Remaining != 0)
		{
			const int32 NextSet = FMath::CountTrailingZeros(Remaining);

			// Zero gap before this set bit - flush active run
			if (NextSet > LocalBit)
			{
				FlushRun(GlobalBitIdx + LocalBit);
			}

			if (RunStart == INDEX_NONE)
			{
				RunStart = GlobalBitIdx + NextSet;
			}

			// Count consecutive set bits starting at NextSet
			const int32 NumOnes = FMath::CountTrailingZeros(~(Remaining >> NextSet));
			LocalBit = NextSet + NumOnes;

			// Clear processed bits. Ternary guards UB: shifting uint32 by >=32 is undefined.
			Remaining = (LocalBit < static_cast<int32>(NumBitsPerDWORD)) ? (Word & (~0u << LocalBit)) : 0;
		}

		// Trailing zeros after last set bit in this word
		if (LocalBit < BitsThisWord)
		{
			FlushRun(GlobalBitIdx + LocalBit);
		}

		GlobalBitIdx += BitsThisWord;
	}

	FlushRun(SubchunkLength);

	return TotalPassed;
}

void FMassArchetypeData::ExecuteFunction(FMassExecutionContext& RunContext, const FMassExecuteFunction& Function
	, const FMassQueryRequirementIndicesMapping& RequirementMapping
	, FMassArchetypeEntityCollection::FConstEntityRangeArrayView EntityRangeContainer
	, const FMassQueryExecutionFilter& Filter)
{
	if (GetNumEntities() == 0)
	{
		return;
	}

#if WITH_MASSENTITY_DEBUG
	// A context whose type reads Processor marks this thread as executing Mass framework code for the duration,
	// wherever the task graph placed the work. What is trusted here is the flag itself: production code only sets it
	// in FProcessingContext::GetExecutionContext when dispatching pipelines, but SetExecutionType is public and any
	// caller claiming Processor gets sanctioned along with it. Ad hoc (Local) contexts stay unmarked on purpose so
	// external fragment access during a processing window remains visible to the access detector.
	const UE::Mass::FProcessingThreadScope ProcessingThreadMark(RunContext.GetEntityManagerChecked()
		, RunContext.GetExecutionType() == EMassExecutionContextType::Processor);
#endif // WITH_MASSENTITY_DEBUG

	RunContext.SetCurrentArchetype(*this);
#if WITH_MASSENTITY_DEBUG
	RunContext.DebugSetColor(DebugColor);
#endif // WITH_MASSENTITY_DEBUG

	uint32 PrevSharedFragmentValuesHash = TNumericLimits<uint32>::Max();

	for (FMassArchetypeChunkIterator ChunkIterator(EntityRangeContainer); ChunkIterator; ++ChunkIterator)
	{
		const int32 SubchunkLength = TryResolveRangeLength(*ChunkIterator, __FUNCTION__);
		if (SubchunkLength > 0)
		{
			ExecuteForSubchunk(RunContext, Function, RequirementMapping
				, ChunkIterator->ChunkIndex, ChunkIterator->SubchunkStart, SubchunkLength
				, Filter, &PrevSharedFragmentValuesHash);
		}
	}
}

void FMassArchetypeData::ExecuteFunction(FMassExecutionContext& RunContext, const FMassExecuteFunction& Function
	, const FMassQueryRequirementIndicesMapping& RequirementMapping
	, const FMassQueryExecutionFilter& Filter, UE::Mass::FExecutionLimiter* ExecutionLimiter)
{
	if (GetNumEntities() == 0)
	{
		return;
	}

#if WITH_MASSENTITY_DEBUG
	// See the entity-collection ExecuteFunction overload for why this mark is conditional on the context type.
	const UE::Mass::FProcessingThreadScope ProcessingThreadMark(RunContext.GetEntityManagerChecked()
		, RunContext.GetExecutionType() == EMassExecutionContextType::Processor);
#endif // WITH_MASSENTITY_DEBUG

	RunContext.SetCurrentArchetype(*this);
#if WITH_MASSENTITY_DEBUG
	RunContext.DebugSetColor(DebugColor);
#endif // WITH_MASSENTITY_DEBUG

	int32 ChunkIndex = 0;
	int32 EntityCountRemaining = TNumericLimits<int32>::Max();
	int32 MaxChunkIndex = Chunks.Num();

	if (ExecutionLimiter)
	{
		ChunkIndex = FMath::Max(ExecutionLimiter->ChunkIndex, 0);
		EntityCountRemaining = ExecutionLimiter->EntityCountRemaining;
		MaxChunkIndex = FMath::Min(MaxChunkIndex, ExecutionLimiter->MaxChunkIndex);
	}

	uint32 PrevSharedFragmentValuesHash = TNumericLimits<uint32>::Max();

	for (; ChunkIndex < MaxChunkIndex && EntityCountRemaining > 0; ChunkIndex++)
	{
		FMassArchetypeChunk& Chunk = Chunks[ChunkIndex];
		const int32 EntityCount = Chunk.GetNumInstances();

		if (EntityCount)
		{
			const int32 ExecutedCount = ExecuteForSubchunk(RunContext, Function, RequirementMapping
				, ChunkIndex, 0, EntityCount
				, Filter, &PrevSharedFragmentValuesHash);

			EntityCountRemaining -= ExecutedCount;
		}
	}

	if (ExecutionLimiter)
	{
		ExecutionLimiter->ChunkIndex = ChunkIndex;
		ExecutionLimiter->EntityCountRemaining = EntityCountRemaining;
	}
}

void FMassArchetypeData::ExecutionFunctionForChunk(FMassExecutionContext& RunContext, const FMassExecuteFunction& Function
	, const FMassQueryRequirementIndicesMapping& RequirementMapping
	, const FMassArchetypeEntityCollection::FArchetypeEntityRange& EntityRange
	, const FMassQueryExecutionFilter& Filter)
{
	const int32 RangeLength = TryResolveRangeLength(EntityRange, __FUNCTION__);
	if (RangeLength > 0)
	{
#if WITH_MASSENTITY_DEBUG
		// See the entity-collection ExecuteFunction overload for why this mark is conditional on the context type.
		const UE::Mass::FProcessingThreadScope ProcessingThreadMark(RunContext.GetEntityManagerChecked()
			, RunContext.GetExecutionType() == EMassExecutionContextType::Processor);
#endif // WITH_MASSENTITY_DEBUG

		// SetCurrentArchetype inside if-block preserving existing ordering
		RunContext.SetCurrentArchetype(*this);
#if WITH_MASSENTITY_DEBUG
		RunContext.DebugSetColor(DebugColor);
#endif // WITH_MASSENTITY_DEBUG

		ExecuteForSubchunk(RunContext, Function, RequirementMapping
			, EntityRange.ChunkIndex, EntityRange.SubchunkStart, RangeLength
			, Filter, nullptr);
	}
}

int32 FMassArchetypeData::CompactEntities(const double TimeAllowed)
{
	// Documented exception on FirstChunkWithSpaceHint: mutates chunk populations, EntityMap, and the hints
	// without claiming ChunkIterationDetector; caller must serialize compaction against all chunk access.
	if (!bMayHaveCompactableChunks)
	{
		DebugValidateSkippedCompaction();
		return 0;
	}

	int32 TotalEntitiesMoved = 0;
	bool bReachedTimeLimit = false;
	const double TimeAllowedEnd = FPlatformTime::Seconds() + TimeAllowed;

	TMap<uint32, TArray<FMassArchetypeChunk*>> SortedChunksBySharedValues;
	for (FMassArchetypeChunk& Chunk : Chunks)
	{
		// Skip already full chunks
		const int32 NumInstances = Chunk.GetNumInstances();
		if (NumInstances > 0 && NumInstances < NumEntitiesPerChunk)
		{
			const uint32 SharedFragmentHash = GetTypeHash(Chunk.GetSharedFragmentValues());
			TArray<FMassArchetypeChunk*>& SortedChunks = SortedChunksBySharedValues.FindOrAddByHash(SharedFragmentHash, SharedFragmentHash, TArray<FMassArchetypeChunk*>());
			SortedChunks.Add(&Chunk);
		}
	}

	for (TPair<uint32, TArray<FMassArchetypeChunk*>>& Pair : SortedChunksBySharedValues)
	{
		TArray<FMassArchetypeChunk*>& SortedChunks = Pair.Value;

		// Check if there is anything to compact at all
		if (SortedChunks.Num() <= 1)
		{
			continue;
		}

		SortedChunks.Sort([](const FMassArchetypeChunk& LHS, const FMassArchetypeChunk& RHS)
		{
			return LHS.GetNumInstances() < RHS.GetNumInstances();
		});

		int32 ChunkToFillSortedIdx = 0;
		int32 ChunkToEmptySortedIdx = SortedChunks.Num() - 1;
		while (ChunkToFillSortedIdx < ChunkToEmptySortedIdx && FPlatformTime::Seconds() < TimeAllowedEnd)
		{
			while (ChunkToFillSortedIdx < SortedChunks.Num() && SortedChunks[ChunkToFillSortedIdx]->GetNumInstances() == NumEntitiesPerChunk)
			{
				ChunkToFillSortedIdx++;
			}
			while (ChunkToEmptySortedIdx >= 0 && SortedChunks[ChunkToEmptySortedIdx]->GetNumInstances() == 0)
			{
				ChunkToEmptySortedIdx--;
			}
			if (ChunkToFillSortedIdx >= ChunkToEmptySortedIdx)
			{
				break;
			}

			FMassArchetypeChunk* ChunkToFill = SortedChunks[ChunkToFillSortedIdx];
			FMassArchetypeChunk* ChunkToEmpty = SortedChunks[ChunkToEmptySortedIdx];
			const int32 NumberOfEntitiesToMove = FMath::Min(NumEntitiesPerChunk - ChunkToFill->GetNumInstances(), ChunkToEmpty->GetNumInstances());
			const int32 FromIndex = ChunkToEmpty->GetNumInstances() - NumberOfEntitiesToMove;
			const int32 ToIndex = ChunkToFill->GetNumInstances();
			check(NumberOfEntitiesToMove > 0);

			MoveFragmentsToNewLocationInternal({ChunkToFill->GetRawMemory(), ToIndex}, {ChunkToEmpty->GetRawMemory(), FromIndex}
				, NumberOfEntitiesToMove);

			if (ChunkToEmpty->HasSparseElements())
			{
				UE_MT_SCOPED_WRITE_ACCESS(SparseElementsCacheDetector);
				UE::Mass::FChunkSparseElements& OldSparseElements = ChunkToEmpty->GetSparseElementsUnsafe();
				UE::Mass::FChunkSparseElements& NewSparseElements = ChunkToFill->GetSparseElements(NumEntitiesPerChunk);
				const bool bElementsPresentDirty = NewSparseElements.MoveElementsFrom(OldSparseElements, FromIndex, ToIndex, NumberOfEntitiesToMove);
				bSparseElementsBitSetDirty |= bElementsPresentDirty;
			}

			FMassEntityHandle* FromEntity = &ChunkToEmpty->GetEntityArrayElementRef(EntityListOffsetWithinChunk, FromIndex);
			FMassEntityHandle* ToEntity = &ChunkToFill->GetEntityArrayElementRef(EntityListOffsetWithinChunk, ToIndex);
			FMemory::Memcpy(ToEntity, FromEntity, NumberOfEntitiesToMove * sizeof(FMassEntityHandle));
			ChunkToFill->AddMultipleInstances(NumberOfEntitiesToMove);
			ChunkToEmpty->RemoveMultipleInstances(NumberOfEntitiesToMove);

			// Load-bearing when this empties the chunk: the sweep pulls down every per-hash entry that had
			// advanced past it (those entries skip non-empty chunks of other groups), which is what keeps them
			// <= Chunks.Num() once a later trailing removal drops this chunk.
			const int32 ChunkToEmptyIdx = UE_PTRDIFF_TO_INT32(ChunkToEmpty - &Chunks[0]);
			check(ChunkToEmptyIdx >= 0 && ChunkToEmptyIdx < Chunks.Num());
			// only partial chunks enter the sort and the emptied one stays above the fill index, so this never raises the flag
			InvalidateChunkSpaceHint(ChunkToEmptyIdx, ChunkToEmpty->GetSharedFragmentValues(), ChunkToEmpty->GetNumInstances() == 0
				, NumberOfEntitiesToMove);

			const int32 ChunkToFillIdx = UE_PTRDIFF_TO_INT32(ChunkToFill - &Chunks[0]);
			check(ChunkToFillIdx >= 0 && ChunkToFillIdx < Chunks.Num());
			const int32 AbsoluteIndex = ChunkToFillIdx * NumEntitiesPerChunk + ToIndex;

			for (int32 i = 0; i < NumberOfEntitiesToMove; i++, ++ToEntity)
			{
				EntityMap.FindChecked(ToEntity->Index) = AbsoluteIndex + i;
			}

			TotalEntitiesMoved += NumberOfEntitiesToMove;
		}

		// uncrossed indices mean the time ran out, possibly right after the settling move, which costs one extra pass
		const bool bGroupUnsettled = ChunkToFillSortedIdx < ChunkToEmptySortedIdx;
		bReachedTimeLimit = bReachedTimeLimit || bGroupUnsettled;
	}

	// Batch operations over whole-archetype collections rely on the archetype never ending in an empty chunk.
	const int32 NumChunksBeforeTrim = Chunks.Num();
	{
		UE_MT_SCOPED_WRITE_ACCESS(ChunkIterationDetector);
		TrimTrailingEmptyChunks();
	}

	if (TotalEntitiesMoved > 0 || Chunks.Num() != NumChunksBeforeTrim)
	{
		++EntityOrderVersion;
		++ArchetypeVersion;
	}

	bMayHaveCompactableChunks = bReachedTimeLimit;

	return TotalEntitiesMoved;
}

#if WITH_MASSENTITY_DEBUG
void FMassArchetypeData::DebugValidateSkippedCompaction() const
{
	if (!UE::Mass::Private::bValidateSkippedCompaction)
	{
		return;
	}

	ensureMsgf(DebugGetMaxPartialChunksPerGroup() < 2
		, TEXT("Entity compaction skipped an archetype holding several partially filled chunks of one shared-values group: ")
		TEXT("some path changed chunk populations without raising bMayHaveCompactableChunks"));
}

int32 FMassArchetypeData::DebugGetMaxPartialChunksPerGroup() const
{
	// keyed by hash to match the grouping of CompactEntities
	TMap<uint32, int32> PartialChunksBySharedValues;
	int32 MaxPartialChunks = 0;
	for (const FMassArchetypeChunk& Chunk : Chunks)
	{
		const int32 NumInstances = Chunk.GetNumInstances();
		if (NumInstances > 0 && NumInstances < NumEntitiesPerChunk)
		{
			const int32 NumPartial = ++PartialChunksBySharedValues.FindOrAdd(GetTypeHash(Chunk.GetSharedFragmentValues()));
			MaxPartialChunks = FMath::Max(MaxPartialChunks, NumPartial);
		}
	}
	return MaxPartialChunks;
}
#endif // WITH_MASSENTITY_DEBUG

void FMassArchetypeData::GetRequirementsFragmentMapping(TConstArrayView<FMassFragmentRequirementDescription> Requirements, FMassFragmentIndicesMapping& OutFragmentIndices) const
{
	OutFragmentIndices.Reset(Requirements.Num());
	for (const FMassFragmentRequirementDescription& Requirement : Requirements)
	{
		if (Requirement.RequiresBinding())
		{
			const int32* FragmentIndex = FragmentIndexMap.Find(Requirement.StructType);
			check(FragmentIndex != nullptr || Requirement.IsOptional());
			OutFragmentIndices.Add(FragmentIndex ? *FragmentIndex : INDEX_NONE);
		}
	}
}

// @todo make ChunkRequirements a dedicated type, so that we can ensure that the contents are sorted as expected by the for loop below
void FMassArchetypeData::GetRequirementsChunkFragmentMapping(TConstArrayView<FMassFragmentRequirementDescription> ChunkRequirements, FMassFragmentIndicesMapping& OutFragmentIndices) const
{
	int32 LastFoundFragmentIndex = -1;
	OutFragmentIndices.Reset(ChunkRequirements.Num());
	for (const FMassFragmentRequirementDescription& Requirement : ChunkRequirements)
	{
		if (Requirement.RequiresBinding())
		{
			int32 FragmentIndex = INDEX_NONE;
			for (int32 i = LastFoundFragmentIndex + 1; i < ChunkFragmentsTemplate.Num(); ++i)
			{
				if (ChunkFragmentsTemplate[i].GetScriptStruct()->IsChildOf(Requirement.StructType))
				{
					FragmentIndex = i;
					break;
				}
			}

			check(FragmentIndex != INDEX_NONE || Requirement.IsOptional());
			OutFragmentIndices.Add(FragmentIndex);
			LastFoundFragmentIndex = FragmentIndex;
		}
	}
}

void FMassArchetypeData::GetRequirementsConstSharedFragmentMapping(TConstArrayView<FMassFragmentRequirementDescription> Requirements, FMassFragmentIndicesMapping& OutFragmentIndices) const
{
	if (Chunks.Num() == 0)
	{
		return;
	}
	// All shared fragment values for this archetype should have deterministic indices, so anyone will work to calculate them
	const FMassArchetypeSharedFragmentValues& SharedFragmentValues = Chunks[0].GetSharedFragmentValues();

	OutFragmentIndices.Reset(Requirements.Num());
	for (const FMassFragmentRequirementDescription& Requirement : Requirements)
	{
		if (Requirement.RequiresBinding())
		{
			const int32 FragmentIndex = SharedFragmentValues.GetConstSharedFragments().IndexOfByPredicate(FStructTypeEqualOperator(Requirement.StructType));
			check(FragmentIndex != INDEX_NONE || Requirement.IsOptional());
			OutFragmentIndices.Add(FragmentIndex);
		}
	}
}

void FMassArchetypeData::GetRequirementsSharedFragmentMapping(TConstArrayView<FMassFragmentRequirementDescription> Requirements, FMassFragmentIndicesMapping& OutFragmentIndices) const
{
	if (Chunks.Num() == 0)
	{
		return;
	}

	// All shared fragment values for this archetype should have deterministic indices, so anyone will work to calculate them
	const FMassArchetypeSharedFragmentValues& SharedFragmentValues = Chunks[0].GetSharedFragmentValues();

	OutFragmentIndices.Reset(Requirements.Num());
	for (const FMassFragmentRequirementDescription& Requirement : Requirements)
	{
		if (Requirement.RequiresBinding())
		{
			const int32 FragmentIndex = SharedFragmentValues.GetSharedFragments().IndexOfByPredicate(FStructTypeEqualOperator(Requirement.StructType));
			check(FragmentIndex != INDEX_NONE || Requirement.IsOptional());
			OutFragmentIndices.Add(FragmentIndex);
		}
	}
}

void FMassArchetypeData::BindEntityRequirements(FMassExecutionContext& RunContext, const FMassFragmentIndicesMapping& EntityFragmentsMapping, FMassArchetypeChunk& Chunk, const int32 SubchunkStart, const int32 SubchunkLength)
{
#if WITH_MASSENTITY_DEBUG
	// Structural tripwire, active only while the detector is on: every path that binds fragment views for a
	// processor-driven context currently enters through the marked archetype execution functions, so a firing
	// here means a new direct caller of fragment binding appeared without marking its thread - which would
	// surface as false positives in external fragment-access detection.
	ensureMsgf(UE::Mass::Debug::GDetectExternalFragmentAccessMode <= 0
		|| RunContext.GetExecutionType() != EMassExecutionContextType::Processor
		|| UE::Mass::Debug::IsCurrentThreadInsideMassProcessing(RunContext.GetEntityManagerChecked())
		, TEXT("Processor-driven execution reached fragment binding on a thread not marked as executing Mass framework code"));
#endif // WITH_MASSENTITY_DEBUG

	// auto-correcting number of entities to process in case SubchunkStart +  SubchunkLength > Chunk.GetNumInstances()
	const int32 NumEntities = SubchunkLength >= 0 ? FMath::Min(SubchunkLength, Chunk.GetNumInstances() - SubchunkStart) : Chunk.GetNumInstances();
	check(SubchunkStart >= 0 && SubchunkStart < Chunk.GetNumInstances());

	if (EntityFragmentsMapping.Num() > 0)
	{
		check(RunContext.GetMutableRequirements().Num() == EntityFragmentsMapping.Num());

		for (int i = 0; i < EntityFragmentsMapping.Num(); ++i)
		{
			FMassExecutionContext::FFragmentView& Requirement = RunContext.FragmentViews[i];
			const int32 FragmentIndex = EntityFragmentsMapping[i];

			check(FragmentIndex != INDEX_NONE || Requirement.Requirement.IsOptional());
			if (FragmentIndex != INDEX_NONE)
			{
#if WITH_MASSENTITY_DEBUG
				// The intent comes from the declared requirement, not from accessor mutability - a report from an
				// ad hoc view binding should triage by what the caller declared it would do with the data.
				DebugCheckExternalAccessGated(Requirement.Requirement.AccessMode == EMassFragmentAccess::ReadOnly
					? UE::Mass::Debug::EFragmentAccessIntent::Read : UE::Mass::Debug::EFragmentAccessIntent::Write, FragmentIndex);
#endif // WITH_MASSENTITY_DEBUG
				Requirement.FragmentView = TArrayView<FMassFragment>(
					(FMassFragment*)FragmentConfigs[FragmentIndex].GetFragmentData(Chunk.GetRawMemory(), SubchunkStart), NumEntities);
			}
			else
			{
				// @todo this might not be needed
				Requirement.FragmentView = TArrayView<FMassFragment>();
			}
		}
	}
	else
	{
		// Map in the required data arrays from the current chunk to the array views
		for (FMassExecutionContext::FFragmentView& Requirement : RunContext.GetMutableRequirements())
		{
			const int32* FragmentIndex = FragmentIndexMap.Find(Requirement.Requirement.StructType);
			check(FragmentIndex != nullptr || Requirement.Requirement.IsOptional());
			if (FragmentIndex)
			{
#if WITH_MASSENTITY_DEBUG
				// See the mapped branch above - intent comes from the declared requirement.
				DebugCheckExternalAccessGated(Requirement.Requirement.AccessMode == EMassFragmentAccess::ReadOnly
					? UE::Mass::Debug::EFragmentAccessIntent::Read : UE::Mass::Debug::EFragmentAccessIntent::Write, *FragmentIndex);
#endif // WITH_MASSENTITY_DEBUG
				Requirement.FragmentView = TArrayView<FMassFragment>(
					(FMassFragment*)FragmentConfigs[*FragmentIndex].GetFragmentData(Chunk.GetRawMemory(), SubchunkStart), NumEntities);
			}
			else
			{
				Requirement.FragmentView = TArrayView<FMassFragment>();
			}
		}
	}

	RunContext.EntityListView = TArrayView<FMassEntityHandle>(&Chunk.GetEntityArrayElementRef(EntityListOffsetWithinChunk, SubchunkStart), NumEntities);
}

void FMassArchetypeData::BindChunkFragmentRequirements(FMassExecutionContext& RunContext, const FMassFragmentIndicesMapping& ChunkFragmentsMapping, FMassArchetypeChunk& Chunk)
{
	if (ChunkFragmentsMapping.Num() > 0)
	{
		check(RunContext.GetMutableChunkRequirements().Num() == ChunkFragmentsMapping.Num());

		for (int i = 0; i < ChunkFragmentsMapping.Num(); ++i)
		{
			FMassExecutionContext::FChunkFragmentView& ChunkRequirement = RunContext.ChunkFragmentViews[i];
			const int32 ChunkFragmentIndex = ChunkFragmentsMapping[i];

			check(ChunkFragmentIndex != INDEX_NONE || ChunkRequirement.Requirement.IsOptional());
			ChunkRequirement.FragmentView = ChunkFragmentIndex != INDEX_NONE ? Chunk.GetMutableChunkFragmentViewChecked(ChunkFragmentIndex) : FStructView();
		}
	}
	else
	{
		for (FMassExecutionContext::FChunkFragmentView& ChunkRequirement : RunContext.GetMutableChunkRequirements())
		{
			FInstancedStruct* ChunkFragmentInstance = Chunk.FindMutableChunkFragment(ChunkRequirement.Requirement.StructType);
			check(ChunkFragmentInstance != nullptr || ChunkRequirement.Requirement.IsOptional());
			ChunkRequirement.FragmentView = ChunkFragmentInstance ? FStructView(*ChunkFragmentInstance) : FStructView();
		}
	}
}

void FMassArchetypeData::BindConstSharedFragmentRequirements(FMassExecutionContext& RunContext, const FMassArchetypeSharedFragmentValues& SharedFragmentValues, const FMassFragmentIndicesMapping& FragmentsMapping)
{
	if (FragmentsMapping.Num() > 0)
	{
		check(RunContext.GetMutableConstSharedRequirements().Num() == FragmentsMapping.Num());

		for (int i = 0; i < FragmentsMapping.Num(); ++i)
		{
			FMassExecutionContext::FConstSharedFragmentView& Requirement = RunContext.ConstSharedFragmentViews[i];
			const int32 FragmentIndex = FragmentsMapping[i];

			check(FragmentIndex != INDEX_NONE || Requirement.Requirement.IsOptional());
			Requirement.FragmentView = FragmentIndex != INDEX_NONE ? FConstStructView(SharedFragmentValues.GetConstSharedFragments()[FragmentIndex]) : FConstStructView();
		}
	}
	else
	{
		for (FMassExecutionContext::FConstSharedFragmentView& Requirement : RunContext.GetMutableConstSharedRequirements())
		{
			const FConstSharedStruct* SharedFragment = SharedFragmentValues.GetConstSharedFragments().FindByPredicate(FStructTypeEqualOperator(Requirement.Requirement.StructType) );
			check(SharedFragment != nullptr || Requirement.Requirement.IsOptional());
			Requirement.FragmentView = SharedFragment ? FConstStructView(*SharedFragment) : FConstStructView();
		}
	}
}

void FMassArchetypeData::BindSharedFragmentRequirements(FMassExecutionContext& RunContext, FMassArchetypeSharedFragmentValues& SharedFragmentValues, const FMassFragmentIndicesMapping& FragmentsMapping)
{
	if (FragmentsMapping.Num() > 0)
	{
		check(RunContext.GetMutableSharedRequirements().Num() == FragmentsMapping.Num());

		for (int i = 0; i < FragmentsMapping.Num(); ++i)
		{
			FMassExecutionContext::FSharedFragmentView& Requirement = RunContext.SharedFragmentViews[i];
			const int32 FragmentIndex = FragmentsMapping[i];

			check(FragmentIndex != INDEX_NONE || Requirement.Requirement.IsOptional());
			Requirement.FragmentView = FragmentIndex != INDEX_NONE ? SharedFragmentValues.GetMutableSharedFragmentView(FragmentIndex) : FStructView();
		}
	}
	else
	{
		for (FMassExecutionContext::FSharedFragmentView& Requirement : RunContext.GetMutableSharedRequirements())
		{
			Requirement.FragmentView = SharedFragmentValues.FindMutableSharedFragmentView(Requirement.Requirement.StructType);
			check(Requirement.FragmentView.IsValid() || Requirement.Requirement.IsOptional());
		}
	}
}

int32 FMassArchetypeData::GetNonEmptyChunkCount() const
{
	int32 NumAllocatedChunks = 0;
	for (const FMassArchetypeChunk& Chunk : Chunks)
	{
		if (Chunk.GetRawMemory() != nullptr)
		{
			++NumAllocatedChunks;
		}
	}
	return NumAllocatedChunks;
}

SIZE_T FMassArchetypeData::GetAllocatedSize() const
{
	int32 NonEmptyChunkCount = 0;
	SIZE_T SparseElementsBookkeepingSize = 0;
	CountChunkAllocations(NonEmptyChunkCount, SparseElementsBookkeepingSize);

	return CalculateAllocatedSize(NonEmptyChunkCount, SparseElementsBookkeepingSize);
}

void FMassArchetypeData::CountChunkAllocations(int32& OutNonEmptyChunkCount, SIZE_T& OutSparseElementsBookkeepingSize) const
{
	OutNonEmptyChunkCount = 0;
	OutSparseElementsBookkeepingSize = 0;
	for (const FMassArchetypeChunk& Chunk : Chunks)
	{
		OutNonEmptyChunkCount += Chunk.GetRawMemory() != nullptr ? 1 : 0;
		OutSparseElementsBookkeepingSize += Chunk.GetAllocatedSize();
	}
}

SIZE_T FMassArchetypeData::CalculateAllocatedSize(const int32 NonEmptyChunkCount, const SIZE_T SparseElementsBookkeepingSize) const
{
	return sizeof(FMassArchetypeData)
		+ ChunkFragmentsTemplate.GetAllocatedSize()
		+ FragmentConfigs.GetAllocatedSize()
		+ Chunks.GetAllocatedSize()
		+ (NonEmptyChunkCount * GetChunkAllocSize())
		+ SparseElementsBookkeepingSize
		+ EntityMap.GetAllocatedSize()
		+ FragmentIndexMap.GetAllocatedSize()
		+ FirstChunkWithSpaceHintByHash.GetAllocatedSize();
}

SIZE_T FMassArchetypeData::GetSparseElementsBookkeepingAllocatedSize() const
{
	SIZE_T TotalSize = 0;
	for (const FMassArchetypeChunk& Chunk : Chunks)
	{
		TotalSize += Chunk.GetSparseElementsUnsafe().GetAllocatedSize();
	}
	return TotalSize;
}

SIZE_T FMassArchetypeData::GetDrainedSlackSize() const
{
	return Chunks.GetAllocatedSize()
		+ EntityMap.GetAllocatedSize()
		+ FirstChunkWithSpaceHintByHash.GetAllocatedSize();
}

void FMassArchetypeData::ReclaimDrainedSlack()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FMassArchetypeData::ReclaimDrainedSlack);

	UE_MT_SCOPED_WRITE_ACCESS(ChunkIterationDetector);
	// Evaluated in every build, so a missed refill hook costs a reclaim rather than live chunks
	if (ensureMsgf(EntityMap.Num() == 0, TEXT("Reclaiming the slack of an archetype that still holds %d entities"), EntityMap.Num()))
	{
		Chunks.Empty();
		EntityMap.Empty();
		// The hint map has no reuse value at zero chunks, and emptying it keeps every hint within Chunks.Num()
		FirstChunkWithSpaceHintByHash.Empty();
		FirstChunkWithSpaceHint = 0;
		++ReclaimCount;
	}
}

void FMassArchetypeData::ReserveForRefill()
{
	// Small archetypes regrow in a few cheap steps, so only large peaks are worth reserving up front
	if (PeakEntityCount > NumEntitiesPerChunk)
	{
		RestoreDrainedSlack();
	}
}

void FMassArchetypeData::RestoreDrainedSlack()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FMassArchetypeData::RestoreDrainedSlack);
	UE_MT_SCOPED_WRITE_ACCESS(ChunkIterationDetector);

	EntityMap.Reserve(PeakEntityCount);
	Chunks.Reserve(PeakChunkCount);
}

void FMassArchetypeData::DiscardDrainedSlack()
{
	ReclaimDrainedSlack();
	if (EntityMap.Num() == 0)
	{
		PeakEntityCount = 0;
		PeakChunkCount = 0;
	}
}

void FMassArchetypeData::ExportEntityHandles(const TConstArrayView<FMassArchetypeEntityCollection::FArchetypeEntityRange> Ranges, TArray<FMassEntityHandle>& InOutHandles) const
{
	// resolve every range once up front so the reservation is exact and the append loop does no revalidation
	TArray<int32, TInlineAllocator<32>> RangeLengths;
	RangeLengths.Reserve(Ranges.Num());
	int32 TotalEntities = 0;
	for (const FMassArchetypeEntityCollection::FArchetypeEntityRange& Range : Ranges)
	{
		const int32 RangeLength = TryResolveRangeLength(Range, __FUNCTION__);
		RangeLengths.Add(RangeLength);
		TotalEntities += FMath::Max(0, RangeLength);
	}
	InOutHandles.Reserve(InOutHandles.Num() + TotalEntities);

	for (int32 RangeIndex = 0; RangeIndex < Ranges.Num(); ++RangeIndex)
	{
		const int32 RangeLength = RangeLengths[RangeIndex];
		if (RangeLength <= 0)
		{
			continue;
		}
		const FMassArchetypeEntityCollection::FArchetypeEntityRange& Range = Ranges[RangeIndex];
		InOutHandles.Append(Chunks[Range.ChunkIndex].GetEntityArray(EntityListOffsetWithinChunk) + Range.SubchunkStart, RangeLength);
	}
}

void FMassArchetypeData::ExportEntityHandles(TArray<FMassEntityHandle>& InOutHandles) const
{
	for (const FMassArchetypeChunk& Chunk : Chunks)
	{
		InOutHandles.Append(Chunk.GetEntityArray(EntityListOffsetWithinChunk), Chunk.GetNumInstances());
	}
}

void FMassArchetypeData::ListEntitiesForEachChunk(TFunctionRef<void(TConstArrayView<FMassEntityHandle>)> Function) const
{
	for (const FMassArchetypeChunk& Chunk : Chunks)
	{
		if (int32 ChuckInstanceCount = Chunk.GetNumInstances(); ChuckInstanceCount > 0)
		{
			Function(TConstArrayView<FMassEntityHandle>(Chunk.GetEntityArray(EntityListOffsetWithinChunk), ChuckInstanceCount));
		}
	}
}

FString FMassArchetypeData::DebugGetDescription() const
{
#if WITH_MASSENTITY_DEBUG
	FStringOutputDevice OutDescription;

	if (!DebugNames.IsEmpty())
	{
		OutDescription += TEXT("Name: ");
		OutDescription += GetCombinedDebugNamesAsString();
		OutDescription += TEXT("\n");
	}
	OutDescription += TEXT("\nElements: ");
	CompositionBitSet.DebugGetStringDesc(OutDescription);

	return static_cast<FString>(OutDescription);
#else
	return {};
#endif
}

#if WITH_MASSENTITY_DEBUG
void FMassArchetypeData::DebugGetEntityMemoryNumbers(SIZE_T& OutActiveChunksMemorySize, SIZE_T& OutActiveEntitiesMemorySize) const
{
	OutActiveChunksMemorySize = GetChunkAllocSize() * GetNonEmptyChunkCount();
	OutActiveEntitiesMemorySize = TotalBytesPerEntity * EntityMap.Num();
}

FString FMassArchetypeData::GetCombinedDebugNamesAsString() const
{
	TStringBuilder<256> StringBuilder;
	for (int i = 0; i < DebugNames.Num(); i++)
	{
		if (i > 0)
		{
			StringBuilder.Append(TEXT(", "));
		}
		StringBuilder.Append(DebugNames[i].ToString());
	}
	return StringBuilder.ToString();
}

void FMassArchetypeData::DebugPrintArchetype(FOutputDevice& Ar)
{
	Ar.Logf(ELogVerbosity::Log, TEXT("Name: %s"), *GetCombinedDebugNamesAsString());

	FStringOutputDevice ElementsDescription;
	CompositionBitSet.DebugGetStringDesc(ElementsDescription);
	Ar.Logf(ELogVerbosity::Log, TEXT("Elements: %s"), *ElementsDescription);
	Ar.Logf(ELogVerbosity::Log, TEXT("\tChunks: %d x %llu KB = %llu KB total"), Chunks.Num(), GetChunkAllocSize() / 1024, (GetChunkAllocSize()*Chunks.Num()) / 1024);

	int ChunkWithFragmentsCount = 0;
	for (FMassArchetypeChunk& Chunk : Chunks)
	{
		ChunkWithFragmentsCount += Chunk.DebugGetChunkFragmentCount() > 0 ? 1 : 0;
	}
	if (ChunkWithFragmentsCount)
	{
		Ar.Logf(ELogVerbosity::Log, TEXT("\tChunks with fragments: %d"), ChunkWithFragmentsCount);
	}

	const int32 CurrentEntityCapacity = Chunks.Num() * NumEntitiesPerChunk;
	Ar.Logf(ELogVerbosity::Log, TEXT("\tEntity Count    : %d"), EntityMap.Num());
	Ar.Logf(ELogVerbosity::Log, TEXT("\tEntity Capacity : %d"), CurrentEntityCapacity);
	Ar.Logf(ELogVerbosity::Log, TEXT("\tReclaims        : %d"), ReclaimCount);
	const float ArchetypeOccupancy = CurrentEntityCapacity > 0
		? (static_cast<float>(EntityMap.Num()) * 100.0f) / static_cast<float>(CurrentEntityCapacity)
		: 0.f;
	if (Chunks.Num() > 1)
	{
		// count non-last chunks to see how occupied they are
		int32 EntitiesPerChunkMin = NumEntitiesPerChunk;
		int32 EntitiesPerChunkMax = 0;
		for (int32 ChunkIndex = 0; ChunkIndex < Chunks.Num() - 1; ++ChunkIndex)
		{
			const int32 Population = Chunks[ChunkIndex].GetNumInstances();
			EntitiesPerChunkMin = FMath::Min(Population, EntitiesPerChunkMin);
			EntitiesPerChunkMax = FMath::Max(Population, EntitiesPerChunkMax);
		}
		// The min/max are one chunk's fill, so they scale by NumEntitiesPerChunk, not by the archetype's capacity.
		const float PerChunkScaler = 100.0f / static_cast<float>(NumEntitiesPerChunk);
		Ar.Logf(ELogVerbosity::Log, TEXT("\tEntity Occupancy: %.1f%% (min: %.1f%%, max: %.1f%% per chunk, last excluded)")
			, ArchetypeOccupancy
			, PerChunkScaler * static_cast<float>(EntitiesPerChunkMin)
			, PerChunkScaler * static_cast<float>(EntitiesPerChunkMax));
	}
	else
	{
		Ar.Logf(ELogVerbosity::Log, TEXT("\tEntity Occupancy: %.1f%%"), ArchetypeOccupancy);
	}
	// Keyed by GetTypeHash, which is the whole of IsEquivalent, so a collision merges the chunks and not just two rows.
	// Empty chunks are counted apart: only Recycle() rewrites a chunk's values, so an empty chunk still names the
	// group that last held it while belonging to whichever claims it next.
	{
		struct FValuesGroupTally
		{
			int32 ChunkCount = 0;
			int32 EntityCount = 0;
		};
		TMap<uint32, FValuesGroupTally> TallyByValuesHash;
		int32 EmptyChunkCount = 0;
		int32 SingleEntityChunkCount = 0;
		for (const FMassArchetypeChunk& Chunk : Chunks)
		{
			const int32 ChunkInstances = Chunk.GetNumInstances();
			if (ChunkInstances == 0)
			{
				++EmptyChunkCount;
				continue;
			}
			if (ChunkInstances == 1)
			{
				++SingleEntityChunkCount;
			}
			FValuesGroupTally& Tally = TallyByValuesHash.FindOrAdd(GetTypeHash(Chunk.GetSharedFragmentValues()));
			++Tally.ChunkCount;
			Tally.EntityCount += ChunkInstances;
		}
		TallyByValuesHash.ValueSort([](const FValuesGroupTally& A, const FValuesGroupTally& B)
			{
				return A.ChunkCount > B.ChunkCount;
			});

		if (SingleEntityChunkCount > 0)
		{
			Ar.Logf(ELogVerbosity::Log, TEXT("\tValues Groups   : %d (%d empty chunk(s) claimable by any group, %d single-entity chunk(s))")
				, TallyByValuesHash.Num(), EmptyChunkCount, SingleEntityChunkCount);
		}
		else
		{
			Ar.Logf(ELogVerbosity::Log, TEXT("\tValues Groups   : %d (%d empty chunk(s) claimable by any group)")
				, TallyByValuesHash.Num(), EmptyChunkCount);
		}
		for (const TPair<uint32, FValuesGroupTally>& Group : TallyByValuesHash)
		{
			const int64 GroupCapacity = static_cast<int64>(Group.Value.ChunkCount) * static_cast<int64>(NumEntitiesPerChunk);
			const float GroupOccupancy = GroupCapacity > 0
				? static_cast<float>((static_cast<double>(Group.Value.EntityCount) * 100.0) / static_cast<double>(GroupCapacity))
				: 0.0f;
			Ar.Logf(ELogVerbosity::Log, TEXT("\t\tGroup 0x%08X: %d chunks, %d entities (%.1f%% occupancy)")
				, Group.Key, Group.Value.ChunkCount, Group.Value.EntityCount, GroupOccupancy);
		}
	}

	Ar.Logf(ELogVerbosity::Log, TEXT("\tBytes / Entity  : %u"), TotalBytesPerEntity);
	Ar.Logf(ELogVerbosity::Log, TEXT("\tEntities / Chunk: %d"), NumEntitiesPerChunk);

	Ar.Logf(ELogVerbosity::Log, TEXT("\tOffset 0x%04X: Entity[] (%llu bytes each)"), EntityListOffsetWithinChunk, sizeof(FMassEntityHandle));
	int32 NextExpectedOffset = EntityListOffsetWithinChunk + sizeof(FMassEntityHandle) * NumEntitiesPerChunk;
	int32 TotalPaddingBytes = 0;
	int32 TotalBytesOfValidData = sizeof(FMassEntityHandle) * NumEntitiesPerChunk;
	for (const FMassArchetypeFragmentConfig& FragmentConfig : FragmentConfigs)
	{
		const int32 PaddingBeforeFragment = FragmentConfig.GetArrayOffsetWithinChunk() - NextExpectedOffset;
		if (PaddingBeforeFragment > 0)
		{
			Ar.Logf(ELogVerbosity::Log, TEXT("\tOffset 0x%04X: <Padding> (%d bytes)"), NextExpectedOffset, PaddingBeforeFragment);
			TotalPaddingBytes += PaddingBeforeFragment;
		}
		TotalBytesOfValidData += FragmentConfig.GetStructSize() * NumEntitiesPerChunk;
		Ar.Logf(ELogVerbosity::Log, TEXT("\tOffset 0x%04X: %s[] (%d bytes each)"), FragmentConfig.GetArrayOffsetWithinChunk(), *FragmentConfig.GetFragmentType()->GetName(), FragmentConfig.GetStructSize());
		NextExpectedOffset = FragmentConfig.GetArrayOffsetWithinChunk() + FragmentConfig.GetStructSize() * NumEntitiesPerChunk;
	}

	const SIZE_T UnusablePaddingOffset = TotalBytesPerEntity * NumEntitiesPerChunk;
	const SIZE_T UnusablePaddingAmount = GetChunkAllocSize() - UnusablePaddingOffset;
	if (UnusablePaddingAmount > 0)
	{
		Ar.Logf(ELogVerbosity::Log, TEXT("\tOffset 0x%04llX: WastePadding[] (%llu bytes total)"), UnusablePaddingOffset, UnusablePaddingAmount);
	}

	if (TotalPaddingBytes > 0)
	{
		Ar.Logf(ELogVerbosity::Log, TEXT("\tTotal alignment padding between fragments: %d bytes"), TotalPaddingBytes);
	}
}

void FMassArchetypeData::DebugPrintEntity(FMassEntityHandle Entity, FOutputDevice& Ar, const TCHAR* InPrefix) const
{
	// Debugger-driven read: sanctioned at any time, the caller accepts potentially torn values mid-processing.
	const UE::Mass::Debug::FScopedSanctionedFragmentAccess SanctionedAccess;

	for (const FMassArchetypeFragmentConfig& FragmentConfig : FragmentConfigs)
	{
		const void* Data = GetFragmentDataForEntityChecked(FragmentConfig.GetFragmentType(), Entity);

		FString FragmentName = FragmentConfig.GetFragmentType()->GetName();
		FragmentName.RemoveFromStart(InPrefix);

		FString ValueStr;
		FragmentConfig.GetFragmentType()->ExportText(ValueStr, Data, /*Default*/nullptr, /*OwnerObject*/nullptr, EPropertyPortFlags::PPF_IncludeTransient, /*ExportRootScope*/nullptr);

		Ar.Logf(TEXT("%s: %s"), *FragmentName, *ValueStr);
	}
}

const FMassArchetypeChunk& FMassArchetypeData::DebugGetChunk(const int32 Index) const
{
	static FMassArchetypeChunk DummyChunk(0, {}, {});
	if (!Chunks.IsValidIndex(Index))
	{
		// The dummy owns no fragment memory, so nothing got acquired - no detector involvement.
		return DummyChunk;
	}

	// The returned chunk exposes GetRawMemory(), i.e. this call acquires the whole chunk's fragment memory.
	if (UNLIKELY(UE::Mass::Debug::GDetectExternalFragmentAccessMode > 0))
	{
		DebugCheckExternalAccess(UE::Mass::Debug::EFragmentAccessIntent::Read, /*FragmentType=*/nullptr);
	}
	return Chunks[Index];
}

void FMassArchetypeData::DebugCheckExternalAccess(const UE::Mass::Debug::EFragmentAccessIntent Intent, const UScriptStruct* FragmentType) const
{
	using namespace UE::Mass;

	const int32 Mode = Debug::GDetectExternalFragmentAccessMode;
	if (LIKELY(Mode <= 0))
	{
		return;
	}
	// Cheap global early-out: with no processing scope or command flush open anywhere, no manager can be mid-window.
	if (Debug::HasAnyOpenProcessingScope() == false)
	{
		return;
	}
	// Thread-local early-outs first: framework-marked worker threads are the common case with the detector on.
	// The identity pointer is only compared, never dereferenced.
	if (DebugOwnerManagerPtr == nullptr
		|| FProcessingThreadScope::IsCurrentThreadInside(DebugOwnerManagerPtr)
		|| Debug::IsCurrentThreadSanctionedForFragmentAccess())
	{
		return;
	}

	// The window state is read through the co-owned block, never through the manager: this thread must not risk
	// becoming the manager's last owner and running its destructor mid-accessor. A destroyed manager left the
	// block with no window open, so orphaned archetypes read as "nothing to check".
	const FProcessingWindowState* WindowState = DebugOwnerWindowState.Get();
	if (WindowState == nullptr)
	{
		return;
	}
	// The window kind observed here rides along to the report, which must not re-evaluate it - the window can
	// legitimately close in between, and a report claiming a closed window helps nobody.
	const TCHAR* WindowString = WindowState->ProcessingScopeCount.load(std::memory_order_relaxed) > 0
		? TEXT("processing")
		: (WindowState->bCommandBufferFlushingInProgress.load(std::memory_order_relaxed) ? TEXT("command-flush") : nullptr);
	if (WindowString == nullptr)
	{
		return;
	}

	Private::ReportExternalFragmentAccess(*this, Intent, FragmentType, Mode, WindowString);
}

void FMassArchetypeData::DebugCountSparseElementAdds(const UE::Mass::FChunkSparseElements::FPresenceChange Change)
{
	if (Change.NumEntities > 0)
	{
		FDebugSparseElementChurn& Churn = UE::Mass::Private::FindOrAddSparseElementChurn(DebugSparseElementChurn, Change.DebugTypeIndex);
		if (UE::Mass::Private::GSparseElementCreationScopeCount > 0)
		{
			Churn.NumCreationAdds += Change.NumEntities;
		}
		else
		{
			Churn.NumAdds += Change.NumEntities;
		}
	}
}

void FMassArchetypeData::DebugCountSparseElementRemoves(const UE::Mass::FChunkSparseElements::FPresenceChange Change)
{
	if (Change.NumEntities > 0)
	{
		UE::Mass::Private::FindOrAddSparseElementChurn(DebugSparseElementChurn, Change.DebugTypeIndex).NumRemoves += Change.NumEntities;
	}
}

void FMassArchetypeData::DebugCountOutgoingMoves(const uint32 TargetArchetypeDataVersion, const int32 NumEntities)
{
	if (DebugOutgoingMoves.IsValidIndex(DebugLastOutgoingMovesIndex) == false
		|| DebugOutgoingMoves[DebugLastOutgoingMovesIndex].TargetArchetypeDataVersion != TargetArchetypeDataVersion)
	{
		DebugLastOutgoingMovesIndex = DebugOutgoingMoves.IndexOfByPredicate([TargetArchetypeDataVersion](const FDebugOutgoingMoves& Moves)
			{
				return Moves.TargetArchetypeDataVersion == TargetArchetypeDataVersion;
			});
		if (DebugLastOutgoingMovesIndex == INDEX_NONE)
		{
			DebugLastOutgoingMovesIndex = DebugOutgoingMoves.Add({ TargetArchetypeDataVersion, 0 });
		}
	}
	DebugOutgoingMoves[DebugLastOutgoingMovesIndex].NumEntities += NumEntities;
}

void FMassArchetypeData::DebugResetElementStats()
{
	DebugSparseElementChurn.Reset();
	DebugOutgoingMoves.Reset();
	DebugLastOutgoingMovesIndex = INDEX_NONE;
	DebugElementStatsStartFrame = GFrameCounter;
}
#endif // WITH_MASSENTITY_DEBUG

void FMassArchetypeData::SetDebugColor(const FColor InDebugColor)
{
#if WITH_MASSENTITY_DEBUG
	if (InDebugColor == FColor{0})
	{
		// pick a color based on the composition
		const uint32 CompositionHash = GetTypeHash(CompositionBitSet);
		const uint8* Bytes = reinterpret_cast<const uint8*>(&CompositionHash);

		const FLinearColor AdjustedColor = FLinearColor::MakeFromHSV8(
			static_cast<uint8>((Bytes[0] >> 1) + (Bytes[1] >> 1)),
			static_cast<uint8>((Bytes[2] >> 1) + 128),
			static_cast<uint8>((Bytes[3] >> 1) + 128)
		);
		DebugColor = AdjustedColor.ToFColorSRGB();
	}
	else
	{
		DebugColor = InDebugColor;
	}
#endif // WITH_MASSENTITY_DEBUG
}

void FMassArchetypeData::REMOVEME_GetArrayViewForFragmentInChunk(int32 ChunkIndex, const UScriptStruct* FragmentType, void*& OutChunkBase, int32& OutNumEntities)
{
#if WITH_MASSENTITY_DEBUG
	DebugCheckExternalAccess(UE::Mass::Debug::EFragmentAccessIntent::Write, FragmentType);
#endif // WITH_MASSENTITY_DEBUG

	const FMassArchetypeChunk& Chunk = Chunks[ChunkIndex];
	const int32 FragmentIndex = FragmentIndexMap.FindChecked(FragmentType);

	OutChunkBase = FragmentConfigs[FragmentIndex].GetFragmentData(Chunk.GetRawMemory(), 0);
	OutNumEntities = Chunk.GetNumInstances();
}

//-----------------------------------------------------------------------------
// FMassArchetypeData batched api
//-----------------------------------------------------------------------------
void FMassArchetypeData::BatchAddEntities(TConstArrayView<FMassEntityHandle> Entities, const FMassArchetypeSharedFragmentValues& SharedFragmentValues, TArray<FMassArchetypeEntityCollection::FArchetypeEntityRange>& OutNewRanges)
{
	SCOPE_CYCLE_COUNTER(STAT_Mass_ArchetypeBatchAdd);

	checkfSlow(SharedFragmentValues.DoesMatchComposition(CompositionBitSet)
		, TEXT("%hs parameter SharedFragmentValues doesn't match archetype's composition"), __FUNCTION__);

	++ArchetypeVersion;

	FMassArchetypeEntityCollection::FArchetypeEntityRange ResultSubchunk;
	// Chunks below the hint are full for every shared-values group; the batch paths skip the per-hash refinement.
	{
		// The seed's ensure-repair path can write the hint, so it needs the detector claimed. Scoped: the
		// per-range placement calls below claim it themselves, and the detector does not nest.
		UE_MT_SCOPED_WRITE_ACCESS(ChunkIterationDetector);
		ResultSubchunk.ChunkIndex = GetCheckedFirstChunkWithSpaceHint();
	}
	int32 NumberMoved = 0;
	EntityMap.Reserve(EntityMap.Num() + Entities.Num());
	do
	{
		ResultSubchunk = PrepareNextEntitiesSpanInternal(MakeArrayView(Entities.GetData() + NumberMoved, Entities.Num() - NumberMoved), SharedFragmentValues, ResultSubchunk.ChunkIndex);
		check(Chunks.IsValidIndex(ResultSubchunk.ChunkIndex) && Chunks[ResultSubchunk.ChunkIndex].IsValidSubChunk(ResultSubchunk.SubchunkStart, ResultSubchunk.Length));

		for (const FMassArchetypeFragmentConfig& FragmentConfig : FragmentConfigs)
		{
			void* FragmentPtr = FragmentConfig.GetFragmentData(Chunks[ResultSubchunk.ChunkIndex].GetRawMemory(), ResultSubchunk.SubchunkStart);
			FragmentConfig.GetFragmentType()->InitializeStruct(FragmentPtr, ResultSubchunk.Length);
		}

		NumberMoved += ResultSubchunk.Length;

		OutNewRanges.Add(ResultSubchunk);

	} while (NumberMoved < Entities.Num());
}

void FMassArchetypeData::BatchMoveEntitiesToAnotherArchetype(const FMassArchetypeEntityCollection& EntityCollection
	, FMassArchetypeData& NewArchetype, TArray<FMassEntityHandle>& OutEntitiesBeingMoved
	, TArray<FMassArchetypeEntityCollection::FArchetypeEntityRange>* OutNewRanges, const FMassArchetypeSharedFragmentValues* SharedFragmentValuesToAdd
	, const FMassSharedFragmentBitSet* SharedFragmentToRemoveBitSet, const FMassConstSharedFragmentBitSet* ConstSharedFragmentToRemoveBitSet)
{
	check(&NewArchetype != this);

	// verify the new archetype's shared fragment composition matches current archetype's composition modified as requested
	const bool bChangeSharedFragments = SharedFragmentValuesToAdd || SharedFragmentToRemoveBitSet || ConstSharedFragmentToRemoveBitSet;
	FMassElementBitSet NewSharedElementComposition;
	if (bChangeSharedFragments)
	{
		NewSharedElementComposition = CompositionBitSet.GetSharedFragments();
		if (SharedFragmentToRemoveBitSet)
		{
			NewSharedElementComposition -= *SharedFragmentToRemoveBitSet;
		}
		if (ConstSharedFragmentToRemoveBitSet)
		{
			NewSharedElementComposition -= *ConstSharedFragmentToRemoveBitSet;
		}
		if (SharedFragmentValuesToAdd)
		{
			NewSharedElementComposition += SharedFragmentValuesToAdd->GetBitSet();
		}

		const bool bIsValidArchetype = DoContainEquivalentSharedFragments(NewArchetype.GetCompositionBitSet(), NewSharedElementComposition);
		if (!testableEnsureAlwaysMsgf(bIsValidArchetype
			, "%hs: combined new shared fragment composition doesn't match the target archetype's composition; refusing the move"
			, __FUNCTION__))
		{
			return;
		}
	}

	TArray<FMassArchetypeEntityCollection::FArchetypeEntityRange> Subchunks(EntityCollection.GetRanges());

	const int32 InitialOutEntitiesCount = OutEntitiesBeingMoved.Num();

	// Mutable iteration: the resolved length is written back into Subchunks,
	// since the removal pass at the end of this function consumes these ranges
	// directly and must not see the "Length == 0 means to the end of the chunk"
	// encoding that TryResolveEntityRange resolves here. Invalid ranges get
	// length 0 written back, which makes the removal pass skip them as well.
	for (FMassArchetypeEntityCollection::FArchetypeEntityRange& EntityRange : Subchunks)
	{
		const FResolvedEntityRange ResolvedRange = TryResolveEntityRange(EntityRange, __FUNCTION__);
		EntityRange.Length = ResolvedRange.GetLength();
		if (!ResolvedRange.IsValid() || ResolvedRange.IsEmpty())
		{
			continue;
		}
		FMassArchetypeChunk& Chunk = ResolvedRange.GetChunkChecked();
		const int32 RangeLength = ResolvedRange.GetLength();

		// 0 - consider compacting new archetype to ensure larger empty spaces
		// 1. find next free spot in the destination archetype
		// 2. min(amount of elements) to move

		// gather entities we're about to remove
		FMassEntityHandle* DyingEntityPtr = &Chunk.GetEntityArrayElementRef(EntityListOffsetWithinChunk, EntityRange.SubchunkStart);
		OutEntitiesBeingMoved.Append(DyingEntityPtr, RangeLength);

		FMassArchetypeEntityCollection::FArchetypeEntityRange ResultSubChunk;
		// NewArchetype's global hint is values-agnostic, so the seed is valid whichever SharedFragmentValues
		// each range ends up using below.
		{
			// See the equivalent scope in BatchAddEntities: the seed's ensure-repair path can write the hint.
			UE_MT_SCOPED_WRITE_ACCESS(NewArchetype.ChunkIterationDetector);
			ResultSubChunk.ChunkIndex = NewArchetype.GetCheckedFirstChunkWithSpaceHint();
		}
		ResultSubChunk.Length = 0;
		int32 NumberMoved = 0;

		do
		{
			const int32 IndexWithinChunk = EntityRange.SubchunkStart + NumberMoved;

			if (bChangeSharedFragments == false)
			{
				ResultSubChunk = NewArchetype.PrepareNextEntitiesSpanInternal(MakeArrayView(DyingEntityPtr + NumberMoved, RangeLength - NumberMoved)
					, Chunk.GetSharedFragmentValues(), ResultSubChunk.ChunkIndex);
			}
			else
			{
				// create new shared values
				FMassArchetypeSharedFragmentValues NewSharedValues = FMassArchetypeSharedFragmentValues::CreateCombined(Chunk.GetSharedFragmentValues(), NewSharedElementComposition, SharedFragmentValuesToAdd);

				ResultSubChunk = NewArchetype.PrepareNextEntitiesSpanInternal(MakeArrayView(DyingEntityPtr + NumberMoved, RangeLength - NumberMoved)
					, NewSharedValues, ResultSubChunk.ChunkIndex);
			}

			FMassArchetypeChunk& NewChunk = NewArchetype.Chunks[ResultSubChunk.ChunkIndex];
			MoveFragmentsToAnotherArchetypeInternal(NewArchetype, NewChunk, ResultSubChunk.SubchunkStart, Chunk, IndexWithinChunk, ResultSubChunk.Length);

			NumberMoved += ResultSubChunk.Length;

			if (OutNewRanges)
			{
				// if the new ResultSubChunk is right next to the last stored one then merge them both
				if (OutNewRanges->Num() && OutNewRanges->Last().IsAdjacentAfter(ResultSubChunk))
				{
					OutNewRanges->Last().Length += ResultSubChunk.Length;
				}
				else // just add
				{
					OutNewRanges->Add(ResultSubChunk);
				}
			}

		} while (NumberMoved < RangeLength);

	}

	UE_TRACE_MASS_ARCHETYPE_CREATED(NewArchetype)
	UE_TRACE_MASS_ENTITIES_MOVED(TConstArrayView<FMassEntityHandle>(OutEntitiesBeingMoved).Mid(InitialOutEntitiesCount), NewArchetype)

	// Sorting the subchunks info so that subchunks of a given chunk are processed "from the back". Otherwise removing
	// a subchunk from the front of the chunk would inevitably invalidate following subchunks' information.
	// Note that we do this after already having added the entities to the new archetype to preserve the order of entities
	// as given by the input data.
	Subchunks.Sort([](const FMassArchetypeEntityCollection::FArchetypeEntityRange& A, const FMassArchetypeEntityCollection::FArchetypeEntityRange& B)
	{
		return A.ChunkIndex < B.ChunkIndex || (A.ChunkIndex == B.ChunkIndex && A.SubchunkStart > B.SubchunkStart);
	});

	for (const FMassArchetypeEntityCollection::FArchetypeEntityRange& Subchunk : Subchunks)
	{
		BatchRemoveEntitiesInternal(Subchunk.ChunkIndex, Subchunk.SubchunkStart, Subchunk.Length);
	}

	for (int i = InitialOutEntitiesCount; i < OutEntitiesBeingMoved.Num(); ++i)
	{
		EntityMap.FindAndRemoveChecked(OutEntitiesBeingMoved[i].Index);
	}

	if (OutEntitiesBeingMoved.Num() > InitialOutEntitiesCount)
	{
		HandleEntitiesRemoved();
	}
}

FMassArchetypeEntityCollection::FArchetypeEntityRange FMassArchetypeData::PrepareNextEntitiesSpanInternal(TConstArrayView<FMassEntityHandle> Entities
	, const FMassArchetypeSharedFragmentValues& SharedFragmentValues, int32 StartingChunk)
{
	checkf(SharedFragmentValues.IsSorted(), TEXT("Expecting shared fragment values to be previously sorted"));
	checkfSlow(SharedFragmentValues.DoesMatchComposition(CompositionBitSet)
		, TEXT("Expecting values for every specified shared fragment in the archetype and only those"));

	UE_MT_SCOPED_WRITE_ACCESS(ChunkIterationDetector);

	int32 StartIndexWithinChunk;
	const int32 ChunkIndex = AcquireChunkForPlacement(SharedFragmentValues, StartingChunk, /*PerHashHint=*/nullptr
		, /*bStopAtMatchingEmptyChunk=*/true, StartIndexWithinChunk);
	FMassArchetypeChunk& DestinationChunk = Chunks[ChunkIndex];

	const int32 AbsoluteStartIndex = ChunkIndex * NumEntitiesPerChunk + StartIndexWithinChunk;

	// we might be able to fit in less entities than requested
	const int32 NumToAdd = FMath::Min(NumEntitiesPerChunk - StartIndexWithinChunk, Entities.Num());
	check(NumToAdd);
	DestinationChunk.AddMultipleInstances(NumToAdd);

	// Add to the table and map
	int32 AbsoluteIndex = AbsoluteStartIndex;
	for (int32 i = 0; i < NumToAdd; ++i)
	{
		EntityMap.Add(Entities[i].Index, AbsoluteIndex++);
	}
	PeakEntityCount = FMath::Max(PeakEntityCount, EntityMap.Num());

	FMassEntityHandle* FirstAddedEntity = &DestinationChunk.GetEntityArrayElementRef(EntityListOffsetWithinChunk, StartIndexWithinChunk);
	FMemory::Memcpy(FirstAddedEntity, Entities.GetData(), sizeof(FMassEntityHandle) * NumToAdd);

	return FMassArchetypeEntityCollection::FArchetypeEntityRange(ChunkIndex, StartIndexWithinChunk, NumToAdd);
}

void FMassArchetypeData::BatchRemoveEntitiesInternal(const int32 ChunkIndex, const int32 StartIndexWithinChunk, const int32 NumberToRemove)
{
	if (UNLIKELY(NumberToRemove <= 0))
	{
		return;
	}

	UE_MT_SCOPED_WRITE_ACCESS(ChunkIterationDetector);

	++EntityOrderVersion;
	++ArchetypeVersion;

	FMassArchetypeChunk& Chunk = Chunks[ChunkIndex];

	const int32 NumberToMove = FMath::Min(Chunk.GetNumInstances() - (StartIndexWithinChunk + NumberToRemove), NumberToRemove);
	checkf(NumberToMove >= 0, TEXT("Trying to move a negative number of elements indicates a problem with sub-chunk indicators, it's possibly out of date."));

	if (NumberToMove > 0)
	{
		FMassEntityHandle* DyingEntityPtr = &Chunk.GetEntityArrayElementRef(EntityListOffsetWithinChunk, StartIndexWithinChunk);

		const int32 SwapStartIndex = Chunk.GetNumInstances() - NumberToMove;
		checkf((StartIndexWithinChunk + NumberToMove - 1) < SwapStartIndex, TEXT("Remove and Move ranges overlap"));

		MoveFragmentsToNewLocationInternal({ Chunk.GetRawMemory(), StartIndexWithinChunk }, { Chunk.GetRawMemory(), SwapStartIndex }, NumberToMove);

		if (Chunk.HasSparseElements())
		{
			UE_MT_SCOPED_WRITE_ACCESS(SparseElementsCacheDetector);
			UE::Mass::FChunkSparseElements& SparseElements = Chunk.GetSparseElementsUnsafe();
			const bool bElementsPresentDirty = SparseElements.MoveElementsFrom(SparseElements, SwapStartIndex, StartIndexWithinChunk, NumberToMove);
			bSparseElementsBitSetDirty |= bElementsPresentDirty;
		}

		// Update the entity table and map
		const FMassEntityHandle* MovingEntityPtr = &Chunk.GetEntityArrayElementRef(EntityListOffsetWithinChunk, SwapStartIndex);
		int32 AbsoluteIndex = ChunkIndex * NumEntitiesPerChunk + StartIndexWithinChunk;

		for (int i = 0; i < NumberToMove; ++i)
		{
			DyingEntityPtr[i] = MovingEntityPtr[i];
			EntityMap.FindChecked(MovingEntityPtr[i].Index) = AbsoluteIndex++;
		}
	}

	Chunk.RemoveMultipleInstances(NumberToRemove);
	InvalidateChunkSpaceHint(ChunkIndex, Chunk.GetSharedFragmentValues(), Chunk.GetNumInstances() == 0, NumberToRemove);

	// If the chunk itself is empty now, see if we can remove it entirely
	TrimTrailingEmptyChunks();
}

void FMassArchetypeData::MoveFragmentsToAnotherArchetypeInternal(FMassArchetypeData& TargetArchetype, FMassArchetypeChunk& TargetChunk, const int32 NewIndexWithinChunk
	, FMassArchetypeChunk& SourceChunk, const int32 OriginalIndexWithinChunk, const int32 ElementsNum)
{
	FTransientChunkLocation Target(TargetChunk.GetRawMemory(), NewIndexWithinChunk);
	FTransientChunkLocation Source(SourceChunk.GetRawMemory(), OriginalIndexWithinChunk);

	++TargetArchetype.ArchetypeVersion;

#if WITH_MASSENTITY_DEBUG
	DebugCountOutgoingMoves(TargetArchetype.CreatedArchetypeDataVersion, ElementsNum);
#endif // WITH_MASSENTITY_DEBUG

	// for every TargetArchetype's fragment see if it was in the old archetype as well and if so copy it's value.
	// If not then initialize the fragment.
	for (const FMassArchetypeFragmentConfig& TargetFragmentConfig : TargetArchetype.FragmentConfigs)
	{
		const int32* OldFragmentIndex = FragmentIndexMap.Find(TargetFragmentConfig.GetFragmentType());
		void* Dst = TargetFragmentConfig.GetFragmentData(Target.RawChunkMemory, Target.IndexWithinChunk);

		// Only copy if the fragment type exists in both archetypes
		if (OldFragmentIndex)
		{
			const void* Src = FragmentConfigs[*OldFragmentIndex].GetFragmentData(Source.RawChunkMemory, Source.IndexWithinChunk);
			FMemory::Memcpy(Dst, Src, TargetFragmentConfig.GetStructSize() * ElementsNum);
		}
		else
		{
			// the fragment's unique to the TargetArchetype need to be initialized
			// @todo we're doing it for tags here as well. A tiny bit of perf lost. Probably not worth adding a check
			// but something to keep in mind. Will go away once tags are more of an archetype fragment than entity's
			TargetFragmentConfig.GetFragmentType()->InitializeStruct(Dst, ElementsNum);
		}
	}

	// Delete fragments that were left behind
	for (const FMassArchetypeFragmentConfig& FragmentConfig : FragmentConfigs)
	{
		// If the fragment is not in the new archetype, destroy it.
		const int32* NewFragmentIndex = TargetArchetype.FragmentIndexMap.Find(FragmentConfig.GetFragmentType());
		if (NewFragmentIndex == nullptr)
		{
			void* DyingFragmentPtr = FragmentConfig.GetFragmentData(Source.RawChunkMemory, Source.IndexWithinChunk);
			FragmentConfig.GetFragmentType()->DestroyStruct(DyingFragmentPtr, ElementsNum);
		}
	}

	// move sparse elements
	if (SourceChunk.HasSparseElements())
	{
		// presence state of both archetypes gets mutated; the callers guarantee TargetArchetype != this
		// (so no double-acquire) - see the checks at the top of MoveEntityToAnotherArchetype and
		// BatchMoveEntitiesToAnotherArchetype
		UE_MT_SCOPED_WRITE_ACCESS(SparseElementsCacheDetector);
		UE_MT_SCOPED_WRITE_ACCESS(TargetArchetype.SparseElementsCacheDetector);
		UE::Mass::FChunkSparseElements& SourceSparseElements = SourceChunk.GetSparseElements(NumEntitiesPerChunk);
		// calling GetSparseElements to make sure FChunkSparseElements gets created with the right size (FChunkSparseElements)
		UE::Mass::FChunkSparseElements& TargetElements = TargetChunk.GetSparseElements(TargetArchetype.NumEntitiesPerChunk);
		const bool bElementsPresentDirty = TargetElements.MoveElementsFrom(SourceSparseElements, OriginalIndexWithinChunk, NewIndexWithinChunk, ElementsNum);
		bSparseElementsBitSetDirty |= bElementsPresentDirty;
		TargetArchetype.bSparseElementsBitSetDirty |= bElementsPresentDirty;
	}
}

FORCEINLINE void FMassArchetypeData::MoveFragmentsToNewLocationInternal(FMassArchetypeData::FTransientChunkLocation Target, const FMassArchetypeData::FTransientChunkLocation Source, const int32 NumberToMove)
{
	for (const FMassArchetypeFragmentConfig& FragmentConfig : FragmentConfigs)
	{
		void* TargetPtr = FragmentConfig.GetFragmentData(Target.RawChunkMemory, Target.IndexWithinChunk);
		const void* SourcePtr = FragmentConfig.GetFragmentData(Source.RawChunkMemory, Source.IndexWithinChunk);

		FMemory::Memcpy(TargetPtr, SourcePtr, FragmentConfig.GetStructSize() * NumberToMove);
	}
}

bool FMassArchetypeData::BatchSetFragmentValues(TConstArrayView<FMassArchetypeEntityCollection::FArchetypeEntityRange> EntityCollection
	, const FMassGenericPayloadViewSlice& Payload)
{
	UE_MT_SCOPED_READ_ACCESS(ChunkIterationDetector);

	// resolve every range up front so the batch can be refused before the first write
	// payload slices all share a single per-entity count, so Payload[0].Num() is the number of entries supplied
	// per fragment type; a payload with no layers is legal (composition-only changes) and exempt from the
	// total check, which is why the exemption tests the layer count rather than IsEmpty
	int32 TotalResolvedLength = 0;
	for (int32 RangeIndex = 0; RangeIndex < EntityCollection.Num(); ++RangeIndex)
	{
		const int32 RangeLength = TryResolveRangeLength(EntityCollection[RangeIndex], __FUNCTION__);
		if (RangeLength == INDEX_NONE)
		{
			UE_LOGF(LogMass, Error
				, "%hs: range %d of %d (chunk %d) failed to resolve; refusing the whole batch, dropping %d payload entries per fragment type"
				, __FUNCTION__, RangeIndex, EntityCollection.Num(), EntityCollection[RangeIndex].ChunkIndex
				, Payload.Num() > 0 ? Payload[0].Num() : 0);
			return false;
		}
		TotalResolvedLength += RangeLength;
	}
	// the total catches net-size drift only: offsetting shrinkage and growth across ranges still passes,
	// so this refuses payload sizes that cannot pair, not every stale collection
	if (Payload.Num() > 0 && !testableEnsureAlwaysMsgf(TotalResolvedLength == Payload[0].Num()
		, "%hs: ranges resolve to %d entities but %d payload entries were supplied; the collection no longer"
		" corresponds to the payload (a stale range dropped by BatchMoveEntitiesToAnotherArchetype, or a Length==0"
		" range resolving against changed chunk fill); refusing the batch rather than pairing entries with the"
		" wrong entities"
		, __FUNCTION__, TotalResolvedLength, Payload[0].Num()))
	{
		UE_LOGF(LogMass, Error
			, "%hs: ranges resolve to %d entities against a %d-entry payload; the collection no longer corresponds"
			" to the payload (a stale range dropped by BatchMoveEntitiesToAnotherArchetype, or a Length==0 range"
			" resolving against changed chunk fill); refusing the whole batch"
			, __FUNCTION__, TotalResolvedLength, Payload[0].Num());
		return false;
	}

	int32 EntitiesHandled = 0;

	for (const FMassArchetypeEntityCollection::FArchetypeEntityRange& EntityRange : EntityCollection)
	{
		FMassArchetypeChunk& Chunk = Chunks[EntityRange.ChunkIndex];
		// every range was validated above and nothing in this loop changes chunk population, so the plain
		// recompute cannot disagree with the validating pass
		const int32 RangeLength = CalculateRangeLength(EntityRange, Chunk);
		if (RangeLength == 0)
		{
			continue;
		}

		for (int i = 0; i < Payload.Num(); ++i)
		{
			FStructArrayView FragmentPayload = Payload[i];

			const UScriptStruct* FragmentType = FragmentPayload.GetScriptStruct();
			check(FragmentType);

			if (UE::Mass::IsSparse(FragmentType) == false)
			{
				const int32 FragmentIndex = FragmentIndexMap.FindChecked(FragmentType);
				void* Dst = FragmentConfigs[FragmentIndex].GetFragmentData(Chunk.GetRawMemory(), EntityRange.SubchunkStart);
				void* Src = FragmentPayload.GetDataAt(EntitiesHandled);

				// MoveAssignScriptStruct uses C++ move assignment for types that opt in via WithMoveAssign,
				// leaving the source in a valid moved-from state. For types without the trait this falls
				// back to CopyScriptStruct (zero regression).
				FragmentType->MoveAssignScriptStruct(Dst, Src, RangeLength);
			}
			else
			{
				UE_MT_SCOPED_WRITE_ACCESS(SparseElementsCacheDetector);
				UE::Mass::FChunkSparseElements& SparseElements = Chunk.GetSparseElements(NumEntitiesPerChunk);
				const UE::Mass::FChunkSparseElements::FPresenceChange Change = SparseElements.BatchAdd(FragmentType, EntityRange.SubchunkStart
					, RangeLength);
				bSparseElementsBitSetDirty |= Change.bChunkPresenceChanged;
				DebugCountSparseElementAdds(Change);

				const FMassEntityHandle* EntitiesArray = Chunk.GetEntityArray(EntityListOffsetWithinChunk);
				TArrayView<const FMassEntityHandle> EntityHandlesView(&EntitiesArray[EntityRange.SubchunkStart], RangeLength);
				FStructArrayView FragmentPayloadSlice(*FragmentType, FragmentPayload.GetDataAt(EntitiesHandled), EntityHandlesView.Num());
				SparseElementsStorage->BatchAddElementInstancesToEntities(EntityHandlesView, FragmentPayloadSlice);
			}
		}

		EntitiesHandled += RangeLength;
	}

	return true;
}

void FMassArchetypeData::BatchAddSparseElementToEntities(const FMassArchetypeEntityCollection& EntityCollection, TNotNull<const UScriptStruct*> ElementType)
{
	checkf(UE::Mass::IsSparse(ElementType), TEXT("%s is not a sparse element type"), *ElementType->GetName());

	UE_MT_SCOPED_WRITE_ACCESS(SparseElementsCacheDetector);
	UE_MT_SCOPED_READ_ACCESS(ChunkIterationDetector);

	const bool bIsTag = UE::Mass::IsA<FMassTag>(ElementType);

	for (const FMassArchetypeEntityCollection::FArchetypeEntityRange& EntityRange : EntityCollection.GetRanges())
	{
		const FResolvedEntityRange ResolvedRange = TryResolveEntityRange(EntityRange, __FUNCTION__);
		if (!ResolvedRange.IsValid() || ResolvedRange.IsEmpty())
		{
			continue;
		}
		FMassArchetypeChunk& Chunk = ResolvedRange.GetChunkChecked();
		const int32 RangeLength = ResolvedRange.GetLength();

		UE::Mass::FChunkSparseElements& SparseElements = Chunk.GetSparseElements(NumEntitiesPerChunk);
		const UE::Mass::FChunkSparseElements::FPresenceChange Change = SparseElements.BatchAdd(ElementType, EntityRange.SubchunkStart, RangeLength);
		bSparseElementsBitSetDirty |= Change.bChunkPresenceChanged;
		DebugCountSparseElementAdds(Change);

		if (!bIsTag)
		{
			const FMassEntityHandle* EntitiesArray = Chunk.GetEntityArray(EntityListOffsetWithinChunk);
			TArrayView<const FMassEntityHandle> EntityHandlesView(&EntitiesArray[EntityRange.SubchunkStart], RangeLength);
			SparseElementsStorage->BatchAddElementToEntities(EntityHandlesView, ElementType);
		}
	}
}

bool FMassArchetypeData::BatchAddSparseElementToEntities(const FMassArchetypeEntityCollection& EntityCollection
	, TNotNull<const UScriptStruct*> ElementType, FStructArrayView&& Payload)
{
	checkf(UE::Mass::IsSparse(ElementType), TEXT("%s is not a sparse element type"), *ElementType->GetName());
	checkf(!UE::Mass::IsA<FMassTag>(ElementType), TEXT("%hs: tags carry no payload; use the no-payload overload"), __FUNCTION__);
	checkf(Payload.GetScriptStruct() == ElementType, TEXT("%hs: payload struct (%s) does not match ElementType (%s)"), __FUNCTION__
		, *GetNameSafe(Payload.GetScriptStruct()), *ElementType->GetName());

	UE_MT_SCOPED_WRITE_ACCESS(SparseElementsCacheDetector);
	UE_MT_SCOPED_READ_ACCESS(ChunkIterationDetector);

	int32 EntitiesHandled = 0;
	for (const FMassArchetypeEntityCollection::FArchetypeEntityRange& EntityRange : EntityCollection.GetRanges())
	{
		const FResolvedEntityRange ResolvedRange = TryResolveEntityRange(EntityRange, __FUNCTION__);
		if (!ResolvedRange.IsValid())
		{
			// An invalid range invalidates the payload-to-entity correspondence for all subsequent
			// ranges; bail rather than apply values to the wrong entities.
			return false;
		}
		if (ResolvedRange.IsEmpty())
		{
			continue;
		}
		FMassArchetypeChunk& Chunk = ResolvedRange.GetChunkChecked();
		const int32 RangeLength = ResolvedRange.GetLength();
		checkf(EntitiesHandled + RangeLength <= Payload.Num(), TEXT("%hs: payload too small for entity ranges"), __FUNCTION__);

		UE::Mass::FChunkSparseElements& SparseElements = Chunk.GetSparseElements(NumEntitiesPerChunk);
		const UE::Mass::FChunkSparseElements::FPresenceChange Change = SparseElements.BatchAdd(ElementType, EntityRange.SubchunkStart, RangeLength);
		bSparseElementsBitSetDirty |= Change.bChunkPresenceChanged;
		DebugCountSparseElementAdds(Change);

		const FMassEntityHandle* EntitiesArray = Chunk.GetEntityArray(EntityListOffsetWithinChunk);
		TArrayView<const FMassEntityHandle> EntityHandlesView(&EntitiesArray[EntityRange.SubchunkStart], RangeLength);
		FStructArrayView PayloadSlice(*ElementType, Payload.GetDataAt(EntitiesHandled), RangeLength);
		SparseElementsStorage->BatchAddElementInstancesToEntities(EntityHandlesView, MoveTemp(PayloadSlice));

		EntitiesHandled += RangeLength;
	}
	checkf(EntitiesHandled == Payload.Num(), TEXT("%hs: consumed %d payload entries but %d were supplied"), __FUNCTION__, EntitiesHandled, Payload.Num());
	return true;
}

void FMassArchetypeData::BatchRemoveSparseElementFromEntities(const FMassArchetypeEntityCollection& EntityCollection, TNotNull<const UScriptStruct*> ElementType)
{
	checkf(UE::Mass::IsSparse(ElementType), TEXT("%s is not a sparse element type"), *ElementType->GetName());

	UE_MT_SCOPED_WRITE_ACCESS(SparseElementsCacheDetector);
	UE_MT_SCOPED_READ_ACCESS(ChunkIterationDetector);

	const bool bIsTag = UE::Mass::IsA<FMassTag>(ElementType);

	for (const FMassArchetypeEntityCollection::FArchetypeEntityRange& EntityRange : EntityCollection.GetRanges())
	{
		const FResolvedEntityRange ResolvedRange = TryResolveEntityRange(EntityRange, __FUNCTION__);
		if (!ResolvedRange.IsValid() || ResolvedRange.IsEmpty())
		{
			continue;
		}
		FMassArchetypeChunk& Chunk = ResolvedRange.GetChunkChecked();
		const int32 RangeLength = ResolvedRange.GetLength();

		UE::Mass::FChunkSparseElements& SparseElements = Chunk.GetSparseElementsUnsafe();
		if (SparseElements.IsEmpty() == false)
		{
			const UE::Mass::FChunkSparseElements::FPresenceChange Change = SparseElements.BatchRemove(ElementType, EntityRange.SubchunkStart
				, RangeLength);
			bSparseElementsBitSetDirty |= Change.bChunkPresenceChanged;
			DebugCountSparseElementRemoves(Change);

			if (!bIsTag)
			{
				const FMassEntityHandle* EntitiesArray = Chunk.GetEntityArray(EntityListOffsetWithinChunk);
				TArrayView<const FMassEntityHandle> EntityHandlesView(&EntitiesArray[EntityRange.SubchunkStart], RangeLength);
				SparseElementsStorage->BatchRemoveElementFromEntities(EntityHandlesView, ElementType);
			}
		}
	}
}

bool FMassArchetypeData::IsEquivalent(const FMassElementBitSet& OtherCompositionBitSet, const UE::Mass::FArchetypeGroups& OtherGroups) const
{
	return CompositionBitSet.IsEquivalent(OtherCompositionBitSet) && Groups == OtherGroups;
}

//-----------------------------------------------------------------------------
// FMassArchetypeHelper
//-----------------------------------------------------------------------------
bool FMassArchetypeHelper::DoesArchetypeMatchRequirements(const FMassArchetypeData& Archetype, const FMassFragmentRequirements& Requirements)
{
	return DoesArchetypeMatchRequirements(Archetype.GetCompositionBitSet(), Requirements);
}
bool FMassArchetypeHelper::DoesArchetypeMatchRequirements(const FMassArchetypeCompositionDescriptor& ArchetypeComposition, const FMassFragmentRequirements& Requirements)
{
	return Requirements.DoesArchetypeMatchRequirements(ArchetypeComposition);
}

bool FMassArchetypeHelper::DoesArchetypeMatchRequirements(const FMassElementBitSet& ArchetypeCompositionBitSet, const FMassFragmentRequirements& Requirements)
{
	return DoesArchetypeMatchRequirements(FMassArchetypeCompositionDescriptor(ArchetypeCompositionBitSet), Requirements);
}

#if WITH_MASSENTITY_DEBUG
bool FMassArchetypeHelper::DoesArchetypeMatchRequirements(const FMassArchetypeData& Archetype, const FMassFragmentRequirements& Requirements
	, const bool bBailOutOnFirstFail, FOutputDevice* OutputDevice)
{
	if (DoesArchetypeMatchRequirements(Archetype.GetCompositionBitSet(), Requirements))
	{
		// nothing to log
		return true;
	}

	if (OutputDevice)
	{
		// do logging
		OutputDevice->Logf(TEXT("%s")
			, *FMassDebugger::GetArchetypeRequirementCompatibilityDescription(Requirements, FMassArchetypeCompositionDescriptor(Archetype.GetCompositionBitSet())));
	}

	return false;
}
#endif // WITH_MASSENTITY_DEBUG