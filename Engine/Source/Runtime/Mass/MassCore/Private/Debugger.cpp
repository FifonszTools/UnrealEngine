// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Mass/Debugger.h"
#include "Mass/ExecutionContext.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(Debugger)
#if WITH_MASSENTITY_DEBUG
#include "Mass/Processor.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityManagerStorage.h"
#include "Mass/ArchetypeTypes.h"
#include "MassArchetypeData.h"
#include "Mass/Requirements.h"
#include "Mass/EntityQuery.h"
#include "Mass/CommandBuffer.h"
#include "Mass/EntityTrace.h"
#include "MassProcessingThreadMark.h"
#include "Algo/Count.h"
#include "UObject/StructOnScope.h"
#include "Misc/StringOutputDevice.h"
#include "Misc/MessageDialog.h"
#include "HAL/PlatformMisc.h"
#include "ProfilingDebugging/TraceAuxiliary.h"
#include "CoreGlobals.h"
#include "Templates/TypeHash.h"
#include "UObject/UObjectArray.h"
#include <atomic>

#define LOCTEXT_NAMESPACE "MassDebugger"

namespace UE::Mass::Debug
{

	bool bAllowProceduralDebuggedEntitySelection = false;
	bool bAllowBreakOnDebuggedEntity = false;
	bool bTestSelectedEntityAgainstProcessorQueries = true;
	static int32 SharedFragmentLowFanoutThreshold = 4;
	static int32 SharedFragmentOversizedBytesThreshold = 64;
	static int32 SharedFragmentMaxValuesPerType = 10;

	FAutoConsoleVariableRef CVars[] =
	{
		{ TEXT("mass.debug.AllowProceduralDebuggedEntitySelection"), bAllowProceduralDebuggedEntitySelection
			, TEXT("Guards whether MASS_SET_ENTITY_DEBUGGED calls take effect."), ECVF_Cheat}
		, {TEXT("mass.debug.AllowBreakOnDebuggedEntity"), bAllowBreakOnDebuggedEntity
			, TEXT("Guards whether MASS_BREAK_IF_ENTITY_DEBUGGED calls take effect."), ECVF_Cheat}
		, {	TEXT("mass.debug.TestSelectedEntityAgainstProcessorQueries"), bTestSelectedEntityAgainstProcessorQueries
			, TEXT("Enabling will result in testing all processors' queries against SelectedEntity (as indicated by")
			TEXT("mass.debug.DebugEntity or the gameplay debugger) and storing potential failure results to be viewed in MassDebugger")
			, ECVF_Cheat }
		, { TEXT("mass.debug.SharedFragmentLowFanoutThreshold"), SharedFragmentLowFanoutThreshold
			, TEXT("Values serving at most this many entities are flagged as low-fanout."), ECVF_Default }
		, { TEXT("mass.debug.SharedFragmentOversizedBytesThreshold"), SharedFragmentOversizedBytesThreshold
			, TEXT("Minimum estimated byte size for a shared-fragment value to be flagged as oversized when serving few entities."), ECVF_Default }
		, { TEXT("mass.debug.SharedFragmentMaxValuesPerType"), SharedFragmentMaxValuesPerType
			, TEXT("Maximum number of individual flagged shared-fragment values logged per type by mass.debug.PrintSharedFragmentStats."), ECVF_Default }
	};

	struct FNoDebuggerNotification
	{
		static void ConditionallyNotifyUser()
		{
			const bool bLocalDebuggerPresent = FPlatformMisc::IsDebuggerPresent();
			if (bDebuggerPresent != bLocalDebuggerPresent)
			{
				bDebuggerPresent = bLocalDebuggerPresent;
				if (bLocalDebuggerPresent == false)
				{
					if (bUserNotified == false)
					{
						FMessageDialog::Open(EAppMsgType::Ok, LOCTEXT("NoDebuggerAttached", "Breakpoint set but no debugger is attached."));
						bUserNotified = true;
					}
				}
				else
				{
					bUserNotified = false;
				}
			}
		}
		static bool bDebuggerPresent;
		static bool bUserNotified;
	};
	bool FNoDebuggerNotification::bDebuggerPresent = false;
	bool FNoDebuggerNotification::bUserNotified = false;


	FString DebugGetFragmentAccessString(EMassFragmentAccess Access)
	{
		switch (Access)
		{
		case EMassFragmentAccess::None:	return TEXT("--");
		case EMassFragmentAccess::ReadOnly:	return TEXT("RO");
		case EMassFragmentAccess::ReadWrite:	return TEXT("RW");
		default:
			ensureMsgf(false, TEXT("Missing string conversion for EMassFragmentAccess=%d"), EnumToUnderlyingType(Access));
			break;
		}
		return TEXT("Missing string conversion");
	}

	void DebugOutputDescription(TConstArrayView<UMassProcessor*> Processors, FOutputDevice& Ar)
	{
		const bool bAutoLineEnd = Ar.GetAutoEmitLineTerminator();
		Ar.SetAutoEmitLineTerminator(false);
		for (const UMassProcessor* Proc : Processors)
		{
			if (Proc)
			{
				Proc->DebugOutputDescription(Ar);
				Ar.Logf(TEXT("\n"));
			}
			else
			{
				Ar.Logf(TEXT("NULL\n"));
			}
		}
		Ar.SetAutoEmitLineTerminator(bAutoLineEnd);
	}

	// First and last Id of a range of lightweight entity for which we want to activate debug information
	struct FDebugEntityRange
	{
		int32 Begin = INDEX_NONE;
		int32 End = INDEX_NONE;
	};

	static constexpr uint64 PackDebugEntityRange(const int32 Begin, const int32 End)
	{
		return (static_cast<uint64>(static_cast<uint32>(Begin)) << 32) | static_cast<uint64>(static_cast<uint32>(End));
	}

	// Written on the game thread, read by processors on worker threads
	// Both bounds in one atomic so a reader never pairs Begin and End from different writes; relaxed since nothing else is published through it
	static std::atomic<uint64> PackedDebugEntityRange{ PackDebugEntityRange(INDEX_NONE, INDEX_NONE) };

	static FDebugEntityRange LoadDebugEntityRange()
	{
		const uint64 Packed = PackedDebugEntityRange.load(std::memory_order_relaxed);
		return { static_cast<int32>(static_cast<uint32>(Packed >> 32)), static_cast<int32>(static_cast<uint32>(Packed)) };
	}

	void SetDebugEntityRange(const int32 InDebugEntityBegin, const int32 InDebugEntityEnd)
	{
		PackedDebugEntityRange.store(PackDebugEntityRange(InDebugEntityBegin, InDebugEntityEnd), std::memory_order_relaxed);
	}

	static FAutoConsoleCommand SetDebugEntityRangeCommand(
		TEXT("mass.debug.SetDebugEntityRange"),
		TEXT("Range of lightweight entity IDs that we want to debug.")
		TEXT("Usage: \"mass.debug.SetDebugEntityRange <FirstEntity> <LastEntity>\""),
		FConsoleCommandWithArgsDelegate::CreateLambda([](const TArray<FString>& Args)
			{
				if (Args.Num() != 2)
				{
					UE_LOGF(LogConsoleResponse, Display, "Error: Expecting 2 parameters");
					return;
				}

				int32 FirstID = INDEX_NONE;
				int32 LastID = INDEX_NONE;
				if (!LexTryParseString<int32>(FirstID, *Args[0]))
				{
					UE_LOGF(LogConsoleResponse, Display, "Error: first parameter must be an integer");
					return;
				}

				if (!LexTryParseString<int32>(LastID, *Args[1]))
				{
					UE_LOGF(LogConsoleResponse, Display, "Error: second parameter must be an integer");
					return;
				}

				SetDebugEntityRange(FirstID, LastID);
			}));

	static FAutoConsoleCommand ResetDebugEntity(
		TEXT("mass.debug.ResetDebugEntity"),
		TEXT("Disables lightweight entities debugging.")
		TEXT("Usage: \"mass.debug.ResetDebugEntity\""),
		FConsoleCommandWithArgsDelegate::CreateLambda([](const TArray<FString>& Args)
			{
				SetDebugEntityRange(INDEX_NONE, INDEX_NONE);
			}));

	bool HasDebugEntities()
	{
		const FDebugEntityRange Range = LoadDebugEntityRange();
		return Range.Begin != INDEX_NONE && Range.End != INDEX_NONE;
	}

	bool IsDebuggingSingleEntity()
	{
		const FDebugEntityRange Range = LoadDebugEntityRange();
		return Range.Begin != INDEX_NONE && Range.Begin == Range.End;
	}

	bool GetDebugEntitiesRange(int32& OutBegin, int32& OutEnd)
	{
		const FDebugEntityRange Range = LoadDebugEntityRange();
		OutBegin = Range.Begin;
		OutEnd = Range.End;
		return Range.Begin != INDEX_NONE && Range.End != INDEX_NONE && Range.Begin <= Range.End;
	}

	bool IsDebuggingEntity(FMassEntityHandle Entity, FColor* OutEntityColor)
	{
		const int32 EntityIdx = Entity.Index;
		const FDebugEntityRange Range = LoadDebugEntityRange();
		const bool bIsDebuggingEntity = (Range.Begin != INDEX_NONE && Range.End != INDEX_NONE && Range.Begin <= EntityIdx && EntityIdx <= Range.End);

		if (bIsDebuggingEntity && OutEntityColor != nullptr)
		{
			*OutEntityColor = GetEntityDebugColor(Entity);
		}

		return bIsDebuggingEntity;
	}

	FColor GetEntityDebugColor(FMassEntityHandle Entity)
	{
		const int32 EntityIdx = Entity.Index;
		return EntityIdx != INDEX_NONE ? GColorList.GetFColorByIndex(EntityIdx % GColorList.GetColorsNum()) : FColor::Black;
	}


	FAutoConsoleCommandWithOutputDevice PrintArchetypes(
		TEXT("mass.debug.PrintArchetypes"),
		TEXT("Logs every registered entity manager's non-empty archetypes: composition, chunk count, entity count "
			"and per-chunk occupancy. Read the occupancy min/max against Entity Capacity, not Entities / Chunk."),
		FConsoleCommandWithOutputDeviceDelegate::CreateStatic([](FOutputDevice& OutputDevice)
			{
				FMassEntityManager::ForEachInitializedEntityManager([&OutputDevice](FMassEntityManager& Manager)
				{
					Manager.DebugPrintArchetypes(OutputDevice, /*bIncludeEmpty=*/false);
				});
			}));

	FAutoConsoleCommandWithOutputDevice PrintElementStatsCommand(
		TEXT("mass.debug.PrintElementStats"),
		TEXT("Logs every registered entity manager's element statistics. Sparse element types: holders, additions to and "
			"removals from live entities, additions at entity creation, and the share of each archetype's entities holding "
			"the element. Regular element types: holders, and entities that gained or lost the element by moving between "
			"archetypes. Entity managers that are processing are skipped."),
		FConsoleCommandWithOutputDeviceDelegate::CreateStatic([](FOutputDevice& OutputDevice)
			{
				FMassEntityManager::ForEachInitializedEntityManager([&OutputDevice](FMassEntityManager& Manager)
				{
					FMassDebugger::PrintElementStats(Manager, OutputDevice);
				});
			}));

	FAutoConsoleCommandWithOutputDevice ResetElementStatsCommand(
		TEXT("mass.debug.ResetElementStats"),
		TEXT("Clears the element statistics mass.debug.PrintElementStats logs, in every registered entity manager, and "
			"restarts their frame count. Entity managers that are processing are skipped."),
		FConsoleCommandWithOutputDeviceDelegate::CreateStatic([](FOutputDevice& OutputDevice)
			{
				FMassEntityManager::ForEachInitializedEntityManager([&OutputDevice](FMassEntityManager& Manager)
				{
					OutputDevice.Logf(TEXT("Mass element stats for %s: %s"), *Manager.DebugGetName()
						, FMassDebugger::ResetElementStats(Manager) ? TEXT("reset") : TEXT("skipped, the entity manager is processing"));
				});
			}));

	static FAutoConsoleCommandWithOutputDevice PrintSharedFragmentStatsCommand(
		TEXT("mass.debug.PrintSharedFragmentStats"),
		TEXT("Logs every registered entity manager's shared-fragment container memory, per-value entity and chunk fanout, "
			"oversized low-fanout flags, and shared-fragment archetype chunk occupancy. Entity managers that are processing are skipped."),
		FConsoleCommandWithOutputDeviceDelegate::CreateStatic([](FOutputDevice& OutputDevice)
			{
				FMassEntityManager::ForEachInitializedEntityManager([&OutputDevice](FMassEntityManager& Manager)
				{
					FMassDebugger::PrintSharedFragmentStats(Manager, OutputDevice);
				});
			}));

	FAutoConsoleCommandWithOutputDevice LogFragments(
		TEXT("mass.LogKnownFragments"),
		TEXT("Logs all the known tags and fragments along with their \"index\" as stored via bitsets."),
		FConsoleCommandWithOutputDeviceDelegate::CreateStatic([](FOutputDevice& OutputDevice)
			{
				auto PrintKnownTypes = [&OutputDevice](TConstArrayView<TWeakObjectPtr<const UScriptStruct>> AllStructs) {
					int i = 0;
					for (TWeakObjectPtr<const UScriptStruct> Struct : AllStructs)
					{
						if (Struct.IsValid())
						{
							OutputDevice.Logf(TEXT("\t%d. %s"), i++, *Struct->GetName());
						}
					}
				};

				OutputDevice.Logf(TEXT("Known tags:"));
				PrintKnownTypes(FMassTagBitSet::DebugGetAllStructTypes());

				OutputDevice.Logf(TEXT("Known Fragments:"));
				PrintKnownTypes(FMassFragmentBitSet::DebugGetAllStructTypes());

				OutputDevice.Logf(TEXT("Known Shared Fragments:"));
				PrintKnownTypes(FMassSharedFragmentBitSet::DebugGetAllStructTypes());

				OutputDevice.Logf(TEXT("Known Chunk Fragments:"));
				PrintKnownTypes(FMassChunkFragmentBitSet::DebugGetAllStructTypes());
			}));

} // namespace UE::Mass::Debug

//----------------------------------------------------------------------//
// FMassDebugger
//----------------------------------------------------------------------//
FMassDebugger::FOnBreakpointsChanged FMassDebugger::OnBreakpointsChangedDelegate;
FMassDebugger::FOnEntitySelected FMassDebugger::OnEntitySelectedDelegate;

FMassDebugger::FOnMassEntityManagerEvent FMassDebugger::OnEntityManagerInitialized;
FMassDebugger::FOnMassEntityManagerEvent FMassDebugger::OnEntityManagerDeinitialized;
FMassDebugger::FOnEnvironmentEvent FMassDebugger::OnProcessorProviderRegistered;
FMassDebugger::FOnDebugEvent FMassDebugger::OnDebugEvent;
TArray<FMassDebugger::FEnvironment> FMassDebugger::ActiveEnvironments;
UE::FTransactionallySafeMutex FMassDebugger::EntityManagerRegistrationLock;
TMap<FName, const UScriptStruct*> FMassDebugger::FragmentsByName;

TConstArrayView<FMassEntityQuery*> FMassDebugger::GetProcessorQueries(const UMassProcessor& Processor)
{
	return Processor.OwnedQueries;
}

TConstArrayView<FMassEntityQuery*> FMassDebugger::GetUpToDateProcessorQueries(const FMassEntityManager& EntityManager, UMassProcessor& Processor)
{
	for (FMassEntityQuery* Query : Processor.OwnedQueries)
	{
		if (Query)
		{
			Query->CacheArchetypes();
		}
	}

	return Processor.OwnedQueries;
}

UE::Mass::Debug::FQueryRequirementsView FMassDebugger::GetQueryRequirements(const FMassEntityQuery& Query)
{
	UE::Mass::Debug::FQueryRequirementsView View = { Query.FragmentRequirements, Query.ChunkFragmentRequirements, Query.ConstSharedFragmentRequirements, Query.SharedFragmentRequirements
		, Query.RequiredAllTags, Query.RequiredAnyTags, Query.RequiredNoneTags, Query.RequiredOptionalTags
		, Query.RequiredConstSystems, Query.RequiredMutableSystems };

	return View;
}

void FMassDebugger::GetQueryExecutionRequirements(const FMassEntityQuery& Query, FMassExecutionRequirements& OutExecutionRequirements)
{
	Query.ExportRequirements(OutExecutionRequirements);
}

TArray<FMassEntityHandle> FMassDebugger::GetEntitiesMatchingQuery(const FMassEntityManager& EntityManager, const FMassEntityQuery& Query)
{
	TArray<FMassEntityHandle> Entities;
	TArray<FMassArchetypeHandle> Archetypes;
	EntityManager.GetMatchingArchetypes(Query, Archetypes, 0);
	for (FMassArchetypeHandle& ArchHandle : Archetypes)
	{
		Entities.Append(GetEntitiesOfArchetype(ArchHandle));
	}
	return Entities;
}

void FMassDebugger::ForEachArchetype(const FMassEntityManager& EntityManager, const UE::Mass::Debug::FArchetypeFunction& Function)
{
	for (auto& KVP : EntityManager.FragmentHashToArchetypeMap)
	{
		for (const TSharedPtr<FMassArchetypeData>& Archetype : KVP.Value)
		{
			Function(FMassArchetypeHelper::ArchetypeHandleFromData(Archetype));
		}
	}
}

TArray<FMassArchetypeHandle> FMassDebugger::GetAllArchetypes(const FMassEntityManager& EntityManager)
{
	TArray<FMassArchetypeHandle> Archetypes;

	for (auto& KVP : EntityManager.FragmentHashToArchetypeMap)
	{
		for (const TSharedPtr<FMassArchetypeData>& Archetype : KVP.Value)
		{
			Archetypes.Add(FMassArchetypeHelper::ArchetypeHandleFromData(Archetype));
		}
	}

	return Archetypes;
}

FMassArchetypeCompositionDescriptor FMassDebugger::GetArchetypeComposition(const FMassArchetypeHandle& ArchetypeHandle)
{
	const FMassArchetypeData& ArchetypeData = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(ArchetypeHandle);
	return FMassArchetypeCompositionDescriptor(ArchetypeData.GetCompositionBitSet());
}

FMassElementBitSet FMassDebugger::GetArchetypeSparseElementsBitset(const FMassArchetypeHandle& ArchetypeHandle)
{
	const FMassArchetypeData& ArchetypeData = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(ArchetypeHandle);
	return ArchetypeData.GetSparseElementsBitSet();
}

uint64 FMassDebugger::GetArchetypeTraceID(const FMassArchetypeData& ArchetypeData)
{
	return reinterpret_cast<uint64>(&ArchetypeData);
}

uint64 FMassDebugger::GetArchetypeTraceID(const FMassArchetypeHandle& ArchetypeHandle)
{
	const FMassArchetypeData& ArchetypeData = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(ArchetypeHandle);
	return GetArchetypeTraceID(ArchetypeData);
}

TConstArrayView<FMassEntityHandle> FMassDebugger::GetEntitiesViewOfArchetype(const FMassArchetypeData& ArchetypeData, const FMassArchetypeChunk& Chunk)
{
	FMassArchetypeChunk& MutableChunk = const_cast<FMassArchetypeChunk&>(Chunk);
	TConstArrayView<FMassEntityHandle> View(&MutableChunk.GetEntityArrayElementRef(ArchetypeData.EntityListOffsetWithinChunk, 0), Chunk.GetNumInstances());
	return View;
}

const FMassArchetypeData* FMassDebugger::GetArchetypeData(const FMassArchetypeHandle& ArchetypeHandle)
{
	FMassArchetypeData* ArchetypeData = FMassArchetypeHelper::ArchetypeDataFromHandle(ArchetypeHandle);
	return ArchetypeData;
}

void FMassDebugger::EnumerateChunks(const FMassArchetypeData& Archetype, TFunctionRef<void(const FMassArchetypeChunk&)> Fn)
{
	for (const FMassArchetypeChunk& Chunk : Archetype.Chunks)
	{
		Fn(Chunk);
	}
}

int32 FMassDebugger::GetEntityRelations(const FMassEntityManager& EntityManager, const FMassEntityHandle Entity,
	TArrayView<UE::Mass::Debug::FRelationParticipation> OutRelations)
{
	using namespace UE::Mass::Relations;

	int32 NumRelations = 0;
	for (const TPair<UE::Mass::FTypeHandle, UE::Mass::FRelationData>& Pair : EntityManager.RelationManager.RelationsDataMap)
	{
		const UE::Mass::FRelationData::FRelationInstanceData* InstanceData = Pair.Value.RoleMap.Find(Entity);
		if (InstanceData == nullptr || InstanceData->IsEmpty())
		{
			continue;
		}

		if (NumRelations < OutRelations.Num())
		{
			const UE::Mass::FRelationTypeTraits& Traits = Pair.Value.Traits;
			UE::Mass::Debug::FRelationParticipation& Participation = OutRelations[NumRelations];
			const UScriptStruct* TagType = Traits.GetRelationTagType();
			Participation.RelationTag = TagType;
			Participation.RelationName = Traits.RelationName.IsNone() ? TagType->GetFName() : Traits.RelationName;
			Participation.NumAsSubject = (*InstanceData)[ERelationRole::Object].Num();
			Participation.NumAsObject = (*InstanceData)[ERelationRole::Subject].Num();
		}
		++NumRelations;
	}
	return NumRelations;
}

namespace UE::Mass::Debug::RelationsPrivate
{
	/** Matches every FTypeHandle whose hash is Hash, so a lookup never has to build a handle from an object pointer. */
	struct FTypeHandleHashMatcher
	{
		uint32 Hash = 0;

		friend bool operator==(const FTypeHandle& Handle, const FTypeHandleHashMatcher& Matcher)
		{
			return GetTypeHash(Handle) == Matcher.Hash;
		}
	};

	/**
	 * Finds the relation data registered for RelationTag without constructing an FObjectPtr, which a TObjectKey built from a
	 * pointer does. That runs object handle read callbacks and the incremental GC barrier, both of which can lock, and
	 * allocates a serial number for an object that has none.
	 */
	const FRelationData* FindRelationDataWithoutSideEffects(const TMap<FTypeHandle, FRelationData>& RelationsDataMap, const UScriptStruct* RelationTag)
	{
#if !UE_WITH_REMOTE_OBJECT_HANDLE
		const int32 ObjectIndex = GUObjectArray.ObjectToIndex(RelationTag);
		const int32 SerialNumber = GUObjectArray.GetSerialNumber(ObjectIndex);
		// Registering a type built its object key, which gave it a serial number.
		if (SerialNumber == 0)
		{
			return nullptr;
		}

		// GetTypeHash(FObjectKey) computes the same hash, and FTypeHandle hashes through it.
		const uint32 KeyHash = HashCombine(ObjectIndex, SerialNumber);
		const FRelationData* RelationData = RelationsDataMap.FindByHash(KeyHash, FTypeHandleHashMatcher{ .Hash = KeyHash });
		if (RelationData == nullptr)
		{
			return nullptr;
		}
		if (RelationData->Traits.GetRelationTagType() == RelationTag)
		{
			return RelationData;
		}
		// A different registered type has the same hash, so only the walk below can tell them apart.
#endif
		for (const TPair<FTypeHandle, FRelationData>& Pair : RelationsDataMap)
		{
			if (Pair.Value.Traits.GetRelationTagType() == RelationTag)
			{
				return &Pair.Value;
			}
		}
		return nullptr;
	}
} // namespace UE::Mass::Debug::RelationsPrivate

int32 FMassDebugger::GetEntityRelationLinks(const FMassEntityManager& EntityManager, const FMassEntityHandle Entity,
	const UScriptStruct* RelationTag, const UE::Mass::Relations::ERelationRole EntityRole,
	TArrayView<FMassRelationRoleInstanceHandle> OutLinks, const int32 First)
{
	using namespace UE::Mass::Relations;

	if (RelationTag == nullptr || First < 0 || EntityRole == ERelationRole::MAX)
	{
		return INDEX_NONE;
	}

	const UE::Mass::FRelationData* RelationData = UE::Mass::Debug::RelationsPrivate::FindRelationDataWithoutSideEffects(
		EntityManager.RelationManager.RelationsDataMap, RelationTag);
	if (RelationData == nullptr)
	{
		return INDEX_NONE;
	}

	const UE::Mass::FRelationData::FRelationInstanceData* InstanceData = RelationData->RoleMap.Find(Entity);
	if (InstanceData == nullptr)
	{
		return 0;
	}

	const ERelationRole OppositeRole = EntityRole == ERelationRole::Subject ? ERelationRole::Object : ERelationRole::Subject;
	const TArray<FMassRelationRoleInstanceHandle>& Links = (*InstanceData)[OppositeRole];

	const int32 NumToCopy = FMath::Clamp(Links.Num() - First, 0, OutLinks.Num());
	for (int32 Index = 0; Index < NumToCopy; ++Index)
	{
		OutLinks[Index] = Links[First + Index];
	}
	return Links.Num();
}

void FMassDebugger::GetArchetypeEntityStats(const FMassArchetypeHandle& ArchetypeHandle, UE::Mass::Debug::FArchetypeStats& OutStats)
{
	const FMassArchetypeData& ArchetypeData = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(ArchetypeHandle);

	int32 NonEmptyChunkCount = 0;
	SIZE_T SparseElementsBookkeepingSize = 0;
	ArchetypeData.CountChunkAllocations(NonEmptyChunkCount, SparseElementsBookkeepingSize);

	OutStats.EntitiesCount = ArchetypeData.GetNumEntities();
	OutStats.EntitiesCountPerChunk = ArchetypeData.GetNumEntitiesPerChunk();
	OutStats.ChunksCount = ArchetypeData.GetChunkCount();
	OutStats.NonEmptyChunksCount = NonEmptyChunkCount;
	OutStats.ChunkMemorySize = ArchetypeData.GetChunkAllocSize();
	OutStats.AllocatedSize = ArchetypeData.CalculateAllocatedSize(NonEmptyChunkCount, SparseElementsBookkeepingSize);
	OutStats.BytesPerEntity = ArchetypeData.GetBytesPerEntity();
	OutStats.SparseElementsBookkeepingSize = SparseElementsBookkeepingSize;
	OutStats.PeakEntitiesCount = ArchetypeData.GetPeakEntityCount();
	OutStats.PeakChunksCount = ArchetypeData.GetPeakChunkCount();
	OutStats.DrainCount = ArchetypeData.GetDrainCount();
	OutStats.ReclaimCount = ArchetypeData.GetReclaimCount();

	const SIZE_T ActiveChunksMemorySize = ArchetypeData.GetChunkAllocSize() * NonEmptyChunkCount;
	OutStats.BookkeepingSize = OutStats.AllocatedSize - ActiveChunksMemorySize;
	const SIZE_T ActiveEntitiesMemorySize = ArchetypeData.GetBytesPerEntity() * ArchetypeData.GetNumEntities();
	OutStats.WastedEntityMemory = ActiveChunksMemorySize - ActiveEntitiesMemorySize;
}

void FMassDebugger::GetEntityStorageStats(const FMassEntityManager& EntityManager, UE::Mass::Debug::FEntityStorageStats& OutStats)
{
	const UE::Mass::FStorageType& EntityStorage = EntityManager.DebugGetEntityStorageInterface();

	const UE::Mass::IEntityStorageInterface::FDebugMemoryStats MemoryStats = EntityStorage.DebugGetMemoryStats();
	OutStats.AllocatedSize = MemoryStats.AllocatedSize;
	OutStats.BytesPerEntity = MemoryStats.BytesPerEntity;
	OutStats.SlotsCount = MemoryStats.SlotsCount;
	OutStats.FreeSlotsCount = MemoryStats.FreeSlotsCount;
	// The first slot ever allocated is reserved for the invalid entity index. It's never on the free list and never handed out.
	const int32 InvalidIndexSlotCount = OutStats.SlotsCount > 0 ? 1 : 0;
	OutStats.EntitiesCount = OutStats.SlotsCount - OutStats.FreeSlotsCount - InvalidIndexSlotCount;
	// More free slots than allocated ones means the free list holds duplicates, for instance from releasing a handle twice.
	if (!ensureMsgf(OutStats.EntitiesCount >= 0, TEXT("Entity storage reports %d free slots out of %d, so its free list holds duplicates.")
		, OutStats.FreeSlotsCount, OutStats.SlotsCount))
	{
		OutStats.FreeSlotsCount = OutStats.SlotsCount - InvalidIndexSlotCount;
		OutStats.EntitiesCount = 0;
	}

	// The storage doesn't track which entities are created, but every archetype counts the entities it hosts.
	int32 CreatedEntitiesCount = 0;
	for (const TPair<uint32, TArray<TSharedPtr<FMassArchetypeData>>>& HashAndArchetypes : EntityManager.FragmentHashToArchetypeMap)
	{
		for (const TSharedPtr<FMassArchetypeData>& Archetype : HashAndArchetypes.Value)
		{
			CreatedEntitiesCount += Archetype->GetNumEntities();
		}
	}
	// Clamped so the counts still add up after the free list was found to hold duplicates.
	OutStats.CreatedEntitiesCount = FMath::Min(CreatedEntitiesCount, OutStats.EntitiesCount);
	OutStats.ReservedEntitiesCount = OutStats.EntitiesCount - OutStats.CreatedEntitiesCount;

	const SIZE_T SlotsInUseOrFreeSize = OutStats.BytesPerEntity * (OutStats.EntitiesCount + OutStats.FreeSlotsCount);
	OutStats.BookkeepingSize = OutStats.AllocatedSize > SlotsInUseOrFreeSize ? OutStats.AllocatedSize - SlotsInUseOrFreeSize : 0;
}

bool FMassDebugger::GetElementStats(const FMassEntityManager& EntityManager, UE::Mass::Debug::FElementStats& OutStats)
{
	using namespace UE::Mass::Debug;

	OutStats = FElementStats();
	if (EntityManager.IsProcessing())
	{
		return false;
	}

	// returns null for a type that has been unloaded, and the next call for the same array invalidates the returned pointer
	auto FindOrAddStats = [](TMap<int32, int32>& StatsIndices, auto& StatsArray, const int32 TypeIndex) -> decltype(StatsArray.GetData())
	{
		if (const int32* ExistingIndex = StatsIndices.Find(TypeIndex))
		{
			return &StatsArray[*ExistingIndex];
		}
		const UScriptStruct* ElementType = FMassElementBitSet::GetTypeAtIndex(TypeIndex);
		if (ElementType == nullptr)
		{
			return nullptr;
		}
		StatsIndices.Add(TypeIndex, StatsArray.Num());
		auto& NewStats = StatsArray.AddDefaulted_GetRef();
		NewStats.ElementType = ElementType;
		return &NewStats;
	};

	// both keyed by the element type's index in FMassElementBitSet
	TMap<int32, int32> SparseStatsIndices;
	TMap<int32, int32> RegularStatsIndices;
	TMap<uint32, const FMassArchetypeData*> ArchetypesByCreatedVersion;
	ArchetypesByCreatedVersion.Reserve(EntityManager.AllArchetypes.Num());
	uint64 EarliestStartFrame = GFrameCounter;

	TMap<int32, int32> NumHoldersByTypeIndex;
	for (const TSharedPtr<FMassArchetypeData>& ArchetypePtr : EntityManager.AllArchetypes)
	{
		const FMassArchetypeData& Archetype = *ArchetypePtr;
		ArchetypesByCreatedVersion.Add(Archetype.CreatedArchetypeDataVersion, &Archetype);
		EarliestStartFrame = FMath::Min(EarliestStartFrame, Archetype.DebugElementStatsStartFrame);

		NumHoldersByTypeIndex.Reset();
		for (const FMassArchetypeChunk& Chunk : Archetype.Chunks)
		{
			if (Chunk.HasSparseElements())
			{
				const UE::Mass::FChunkSparseElements& ChunkSparseElements = Chunk.GetSparseElementsUnsafe();
				for (FMassElementBitSet::FIndexIterator It = ChunkSparseElements.GetSparseElementsPresent().GetIndexIterator(); It; ++It)
				{
					NumHoldersByTypeIndex.FindOrAdd(*It) += ChunkSparseElements.DebugGetNumEntitiesWithElement(*It);
				}
			}
		}
		// a type with churn here and no holder left still gets its archetype row
		for (const FMassArchetypeData::FDebugSparseElementChurn& Churn : Archetype.DebugSparseElementChurn)
		{
			NumHoldersByTypeIndex.FindOrAdd(Churn.TypeIndex);
		}

		for (const TPair<int32, int32>& NumHolders : NumHoldersByTypeIndex)
		{
			FSparseElementStats* TypeStats = FindOrAddStats(SparseStatsIndices, OutStats.SparseElements, NumHolders.Key);
			if (TypeStats == nullptr)
			{
				continue;
			}

			FSparseElementArchetypeStats& ArchetypeStats = TypeStats->Archetypes.AddDefaulted_GetRef();
			ArchetypeStats.Archetype = FMassArchetypeHelper::ArchetypeHandleFromData(ArchetypePtr);
			ArchetypeStats.NumHolders = NumHolders.Value;
			ArchetypeStats.NumEntities = Archetype.GetNumEntities();
			const FMassArchetypeData::FDebugSparseElementChurn* Churn = Archetype.DebugSparseElementChurn.FindByPredicate(
				[TypeIndex = NumHolders.Key](const FMassArchetypeData::FDebugSparseElementChurn& Entry)
				{
					return Entry.TypeIndex == TypeIndex;
				});
			if (Churn)
			{
				ArchetypeStats.NumAdds = Churn->NumAdds;
				ArchetypeStats.NumRemoves = Churn->NumRemoves;
				ArchetypeStats.NumCreationAdds = Churn->NumCreationAdds;
			}

			TypeStats->NumHolders += ArchetypeStats.NumHolders;
			TypeStats->NumAdds += ArchetypeStats.NumAdds;
			TypeStats->NumRemoves += ArchetypeStats.NumRemoves;
			TypeStats->NumCreationAdds += ArchetypeStats.NumCreationAdds;
		}
	}

	for (FSparseElementStats& TypeStats : OutStats.SparseElements)
	{
		// sparse tags have no pool in the storage
		if (UE::Mass::IsA<FMassTag>(TypeStats.ElementType) == false)
		{
			TypeStats.NumStoredInstances = EntityManager.SparseElementsStorage.GetNumElementsOfType(TypeStats.ElementType);
		}
	}

	for (const TSharedPtr<FMassArchetypeData>& SourcePtr : EntityManager.AllArchetypes)
	{
		const FMassArchetypeData& Source = *SourcePtr;
		for (const FMassArchetypeData::FDebugOutgoingMoves& Moves : Source.DebugOutgoingMoves)
		{
			const FMassArchetypeData* const* TargetPtr = ArchetypesByCreatedVersion.Find(Moves.TargetArchetypeDataVersion);
			if (TargetPtr == nullptr)
			{
				continue;
			}
			const FMassArchetypeData& Target = **TargetPtr;

			const FMassElementBitSet Gained = Target.CompositionBitSet - Source.CompositionBitSet;
			const FMassElementBitSet Lost = Source.CompositionBitSet - Target.CompositionBitSet;
			if (Gained.IsEmpty() && Lost.IsEmpty())
			{
				OutStats.NumEntitiesMovedWithoutCompositionChange += Moves.NumEntities;
				continue;
			}

			int32 NumDifferingTypes = 0;
			int32 LastDifferingTypeIndex = INDEX_NONE;
			for (FMassElementBitSet::FIndexIterator It = Gained.GetIndexIterator(); It; ++It)
			{
				++NumDifferingTypes;
				LastDifferingTypeIndex = *It;
				if (FRegularElementStats* TypeStats = FindOrAddStats(RegularStatsIndices, OutStats.RegularElements, *It))
				{
					TypeStats->NumEntitiesGained += Moves.NumEntities;
				}
			}
			for (FMassElementBitSet::FIndexIterator It = Lost.GetIndexIterator(); It; ++It)
			{
				++NumDifferingTypes;
				LastDifferingTypeIndex = *It;
				if (FRegularElementStats* TypeStats = FindOrAddStats(RegularStatsIndices, OutStats.RegularElements, *It))
				{
					TypeStats->NumEntitiesLost += Moves.NumEntities;
				}
			}
			if (NumDifferingTypes == 1)
			{
				if (FRegularElementStats* TypeStats = FindOrAddStats(RegularStatsIndices, OutStats.RegularElements, LastDifferingTypeIndex))
				{
					++TypeStats->NumArchetypePairsDifferingOnlyByElement;
				}
			}
		}
	}

	for (FRegularElementStats& TypeStats : OutStats.RegularElements)
	{
		for (const TSharedPtr<FMassArchetypeData>& ArchetypePtr : EntityManager.AllArchetypes)
		{
			if (ArchetypePtr->CompositionBitSet.Contains(TypeStats.ElementType))
			{
				TypeStats.NumHolders += ArchetypePtr->GetNumEntities();
			}
		}

		FMassElementBitSet ElementBitSet;
		ElementBitSet.AddAtIndex(FMassElementBitSet::GetTypeIndex(TypeStats.ElementType));
		TypeStats.bHasAddObservers = EntityManager.ObserverManager.HasObserversForBitSet(ElementBitSet, EMassObservedOperation::AddElement);
		TypeStats.bHasRemoveObservers = EntityManager.ObserverManager.HasObserversForBitSet(ElementBitSet, EMassObservedOperation::RemoveElement);
	}

	OutStats.SparseElements.Sort([](const FSparseElementStats& A, const FSparseElementStats& B)
		{
			const uint64 ChurnA = A.NumAdds + A.NumRemoves;
			const uint64 ChurnB = B.NumAdds + B.NumRemoves;
			return ChurnA != ChurnB ? ChurnA > ChurnB : A.ElementType->GetFName().LexicalLess(B.ElementType->GetFName());
		});
	OutStats.RegularElements.Sort([](const FRegularElementStats& A, const FRegularElementStats& B)
		{
			const uint64 ChurnA = A.NumEntitiesGained + A.NumEntitiesLost;
			const uint64 ChurnB = B.NumEntitiesGained + B.NumEntitiesLost;
			return ChurnA != ChurnB ? ChurnA > ChurnB : A.ElementType->GetFName().LexicalLess(B.ElementType->GetFName());
		});

	OutStats.NumFramesCovered = GFrameCounter - EarliestStartFrame;
	return true;
}

bool FMassDebugger::PrintElementStats(const FMassEntityManager& EntityManager, FOutputDevice& Ar)
{
	using namespace UE::Mass::Debug;

	FElementStats Stats;
	if (GetElementStats(EntityManager, Stats) == false)
	{
		Ar.Logf(TEXT("Mass element stats for %s: skipped, the entity manager is processing"), *EntityManager.DebugGetName());
		return false;
	}

	Ar.Logf(TEXT("Mass element stats for %s: framesCovered=%llu sparseTypes=%d regularTypes=%d"), *EntityManager.DebugGetName()
		, Stats.NumFramesCovered, Stats.SparseElements.Num(), Stats.RegularElements.Num());

	for (const FSparseElementStats& TypeStats : Stats.SparseElements)
	{
		const int32 NumFullyPopulatedArchetypes = IntCastChecked<int32>(Algo::CountIf(TypeStats.Archetypes
			, [](const FSparseElementArchetypeStats& ArchetypeStats)
			{
				return ArchetypeStats.IsFullyPopulated();
			}));
		Ar.Logf(TEXT("sparse %s: holders=%d adds=%llu removes=%llu creationAdds=%llu storedInstances=%u archetypes=%d fullyPopulatedArchetypes=%d")
			, *TypeStats.ElementType->GetName(), TypeStats.NumHolders, TypeStats.NumAdds, TypeStats.NumRemoves, TypeStats.NumCreationAdds
			, TypeStats.NumStoredInstances, TypeStats.Archetypes.Num(), NumFullyPopulatedArchetypes);

		for (const FSparseElementArchetypeStats& ArchetypeStats : TypeStats.Archetypes)
		{
			const double FillPercent = ArchetypeStats.NumEntities > 0
				? 100.0 * static_cast<double>(ArchetypeStats.NumHolders) / static_cast<double>(ArchetypeStats.NumEntities)
				: 0.0;
			Ar.Logf(TEXT("\tarchetype %s: holders=%d/%d fill=%.1f%%%s adds=%llu removes=%llu creationAdds=%llu")
				, *FMassArchetypeHelper::ArchetypeDataFromHandleChecked(ArchetypeStats.Archetype).GetCombinedDebugNamesAsString()
				, ArchetypeStats.NumHolders, ArchetypeStats.NumEntities, FillPercent
				, ArchetypeStats.IsFullyPopulated() ? TEXT(" fullyPopulated") : TEXT("")
				, ArchetypeStats.NumAdds, ArchetypeStats.NumRemoves, ArchetypeStats.NumCreationAdds);
		}
	}

	for (const FRegularElementStats& TypeStats : Stats.RegularElements)
	{
		Ar.Logf(TEXT("regular %s: holders=%d gained=%llu lost=%llu archetypePairsDifferingOnlyByElement=%d addObservers=%s removeObservers=%s")
			, *TypeStats.ElementType->GetName(), TypeStats.NumHolders, TypeStats.NumEntitiesGained, TypeStats.NumEntitiesLost
			, TypeStats.NumArchetypePairsDifferingOnlyByElement
			, TypeStats.bHasAddObservers ? TEXT("yes") : TEXT("no"), TypeStats.bHasRemoveObservers ? TEXT("yes") : TEXT("no"));
	}

	Ar.Logf(TEXT("moves without composition change: entities=%llu"), Stats.NumEntitiesMovedWithoutCompositionChange);
	if (Stats.SparseElements.Num() > 0)
	{
		Ar.Logf(TEXT("note: holders follow an entity to its current archetype, adds and removes stay with the archetype they happened in;"
			" compare them per type, not per archetype"));
	}
	return true;
}

bool FMassDebugger::ResetElementStats(FMassEntityManager& EntityManager)
{
	if (EntityManager.IsProcessing())
	{
		return false;
	}

	for (const TSharedPtr<FMassArchetypeData>& Archetype : EntityManager.AllArchetypes)
	{
		Archetype->DebugResetElementStats();
	}
	return true;
}

namespace UE::Mass::Debug::Private
{
	using FSharedFragmentTypeKey = TPair<const UScriptStruct*, bool>;
	using FSharedFragmentValueKey = TPair<const void*, bool>;

	static void PopulateArchetypeSharedFragmentStats(const FMassArchetypeHandle& ArchetypeHandle, const FMassArchetypeData& ArchetypeData
		, FSharedFragmentArchetypeStats& OutStats
		, const TFunctionRef<void(const UScriptStruct* /*ScriptStruct*/, const void* /*ValueMemory*/, bool /*bIsConst*/, int32 /*ChunkEntityCount*/)> OnChunkValue)
	{
		const FMassArchetypeHandle LocalArchetypeHandle = ArchetypeHandle;
		OutStats = FSharedFragmentArchetypeStats();

		if (!ArchetypeData.GetCompositionBitSet().HasAnySharedElements())
		{
			return;
		}

		TSet<uint32> SeenGroupHashes;
		TMap<FSharedFragmentTypeKey, TSet<const void*>> DistinctValuesByType;

		FMassDebugger::EnumerateChunks(ArchetypeData, [&OutStats, &SeenGroupHashes, &DistinctValuesByType, OnChunkValue](const FMassArchetypeChunk& Chunk)
			{
				const int32 ChunkEntities = Chunk.GetNumInstances();
				if (ChunkEntities <= 0)
				{
					return;
				}

				++OutStats.NumNonEmptyChunks;
				if (ChunkEntities == 1)
				{
					++OutStats.NumSingleEntityChunks;
				}

				const FMassArchetypeSharedFragmentValues& SharedValues = Chunk.GetSharedFragmentValues();
				SeenGroupHashes.Add(GetTypeHash(SharedValues));

				for (const FConstSharedStruct& SharedStruct : SharedValues.GetConstSharedFragments())
				{
					if (!SharedStruct.IsValid() || SharedStruct.IsNeutralized())
					{
						continue;
					}
					const UScriptStruct* ScriptStruct = SharedStruct.GetScriptStruct();
					const void* ValueMemory = SharedStruct.GetMemory();
					DistinctValuesByType.FindOrAdd(FSharedFragmentTypeKey(ScriptStruct, true)).Add(ValueMemory);
					OnChunkValue(ScriptStruct, ValueMemory, true, ChunkEntities);
				}

				for (const FSharedStruct& SharedStruct : SharedValues.GetSharedFragments())
				{
					if (!SharedStruct.IsValid() || SharedStruct.IsNeutralized())
					{
						continue;
					}
					const UScriptStruct* ScriptStruct = SharedStruct.GetScriptStruct();
					const void* ValueMemory = SharedStruct.GetMemory();
					DistinctValuesByType.FindOrAdd(FSharedFragmentTypeKey(ScriptStruct, false)).Add(ValueMemory);
					OnChunkValue(ScriptStruct, ValueMemory, false, ChunkEntities);
				}
			});

		if (OutStats.NumNonEmptyChunks == 0)
		{
			OutStats = FSharedFragmentArchetypeStats();
			return;
		}

		OutStats.Archetype = LocalArchetypeHandle;
		OutStats.NumEntities = ArchetypeData.GetNumEntities();
		OutStats.NumEntitiesPerChunk = ArchetypeData.GetNumEntitiesPerChunk();
		OutStats.NumChunks = ArchetypeData.GetChunkCount();
		OutStats.NumValuesGroups = SeenGroupHashes.Num();
		const SIZE_T ActiveChunksMemory = ArchetypeData.GetChunkAllocSize() * static_cast<SIZE_T>(OutStats.NumNonEmptyChunks);
		const SIZE_T ActiveEntitiesMemory = static_cast<SIZE_T>(ArchetypeData.GetBytesPerEntity()) * static_cast<SIZE_T>(FMath::Max(0, OutStats.NumEntities));
		OutStats.ActiveChunksMemoryBytes = ActiveChunksMemory;
		OutStats.WastedEntityMemoryBytes = ActiveChunksMemory > ActiveEntitiesMemory ? ActiveChunksMemory - ActiveEntitiesMemory : 0;

		const int64 ActiveCapacity = static_cast<int64>(OutStats.NumNonEmptyChunks) * static_cast<int64>(OutStats.NumEntitiesPerChunk);
		OutStats.ActiveChunkOccupancy = ActiveCapacity > 0
			? static_cast<float>(static_cast<double>(OutStats.NumEntities) / static_cast<double>(ActiveCapacity))
			: 0.0f;

		OutStats.FragmentCardinalities.Reserve(DistinctValuesByType.Num());
		for (const TPair<FSharedFragmentTypeKey, TSet<const void*>>& Pair : DistinctValuesByType)
		{
			FSharedFragmentArchetypeTypeCardinality& Cardinality = OutStats.FragmentCardinalities.AddDefaulted_GetRef();
			Cardinality.FragmentType = Pair.Key.Key;
			Cardinality.FragmentName = Pair.Key.Key->GetFName();
			Cardinality.bIsConst = Pair.Key.Value;
			Cardinality.NumDistinctValues = Pair.Value.Num();
		}

		OutStats.FragmentCardinalities.Sort([](const FSharedFragmentArchetypeTypeCardinality& A, const FSharedFragmentArchetypeTypeCardinality& B)
			{
				if (A.NumDistinctValues != B.NumDistinctValues)
				{
					return A.NumDistinctValues > B.NumDistinctValues;
				}
				if (A.FragmentName != B.FragmentName)
				{
					return A.FragmentName.LexicalLess(B.FragmentName);
				}
				return A.bIsConst && !B.bIsConst;
			});
	}
} // namespace UE::Mass::Debug::Private

void FMassDebugger::GetArchetypeSharedFragmentStats(const FMassArchetypeHandle& ArchetypeHandle, UE::Mass::Debug::FSharedFragmentArchetypeStats& OutStats)
{
	if (!ArchetypeHandle.IsValid())
	{
		OutStats = UE::Mass::Debug::FSharedFragmentArchetypeStats();
		return;
	}

	const FMassArchetypeData& ArchetypeData = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(ArchetypeHandle);
	UE::Mass::Debug::Private::PopulateArchetypeSharedFragmentStats(ArchetypeHandle, ArchetypeData, OutStats
		, [](const UScriptStruct*, const void*, bool, int32) {});
}

bool FMassDebugger::GetSharedFragmentStats(const FMassEntityManager& EntityManager, UE::Mass::Debug::FSharedFragmentStats& OutStats)
{
	using namespace UE::Mass::Debug;
	using namespace UE::Mass::Debug::Private;

	OutStats = FSharedFragmentStats();
	if (EntityManager.InitializationState != FMassEntityManager::EInitializationState::Initialized || EntityManager.IsProcessing())
	{
		return false;
	}

	OutStats.ConstSharedContainerAllocatedSize = EntityManager.ConstSharedFragmentsContainer.GetContainerOverheadAllocatedSize();
	OutStats.SharedContainerAllocatedSize = EntityManager.SharedFragmentsContainer.GetContainerOverheadAllocatedSize();

	struct FValueSlot
	{
		int32 TypeIndex = INDEX_NONE;
		int32 ValueIndex = INDEX_NONE;
		int32 LastArchetypeIndex = INDEX_NONE;
	};

	TMap<FSharedFragmentTypeKey, int32> TypeIndices;
	TMap<FSharedFragmentValueKey, FValueSlot> ValueSlots;

	auto FindOrAddTypeIndex = [&EntityManager, &OutStats, &TypeIndices](const UScriptStruct* const ScriptStruct, const bool bIsConst) -> int32
	{
		const FSharedFragmentTypeKey Key(ScriptStruct, bIsConst);
		if (const int32* ExistingIndex = TypeIndices.Find(Key))
		{
			return *ExistingIndex;
		}
		const int32 NewIndex = OutStats.Types.Num();
		TypeIndices.Add(Key, NewIndex);
		FSharedFragmentTypeStats& TypeStats = OutStats.Types.AddDefaulted_GetRef();
		TypeStats.FragmentType = ScriptStruct;
		TypeStats.bIsConst = bIsConst;
		TypeStats.StructSizeBytes = static_cast<SIZE_T>(FMath::Max(0, ScriptStruct->GetStructureSize()));
		TypeStats.TypeMapArrayBytes = bIsConst
			? EntityManager.ConstSharedFragmentsContainer.GetTypeArrayAllocatedSize(ScriptStruct)
			: EntityManager.SharedFragmentsContainer.GetTypeArrayAllocatedSize(ScriptStruct);
		return NewIndex;
	};

	auto FindOrAddValueSlot = [&OutStats, &ValueSlots, &FindOrAddTypeIndex](const UScriptStruct* const ScriptStruct, const void* const ValueMemory, const bool bIsConst, const bool bIsHostedInContainer) -> FValueSlot&
	{
		const FSharedFragmentValueKey Key(ValueMemory, bIsConst);
		if (FValueSlot* ExistingSlot = ValueSlots.Find(Key))
		{
			return *ExistingSlot;
		}

		const int32 TypeIndex = FindOrAddTypeIndex(ScriptStruct, bIsConst);
		FSharedFragmentTypeStats& TypeStats = OutStats.Types[TypeIndex];
		const int32 ValueIndex = TypeStats.Values.Num();

		FSharedFragmentValueStats& ValueStats = TypeStats.Values.AddDefaulted_GetRef();
		ValueStats.FragmentType = ScriptStruct;
		ValueStats.ValueIdentity = ValueMemory;
		ValueStats.bIsConst = bIsConst;
		ValueStats.bIsHostedInContainer = bIsHostedInContainer;
		ValueStats.StructSizeBytes = static_cast<SIZE_T>(FMath::Max(0, ScriptStruct->GetStructureSize()));
		ValueStats.EstimatedSizeBytes = FMassEntityManager::EstimateSharedStructAllocatedSize(ScriptStruct, ValueMemory);

		return ValueSlots.Add(Key, FValueSlot{ TypeIndex, ValueIndex, INDEX_NONE });
	};

	for (const FConstSharedStruct& Instance : EntityManager.ConstSharedFragmentsContainer.GetAllInstances())
	{
		if (!Instance.IsValid())
		{
			continue;
		}
		if (Instance.IsNeutralized())
		{
			++OutStats.NumNeutralizedConstValues;
			OutStats.ConstSharedContainerAllocatedSize += FMassEntityManager::EstimateSharedStructAllocatedSize(
				Instance.GetScriptStruct(), Instance.GetMemory(), /*bIncludeDynamicMemory=*/false);
			continue;
		}
		const FValueSlot& Slot = FindOrAddValueSlot(Instance.GetScriptStruct(), Instance.GetMemory(), /*bIsConst=*/true, /*bIsHostedInContainer=*/true);
		OutStats.ConstSharedContainerAllocatedSize += OutStats.Types[Slot.TypeIndex].Values[Slot.ValueIndex].EstimatedSizeBytes;
	}

	for (const FSharedStruct& Instance : EntityManager.SharedFragmentsContainer.GetAllInstances())
	{
		if (!Instance.IsValid())
		{
			continue;
		}
		if (Instance.IsNeutralized())
		{
			++OutStats.NumNeutralizedSharedValues;
			OutStats.SharedContainerAllocatedSize += FMassEntityManager::EstimateSharedStructAllocatedSize(
				Instance.GetScriptStruct(), Instance.GetMemory(), /*bIncludeDynamicMemory=*/false);
			continue;
		}
		const FValueSlot& Slot = FindOrAddValueSlot(Instance.GetScriptStruct(), Instance.GetMemory(), /*bIsConst=*/false, /*bIsHostedInContainer=*/true);
		OutStats.SharedContainerAllocatedSize += OutStats.Types[Slot.TypeIndex].Values[Slot.ValueIndex].EstimatedSizeBytes;
	}

	for (int32 ArchetypeIndex = 0; ArchetypeIndex < EntityManager.AllArchetypes.Num(); ++ArchetypeIndex)
	{
		const TSharedPtr<FMassArchetypeData>& ArchetypePtr = EntityManager.AllArchetypes[ArchetypeIndex];
		if (!ArchetypePtr.IsValid() || ArchetypePtr->IsRetired() || !ArchetypePtr->GetCompositionBitSet().HasAnySharedElements())
		{
			continue;
		}

		FSharedFragmentArchetypeStats ArchetypeStats;
		PopulateArchetypeSharedFragmentStats(FMassArchetypeHelper::ArchetypeHandleFromData(ArchetypePtr), *ArchetypePtr, ArchetypeStats
			, [&OutStats, &FindOrAddValueSlot, ArchetypeIndex](const UScriptStruct* const ScriptStruct, const void* const ValueMemory, const bool bIsConst, const int32 ChunkEntities)
			{
				FValueSlot& Slot = FindOrAddValueSlot(ScriptStruct, ValueMemory, bIsConst, /*bIsHostedInContainer=*/false);
				FSharedFragmentValueStats& ValueStats = OutStats.Types[Slot.TypeIndex].Values[Slot.ValueIndex];
				ValueStats.NumEntities += ChunkEntities;
				++ValueStats.NumChunks;
				if (Slot.LastArchetypeIndex != ArchetypeIndex)
				{
					Slot.LastArchetypeIndex = ArchetypeIndex;
					++ValueStats.NumArchetypes;
				}
			});

		if (ArchetypeStats.NumNonEmptyChunks > 0)
		{
			OutStats.Archetypes.Add(MoveTemp(ArchetypeStats));
		}
	}

	for (FSharedFragmentTypeStats& TypeStats : OutStats.Types)
	{
		TypeStats.NumValues = TypeStats.Values.Num();
		int32 ActiveValuesCount = 0;
		int32 MinEntities = MAX_int32;
		int32 MaxEntities = 0;

		for (const FSharedFragmentValueStats& ValueStats : TypeStats.Values)
		{
			TypeStats.TotalEstimatedValueBytes += ValueStats.EstimatedSizeBytes;
			TypeStats.NumEntities += ValueStats.NumEntities;
			TypeStats.NumChunks += ValueStats.NumChunks;

			if (ValueStats.NumEntities == 0)
			{
				++TypeStats.NumUnusedValues;
			}
			else
			{
				++ActiveValuesCount;
				if (ValueStats.NumEntities == 1)
				{
					++TypeStats.NumSingleEntityValues;
				}
				MinEntities = FMath::Min(MinEntities, ValueStats.NumEntities);
				MaxEntities = FMath::Max(MaxEntities, ValueStats.NumEntities);
			}
		}

		if (ActiveValuesCount > 0)
		{
			TypeStats.MinEntitiesPerActiveValue = MinEntities;
			TypeStats.MaxEntitiesPerActiveValue = MaxEntities;
			TypeStats.AvgEntitiesPerActiveValue = static_cast<float>(static_cast<double>(TypeStats.NumEntities) / static_cast<double>(ActiveValuesCount));
			TypeStats.AvgChunksPerActiveValue = static_cast<float>(static_cast<double>(TypeStats.NumChunks) / static_cast<double>(ActiveValuesCount));
		}

		TypeStats.Values.Sort([](const FSharedFragmentValueStats& A, const FSharedFragmentValueStats& B)
			{
				if (A.NumEntities != B.NumEntities)
				{
					return A.NumEntities < B.NumEntities;
				}
				if (A.EstimatedSizeBytes != B.EstimatedSizeBytes)
				{
					return A.EstimatedSizeBytes > B.EstimatedSizeBytes;
				}
				return A.ValueIdentity < B.ValueIdentity;
			});
	}

	OutStats.Types.Sort([](const FSharedFragmentTypeStats& A, const FSharedFragmentTypeStats& B)
		{
			const int32 FragmentedA = A.NumSingleEntityValues + A.NumUnusedValues;
			const int32 FragmentedB = B.NumSingleEntityValues + B.NumUnusedValues;
			if (FragmentedA != FragmentedB)
			{
				return FragmentedA > FragmentedB;
			}
			if (A.NumValues != B.NumValues)
			{
				return A.NumValues > B.NumValues;
			}
			if (A.TotalEstimatedValueBytes != B.TotalEstimatedValueBytes)
			{
				return A.TotalEstimatedValueBytes > B.TotalEstimatedValueBytes;
			}
			const FName NameA = A.FragmentType->GetFName();
			const FName NameB = B.FragmentType->GetFName();
			if (NameA != NameB)
			{
				return NameA.LexicalLess(NameB);
			}
			return A.bIsConst && !B.bIsConst;
		});

	OutStats.Archetypes.Sort([](const FSharedFragmentArchetypeStats& A, const FSharedFragmentArchetypeStats& B)
		{
			if (A.WastedEntityMemoryBytes != B.WastedEntityMemoryBytes)
			{
				return A.WastedEntityMemoryBytes > B.WastedEntityMemoryBytes;
			}
			if (A.NumSingleEntityChunks != B.NumSingleEntityChunks)
			{
				return A.NumSingleEntityChunks > B.NumSingleEntityChunks;
			}
			return A.NumValuesGroups > B.NumValuesGroups;
		});

	return true;
}

bool FMassDebugger::PrintSharedFragmentStats(const FMassEntityManager& EntityManager, FOutputDevice& Ar)
{
	using namespace UE::Mass::Debug;

	FSharedFragmentStats Stats;
	if (!GetSharedFragmentStats(EntityManager, Stats))
	{
		const TCHAR* Reason = EntityManager.IsProcessing()
			? TEXT("the entity manager is processing")
			: TEXT("the entity manager is not initialized");
		Ar.Logf(TEXT("Mass shared fragment stats for %s: skipped, %s"), *EntityManager.DebugGetName(), Reason);
		return false;
	}

	const int32 LowFanoutMaxEntities = FMath::Max(1, SharedFragmentLowFanoutThreshold);
	const SIZE_T OversizedMinBytes = static_cast<SIZE_T>(FMath::Max(0, SharedFragmentOversizedBytesThreshold));
	const int32 MaxValuesPerType = FMath::Max(0, SharedFragmentMaxValuesPerType);

	Ar.Logf(TEXT("Mass shared fragment stats for %s: constContainerBytes=%llu sharedContainerBytes=%llu types=%d archetypes=%d neutralizedConst=%d neutralizedShared=%d")
		, *EntityManager.DebugGetName()
		, static_cast<uint64>(Stats.ConstSharedContainerAllocatedSize)
		, static_cast<uint64>(Stats.SharedContainerAllocatedSize)
		, Stats.Types.Num()
		, Stats.Archetypes.Num()
		, Stats.NumNeutralizedConstValues
		, Stats.NumNeutralizedSharedValues);

	for (const FSharedFragmentTypeStats& TypeStats : Stats.Types)
	{
		const int32 LowFanoutCount = TypeStats.CountLowFanoutValues(LowFanoutMaxEntities);
		const int32 OversizedLowFanoutCount = TypeStats.CountOversizedLowFanoutValues(OversizedMinBytes, LowFanoutMaxEntities);
		const TCHAR* RoleLabel = TypeStats.bIsConst ? TEXT("constShared") : TEXT("shared");

		TStringBuilder<64> Flags;
		if (OversizedLowFanoutCount > 0)
		{
			Flags.Append(TEXT(" [OVERSIZED_LOW_FANOUT]"));
		}
		if (LowFanoutCount > 0 && TypeStats.NumValues > 1)
		{
			Flags.Append(TEXT(" [LOW_FANOUT]"));
		}
		if (TypeStats.NumUnusedValues > 0)
		{
			Flags.Append(TEXT(" [HAS_UNUSED]"));
		}

		Ar.Logf(TEXT("%s %s: values=%d unused=%d singleEntity=%d lowFanout=%d oversizedLowFanout=%d entities=%d chunks=%d entitiesPerActiveValue=%d/%.1f/%d chunksPerActiveValue=%.1f structBytes=%llu totalBytes=%llu%s")
			, RoleLabel
			, *GetNameSafe(TypeStats.FragmentType)
			, TypeStats.NumValues
			, TypeStats.NumUnusedValues
			, TypeStats.NumSingleEntityValues
			, LowFanoutCount
			, OversizedLowFanoutCount
			, TypeStats.NumEntities
			, TypeStats.NumChunks
			, TypeStats.MinEntitiesPerActiveValue
			, TypeStats.AvgEntitiesPerActiveValue
			, TypeStats.MaxEntitiesPerActiveValue
			, TypeStats.AvgChunksPerActiveValue
			, static_cast<uint64>(TypeStats.StructSizeBytes)
			, static_cast<uint64>(TypeStats.TotalEstimatedValueBytes)
			, Flags.ToString());

		int32 PrintedValues = 0;
		int32 TotalFlaggedValues = 0;
		auto VisitFlaggedValue = [&Ar, &PrintedValues, &TotalFlaggedValues, MaxValuesPerType, LowFanoutMaxEntities, OversizedMinBytes](const FSharedFragmentValueStats& ValueStats)
		{
			const bool bUnused = ValueStats.IsUnused();
			const bool bLowFanout = ValueStats.IsLowFanout(LowFanoutMaxEntities);
			const bool bOversized = ValueStats.IsOversizedLowFanout(OversizedMinBytes, LowFanoutMaxEntities);
			if (!bUnused && !bLowFanout && !bOversized)
			{
				return;
			}

			++TotalFlaggedValues;
			if (PrintedValues >= MaxValuesPerType)
			{
				return;
			}

			TStringBuilder<64> ValueFlags;
			if (bUnused)
			{
				ValueFlags.Append(TEXT(" [UNUSED]"));
			}
			if (bOversized)
			{
				ValueFlags.Append(TEXT(" [OVERSIZED_LOW_FANOUT]"));
			}
			else if (bLowFanout)
			{
				ValueFlags.Append(TEXT(" [LOW_FANOUT]"));
			}

			Ar.Logf(TEXT("\tvalue @%p: entities=%d chunks=%d archetypes=%d sizeBytes=%llu hosted=%s%s")
				, ValueStats.ValueIdentity
				, ValueStats.NumEntities
				, ValueStats.NumChunks
				, ValueStats.NumArchetypes
				, static_cast<uint64>(ValueStats.EstimatedSizeBytes)
				, ValueStats.bIsHostedInContainer ? TEXT("yes") : TEXT("no")
				, ValueFlags.ToString());
			++PrintedValues;
		};

		// Prioritize active flagged values ahead of unused entries so chunk-splitting values are not crowded out by the cap.
		for (const FSharedFragmentValueStats& ValueStats : TypeStats.Values)
		{
			if (!ValueStats.IsUnused())
			{
				VisitFlaggedValue(ValueStats);
			}
		}
		for (const FSharedFragmentValueStats& ValueStats : TypeStats.Values)
		{
			if (ValueStats.IsUnused())
			{
				VisitFlaggedValue(ValueStats);
			}
		}

		if (TotalFlaggedValues > PrintedValues)
		{
			Ar.Logf(TEXT("\t... %d more flagged value(s) omitted (mass.debug.SharedFragmentMaxValuesPerType=%d)")
				, TotalFlaggedValues - PrintedValues
				, MaxValuesPerType);
		}
	}

	for (const FSharedFragmentArchetypeStats& ArchetypeStats : Stats.Archetypes)
	{
		TStringBuilder<256> CardinalitySummary;
		for (int32 CardinalityIndex = 0; CardinalityIndex < ArchetypeStats.FragmentCardinalities.Num(); ++CardinalityIndex)
		{
			if (CardinalityIndex > 0)
			{
				CardinalitySummary.Append(TEXT(", "));
			}
			const FSharedFragmentArchetypeTypeCardinality& Cardinality = ArchetypeStats.FragmentCardinalities[CardinalityIndex];
			Cardinality.FragmentName.AppendString(CardinalitySummary);
			CardinalitySummary.Appendf(TEXT("=%d"), Cardinality.NumDistinctValues);
		}

		const FString ArchetypeName = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(ArchetypeStats.Archetype).GetCombinedDebugNamesAsString();
		const uint32 CompositionHash = FMassDebugger::GetArchetypeComposition(ArchetypeStats.Archetype).CalculateHash();
		const FString CompositionHashStr = BytesToHexLower(reinterpret_cast<const uint8*>(&CompositionHash), sizeof(CompositionHash));
		const FString ArchetypeLabel = ArchetypeName.IsEmpty()
			? FString::Printf(TEXT("[%s]"), *CompositionHashStr)
			: FString::Printf(TEXT("%s [%s]"), *ArchetypeName, *CompositionHashStr);

		Ar.Logf(TEXT("archetype %s: entities=%d chunks=%d/%d cap=%d activeOccupancy=%.1f%% groups=%d singleEntityChunks=%d wastedBytes=%llu cardinalities=[%s]")
			, *ArchetypeLabel
			, ArchetypeStats.NumEntities
			, ArchetypeStats.NumNonEmptyChunks
			, ArchetypeStats.NumChunks
			, ArchetypeStats.NumEntitiesPerChunk
			, ArchetypeStats.ActiveChunkOccupancy * 100.0f
			, ArchetypeStats.NumValuesGroups
			, ArchetypeStats.NumSingleEntityChunks
			, static_cast<uint64>(ArchetypeStats.WastedEntityMemoryBytes)
			, CardinalitySummary.ToString());
	}

	return true;
}

const TConstArrayView<FName> FMassDebugger::GetArchetypeDebugNames(const FMassArchetypeHandle& ArchetypeHandle)
{
	const FMassArchetypeData& ArchetypeData = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(ArchetypeHandle);
	return ArchetypeData.GetDebugNames();
}

TArray<FMassEntityHandle> FMassDebugger::GetEntitiesOfArchetype(const FMassArchetypeHandle& ArchetypeHandle)
{
	TArray<FMassEntityHandle> EntitiesOfArchetype;
	FMassArchetypeData& ArchetypeData = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(ArchetypeHandle);
	EntitiesOfArchetype.Reserve(ArchetypeData.GetNumEntities());
	for (FMassArchetypeChunk& Chunk : ArchetypeData.Chunks)
	{
		TArrayView<FMassEntityHandle> EntityListView = TArrayView<FMassEntityHandle>(&Chunk.GetEntityArrayElementRef(ArchetypeData.EntityListOffsetWithinChunk, 0), Chunk.GetNumInstances());
		EntitiesOfArchetype.Append(EntityListView);
	}
	return EntitiesOfArchetype;
}

TConstArrayView<UMassCompositeProcessor::FDependencyNode> FMassDebugger::GetProcessingGraph(const UMassCompositeProcessor& GraphOwner)
{
	return GraphOwner.FlatProcessingGraph;
}

TConstArrayView<TObjectPtr<UMassProcessor>> FMassDebugger::GetHostedProcessors(const UMassCompositeProcessor& GraphOwner)
{
	return GraphOwner.ChildPipeline.GetProcessors();
}

FString FMassDebugger::GetRequirementsDescription(const FMassFragmentRequirements& Requirements)
{
	TStringBuilder<256> StringBuilder;
	StringBuilder.Append(TEXT("<"));

	bool bNeedsComma = false;
	for (const FMassFragmentRequirementDescription& Requirement : Requirements.FragmentRequirements)
	{
		if (bNeedsComma)
		{
			StringBuilder.Append(TEXT(","));
		}
		StringBuilder.Append(*FMassDebugger::GetSingleRequirementDescription(Requirement));
		bNeedsComma = true;
	}

	StringBuilder.Append(TEXT(">"));
	return StringBuilder.ToString();
}

FString FMassDebugger::GetArchetypeRequirementCompatibilityDescription(const FMassFragmentRequirements& Requirements, const FMassArchetypeHandle& ArchetypeHandle)
{
	if (ArchetypeHandle.IsValid() == false)
	{
		return TEXT("Invalid");
	}

	const FMassArchetypeData& ArchetypeData = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(ArchetypeHandle);
	return FMassDebugger::GetArchetypeRequirementCompatibilityDescription(Requirements, ArchetypeData.GetCompositionBitSet());
}

FString FMassDebugger::GetArchetypeRequirementCompatibilityDescription(const FMassFragmentRequirements& Requirements, const FMassElementBitSet& ArchetypeCompositionBitSet)
{
	FStringOutputDevice OutDescription;

	FMassFragmentBitSet FragmentBitSet = ArchetypeCompositionBitSet.Get<FMassFragmentBitSet>();
	FMassTagBitSet TagBitSet = ArchetypeCompositionBitSet.Get<FMassTagBitSet>();
	FMassChunkFragmentBitSet ChunkFragmentBitSet = ArchetypeCompositionBitSet.Get<FMassChunkFragmentBitSet>();
	FMassSharedFragmentBitSet SharedFragmentBitSet = ArchetypeCompositionBitSet.Get<FMassSharedFragmentBitSet>();
	FMassConstSharedFragmentBitSet ConstSharedFragmentBitSet = ArchetypeCompositionBitSet.Get<FMassConstSharedFragmentBitSet>();

	if (Requirements.HasNegativeRequirements())
	{
		if (FragmentBitSet.HasNone(Requirements.RequiredNoneFragments) == false)
		{
			// has some of the fragments required absent
			OutDescription += TEXT("\nHas fragments required absent: ");
			(Requirements.RequiredNoneFragments & FragmentBitSet).DebugGetStringDesc(OutDescription);
		}

		if (TagBitSet.HasNone(Requirements.RequiredNoneTags) == false)
		{
			// has some of the tags required absent
			OutDescription += TEXT("\nHas tags required absent: ");
			(Requirements.RequiredNoneTags & TagBitSet).DebugGetStringDesc(OutDescription);
		}

		if (ChunkFragmentBitSet.HasNone(Requirements.RequiredNoneChunkFragments) == false)
		{
			// has some of the chunk fragments required absent
			OutDescription += TEXT("\nHas chunk fragments required absent: ");
			(Requirements.RequiredNoneChunkFragments & ChunkFragmentBitSet).DebugGetStringDesc(OutDescription);
		}

		if (SharedFragmentBitSet.HasNone(Requirements.RequiredNoneSharedFragments) == false)
		{
			// has some of the chunk fragments required absent
			OutDescription += TEXT("\nHas shared fragments required absent: ");
			(Requirements.RequiredNoneSharedFragments & SharedFragmentBitSet).DebugGetStringDesc(OutDescription);
		}

		if (ConstSharedFragmentBitSet.HasNone(Requirements.RequiredNoneConstSharedFragments) == false)
		{
			// has some of the chunk fragments required absent
			OutDescription += TEXT("\nHas const shared fragments required absent: ");
			(Requirements.RequiredNoneConstSharedFragments & ConstSharedFragmentBitSet).DebugGetStringDesc(OutDescription);
		}
	}

	// if we have regular (i.e. non-optional) positive requirements then these are the determining factor, we don't check optionals
	if (Requirements.HasPositiveRequirements())
	{
		if (FragmentBitSet.HasAll(Requirements.RequiredAllFragments) == false)
		{
			// missing one of the strictly required fragments
			OutDescription += TEXT("\nMissing required fragments: ");
			(Requirements.RequiredAllFragments - FragmentBitSet).DebugGetStringDesc(OutDescription);
		}

		if (Requirements.RequiredAnyFragments.IsEmpty() == false && FragmentBitSet.HasAny(Requirements.RequiredAnyFragments) == false)
		{
			// missing all of the "any" fragments
			OutDescription += TEXT("\nMissing all \'any\' fragments: ");
			Requirements.RequiredAnyFragments.DebugGetStringDesc(OutDescription);
		}

		if (TagBitSet.HasAll(Requirements.RequiredAllTags) == false)
		{
			// missing one of the strictly required tags
			OutDescription += TEXT("\nMissing required tags: ");
			(Requirements.RequiredAllTags - TagBitSet).DebugGetStringDesc(OutDescription);
		}

		if (Requirements.RequiredAnyTags.IsEmpty() == false && TagBitSet.HasAny(Requirements.RequiredAnyTags) == false)
		{
			// missing all of the "any" tags
			OutDescription += TEXT("\nMissing all \'any\' tags: ");
			Requirements.RequiredAnyTags.DebugGetStringDesc(OutDescription);
		}

		if (ChunkFragmentBitSet.HasAll(Requirements.RequiredAllChunkFragments) == false)
		{
			// missing one of the strictly required chunk fragments
			OutDescription += TEXT("\nMissing required chunk fragments: ");
			(Requirements.RequiredAllChunkFragments - ChunkFragmentBitSet).DebugGetStringDesc(OutDescription);
		}

		if (SharedFragmentBitSet.HasAll(Requirements.RequiredAllSharedFragments) == false)
		{
			// missing one of the strictly required Shared fragments
			OutDescription += TEXT("\nMissing required Shared fragments: ");
			(Requirements.RequiredAllSharedFragments - SharedFragmentBitSet).DebugGetStringDesc(OutDescription);
		}

		if (ConstSharedFragmentBitSet.HasAll(Requirements.RequiredAllConstSharedFragments) == false)
		{
			// missing one of the strictly required Shared fragments
			OutDescription += TEXT("\nMissing required Const Shared fragments: ");
			(Requirements.RequiredAllConstSharedFragments - ConstSharedFragmentBitSet).DebugGetStringDesc(OutDescription);
		}
	}
	// else we check if there are any optionals and if so test them
	else if (Requirements.HasOptionalRequirements() && (Requirements.DoesMatchAnyOptionals(ArchetypeCompositionBitSet) == false))
	{
		// we report that none of the optionals has been met
		OutDescription += TEXT("\nNone of the optionals were safisfied while not having other positive hard requirements: ");

		Requirements.RequiredOptionalTags.DebugGetStringDesc(OutDescription);
		Requirements.RequiredOptionalFragments.DebugGetStringDesc(OutDescription);
		Requirements.RequiredOptionalChunkFragments.DebugGetStringDesc(OutDescription);
		Requirements.RequiredOptionalSharedFragments.DebugGetStringDesc(OutDescription);
		Requirements.RequiredOptionalConstSharedFragments.DebugGetStringDesc(OutDescription);
	}

	return OutDescription.Len() > 0 ? static_cast<FString>(OutDescription) : TEXT("Match");
}

FString FMassDebugger::GetSingleRequirementDescription(const FMassFragmentRequirementDescription& Requirement)
{
	return FString::Printf(TEXT("%s%s[%s]"), Requirement.IsOptional() ? TEXT("?") : (Requirement.Presence == EMassFragmentPresence::None ? TEXT("-") : TEXT("+"))
		, *GetNameSafe(Requirement.StructType), *UE::Mass::Debug::DebugGetFragmentAccessString(Requirement.AccessMode));
}

void FMassDebugger::OutputArchetypeDescription(FOutputDevice& Ar, const FMassArchetypeHandle& ArchetypeHandle)
{
	Ar.Logf(TEXT("%s"), ArchetypeHandle.IsValid() ? *FMassArchetypeHelper::ArchetypeDataFromHandleChecked(ArchetypeHandle).DebugGetDescription() : TEXT("INVALID"));
}

void FMassDebugger::OutputEntityDescription(FOutputDevice& Ar, const FMassEntityManager& EntityManager, const int32 EntityIndex, const TCHAR* InPrefix)
{
	if (EntityIndex >= EntityManager.DebugGetEntityStorageInterface().Num())
	{
		Ar.Logf(ELogVerbosity::Log, TEXT("Unable to list fragments values for out of range index in EntityManager owned by %s"), *GetPathNameSafe(EntityManager.GetOwner()));
		return;
	}

	if (!EntityManager.DebugGetEntityStorageInterface().IsValid(EntityIndex))
	{
		Ar.Logf(ELogVerbosity::Log, TEXT("Unable to list fragments values for invalid entity in EntityManager owned by %s"), *GetPathNameSafe(EntityManager.GetOwner()));
	}

	FMassEntityHandle Entity;
	Entity.Index = EntityIndex;
	Entity.SerialNumber = EntityManager.DebugGetEntityStorageInterface().GetSerialNumber(EntityIndex);
	OutputEntityDescription(Ar, EntityManager, Entity, InPrefix);
}

void FMassDebugger::OutputEntityDescription(FOutputDevice& Ar, const FMassEntityManager& EntityManager, const FMassEntityHandle Entity, const TCHAR* InPrefix)
{
	if (!EntityManager.IsEntityActive(Entity))
	{
		Ar.Logf(ELogVerbosity::Log, TEXT("Unable to list fragments values for invalid entity in EntityManager owned by %s"), *GetPathNameSafe(EntityManager.GetOwner()));
	}

	Ar.Logf(ELogVerbosity::Log, TEXT("Listing fragments values for Entity[%s] in EntityManager owned by %s"), *Entity.DebugGetDescription(), *GetPathNameSafe(EntityManager.GetOwner()));

	FMassArchetypeData* Archetype = EntityManager.DebugGetEntityStorageInterface().GetArchetypeAsShared(Entity.Index).Get();
	if (Archetype == nullptr)
	{
		Ar.Logf(ELogVerbosity::Log, TEXT("Unable to list fragments values for invalid entity in EntityManager owned by %s"), *GetPathNameSafe(EntityManager.GetOwner()));
	}
	else
	{
		Archetype->DebugPrintEntity(Entity, Ar, InPrefix);
	}
}

void FMassDebugger::SelectEntity(const FMassEntityManager& EntityManager, const FMassEntityHandle EntityHandle)
{
	if (EntityManager.IsEntityValid(EntityHandle))
	{
		UE::Mass::Debug::SetDebugEntityRange(EntityHandle.Index, EntityHandle.Index);

		GetActiveEnvironmentChecked(EntityManager).SelectedEntity = EntityHandle;

		OnEntitySelectedDelegate.Broadcast(EntityManager, EntityHandle);
	}
}

FMassEntityHandle FMassDebugger::GetSelectedEntity(const FMassEntityManager& EntityManager)
{
	return GetActiveEnvironmentChecked(EntityManager).SelectedEntity;
}

void FMassDebugger::HighlightEntity(const FMassEntityManager& EntityManager, const FMassEntityHandle EntityHandle)
{
	if (FEnvironment* ActiveEnvironment = GetActiveEnvironment(EntityManager))
	{
		ActiveEnvironment->HighlightedEntity = EntityHandle;
	}
}

FMassEntityHandle FMassDebugger::GetHighlightedEntity(const FMassEntityManager& EntityManager)
{
	if (FEnvironment* ActiveEnvironment = GetActiveEnvironment(EntityManager))
	{
		return ActiveEnvironment->HighlightedEntity;
	}
	return FMassEntityHandle();
}

bool FMassDebugger::IsEntityManagerInitialized(const FMassEntityManager& EntityManager)
{
	return EntityManager.InitializationState == FMassEntityManager::EInitializationState::Initialized;
}

TArray<TSharedPtr<const FMassEntityManager>> FMassDebugger::GetActiveEntityManagers()
{
	TArray<TSharedPtr<const FMassEntityManager>> Managers;
	FMassEntityManager::ForEachInitializedEntityManager([&Managers](FMassEntityManager& Manager)
	{
		// Safe because ForEachInitializedEntityManager only passes managers it has pinned
		Managers.Add(Manager.AsShared());
	});
	return Managers;
}

int32 FMassDebugger::RegisterEntityManager(FMassEntityManager& EntityManager)
{
	int32 EnvironmentIndex = INDEX_NONE;
	bool bAddedEnvironment = false;
	{
		UE::TScopeLock ScopeLock(EntityManagerRegistrationLock);
		EnvironmentIndex = ActiveEnvironments.IndexOfByPredicate([&EntityManager](const FEnvironment& Element)
		{
			return Element.EntityManager.HasSameObject(&EntityManager);
		});
		if (EnvironmentIndex == INDEX_NONE)
		{
			EnvironmentIndex = ActiveEnvironments.Emplace(EntityManager);
			bAddedEnvironment = true;
		}
	}
	if (bAddedEnvironment)
	{
		OnEntityManagerInitialized.Broadcast(EntityManager);
	}
	return EnvironmentIndex;
}

void FMassDebugger::UnregisterEntityManager(FMassEntityManager& EntityManager)
{
	if (EntityManager.DoesSharedInstanceExist())
	{
		UE::TScopeLock ScopeLock(EntityManagerRegistrationLock);
		const int32 Index = ActiveEnvironments.IndexOfByPredicate([WeakManager = EntityManager.AsWeak()](const FEnvironment& Element)
		{
			return Element.EntityManager == WeakManager;
		});
		if (Index != INDEX_NONE)
		{
			ActiveEnvironments.RemoveAt(Index, EAllowShrinking::No);
		}
	}
	else
	{
		UE::TScopeLock ScopeLock(EntityManagerRegistrationLock);
		ActiveEnvironments.RemoveAll([](const FEnvironment& Item)
			{
				return Item.IsValid() == false;
			});
	}
	OnEntityManagerDeinitialized.Broadcast(EntityManager);
}

void FMassDebugger::RegisterProcessorDataProvider(FName ProviderName, const TSharedRef<FMassEntityManager>& EntityManager, const UE::Mass::Debug::FProcessorProviderFunction& ProviderFunction)
{
	int32 Index;
	bool bAddedEnvironment = false;
	{
		UE::TScopeLock ScopeLock(EntityManagerRegistrationLock);
		Index = ActiveEnvironments.IndexOfByPredicate([WeakEntityManager = EntityManager->AsWeak()](const FEnvironment& Element)
		{
			return Element.EntityManager == WeakEntityManager;
		});

		if (Index == INDEX_NONE)
		{
			Index = ActiveEnvironments.Emplace(*EntityManager);
			bAddedEnvironment = true;
		}

		ActiveEnvironments[Index].ProcessorProviders.FindOrAdd(ProviderName, ProviderFunction);
	}
	if (bAddedEnvironment)
	{
		OnEntityManagerInitialized.Broadcast(*EntityManager);
	}
	OnProcessorProviderRegistered.Broadcast(ActiveEnvironments[Index]);
}

FMassDebugger::FEnvironment* FMassDebugger::FindEnvironmentForEntityManager(const FMassEntityManager& EntityManager)
{
	for (FMassDebugger::FEnvironment& Environment : ActiveEnvironments)
	{
		if (Environment.EntityManager.HasSameObject(&EntityManager))
		{
			return &Environment;
		}
	}
	return nullptr;
}

bool FMassDebugger::DoesArchetypeMatchRequirements(const FMassArchetypeHandle& ArchetypeHandle, const FMassFragmentRequirements& Requirements, FOutputDevice& OutputDevice)
{
	if (const FMassArchetypeData* Archetype = FMassArchetypeHelper::ArchetypeDataFromHandle(ArchetypeHandle))
	{
		return FMassArchetypeHelper::DoesArchetypeMatchRequirements(*Archetype, Requirements, /*bBailOutOnFirstFail=*/false, &OutputDevice);
	}
	return false;
}

UE::Mass::Debug::FBreakpointHandle FMassDebugger::ShouldProcessorBreak(const FMassEntityManager& EntityManager, const UMassProcessor* Processor, FMassEntityHandle Entity)
{
	if (LIKELY(!UE::Mass::Debug::FBreakpoint::HasBreakpoint()))
	{
		return UE::Mass::Debug::FBreakpointHandle::Invalid();
	}

	FEnvironment& ActiveEnvironment = GetActiveEnvironmentChecked(EntityManager);

	if (LIKELY(!ActiveEnvironment.bHasBreakpoint))
	{
		return UE::Mass::Debug::FBreakpointHandle::Invalid();
	}

	const bool ProcessorHasBreakpoint = ActiveEnvironment.ProcessorsWithBreakpoints.Contains(Processor);

	if (ProcessorHasBreakpoint)
	{
		UE::Mass::Debug::FBreakpointHandle FoundHandle = 0;
		for (UE::Mass::Debug::FBreakpoint& BreakPoint : ActiveEnvironment.Breakpoints)
		{
			if (BreakPoint.TriggerType == UE::Mass::Debug::FBreakpoint::ETriggerType::ProcessorExecute)
			{
				TObjectKey<const UMassProcessor> Proc = BreakPoint.Trigger.Get<TObjectKey<const UMassProcessor>>();
				if (Proc == Processor && BreakPoint.ApplyEntityFilter(EntityManager, Entity))
				{
					++BreakPoint.HitCount;
					if (BreakPoint.bEnabled)
					{
						UE::Mass::Debug::FBreakpoint::LastBreakpointHandle = BreakPoint.Handle;
						FoundHandle = BreakPoint.Handle;
					}
				}
			}
		}
		return FoundHandle;
	}
	return UE::Mass::Debug::FBreakpointHandle::Invalid();
}

bool FMassDebugger::HasAnyProcessorBreakpoints(const FMassEntityManager& EntityManager, const UMassProcessor* Processor)
{
	if (LIKELY(!UE::Mass::Debug::FBreakpoint::HasBreakpoint()))
	{
		return false;
	}

	FEnvironment& ActiveEnvironment = GetActiveEnvironmentChecked(EntityManager);

	if (LIKELY(!ActiveEnvironment.bHasBreakpoint))
	{
		return false;
	}

	return ActiveEnvironment.ProcessorsWithBreakpoints.Contains(Processor);
}

UE::Mass::Debug::FBreakpointHandle FMassDebugger::ShouldBreakOnFragmentWrite(const FMassEntityManager& EntityManager, const UScriptStruct* FragmentType, FMassEntityHandle Entity)
{
	if (LIKELY(!UE::Mass::Debug::FBreakpoint::HasBreakpoint()))
	{
		return UE::Mass::Debug::FBreakpointHandle::Invalid();
	}

	FEnvironment& ActiveEnvironment = GetActiveEnvironmentChecked(EntityManager);

	if (LIKELY(!ActiveEnvironment.bHasBreakpoint))
	{
		return UE::Mass::Debug::FBreakpointHandle::Invalid();
	}

	const bool bFragmentHasBreakpoint = ActiveEnvironment.FragmentsWithBreakpoints.Contains(FragmentType);

	if (bFragmentHasBreakpoint)
	{
		UE::Mass::Debug::FBreakpointHandle FoundHandle;
		for (UE::Mass::Debug::FBreakpoint& BreakPoint : ActiveEnvironment.Breakpoints)
		{
			if (BreakPoint.TriggerType == UE::Mass::Debug::FBreakpoint::ETriggerType::FragmentWrite)
			{
				TObjectKey<const UScriptStruct> BreakFragment = BreakPoint.Trigger.Get<TObjectKey<const UScriptStruct>>();
				if (BreakFragment == FragmentType && BreakPoint.ApplyEntityFilter(EntityManager, Entity))
				{
					++BreakPoint.HitCount;
					UE::Mass::Debug::FBreakpoint::LastBreakpointHandle = BreakPoint.Handle;
					if (BreakPoint.bEnabled)
					{
						FoundHandle = BreakPoint.Handle;
					}
				}
			}
		}
		return FoundHandle;
	}
	return UE::Mass::Debug::FBreakpointHandle::Invalid();
}

UE::Mass::Debug::FBreakpoint* FMassDebugger::FindBreakpoint(const FMassEntityManager& EntityManager, UE::Mass::Debug::FBreakpointHandle Handle)
{
	FEnvironment* ActiveEnvironment = GetActiveEnvironment(EntityManager);
	if (ActiveEnvironment)
	{
		return ActiveEnvironment->FindBreakpointByHandle(Handle);
	}
	return nullptr;
}

TArray<UE::Mass::Debug::FBreakpoint>& FMassDebugger::GetBreakpoints(const FMassEntityManager& EntityManager)
{
	FEnvironment& ActiveEnvironment = GetActiveEnvironmentChecked(EntityManager);
	return ActiveEnvironment.Breakpoints;
}

bool FMassDebugger::HasAnyFragmentWriteBreakpoints(const FMassEntityManager& EntityManager, const UScriptStruct* FragmentType)
{
	if (LIKELY(!UE::Mass::Debug::FBreakpoint::HasBreakpoint()))
	{
		return false;
	}

	FEnvironment& ActiveEnvironment = GetActiveEnvironmentChecked(EntityManager);

	if (LIKELY(!ActiveEnvironment.bHasBreakpoint))
	{
		return false;
	}

	if (FragmentType == nullptr)
	{
		return ActiveEnvironment.FragmentsWithBreakpoints.Num() > 0;
	}

	return ActiveEnvironment.FragmentsWithBreakpoints.Contains(FragmentType);
}

UE::Mass::Debug::FBreakpoint& FMassDebugger::CreateBreakpoint(const FMassEntityManager& EntityManager)
{
	FEnvironment& ActiveEnvironment = GetActiveEnvironmentChecked(EntityManager);

	return ActiveEnvironment.Breakpoints.Emplace_GetRef();
}

void FMassDebugger::SetProcessorBreakpoint(const FMassEntityManager& EntityManager, TNotNull<const UMassProcessor*> Processor, FMassEntityHandle Entity)
{
	UE::Mass::Debug::FNoDebuggerNotification::ConditionallyNotifyUser();

	FEnvironment& ActiveEnvironment = GetActiveEnvironmentChecked(EntityManager);

	ActiveEnvironment.bHasBreakpoint = true;
	UE::Mass::Debug::FBreakpoint::bHasBreakpoint = true;

	UE::Mass::Debug::FBreakpoint& NewBreakpoint = ActiveEnvironment.Breakpoints.Emplace_GetRef();
	NewBreakpoint.bEnabled = true;
	NewBreakpoint.TriggerType = UE::Mass::Debug::FBreakpoint::ETriggerType::ProcessorExecute;
	NewBreakpoint.Trigger.Set<TObjectKey<const UMassProcessor>>(Processor);
	if (Entity.IsSet())
	{
		NewBreakpoint.FilterType = UE::Mass::Debug::FBreakpoint::EFilterType::SpecificEntity;
		NewBreakpoint.Filter.Set<FMassEntityHandle>(Entity);
	}

	ActiveEnvironment.ProcessorsWithBreakpoints.Add(Processor);
	OnBreakpointsChangedDelegate.Broadcast();
}

void FMassDebugger::SetFragmentWriteBreakpoint(const FMassEntityManager& EntityManager, TNotNull<const UScriptStruct*> FragmentType, FMassEntityHandle Entity)
{
	UE::Mass::Debug::FNoDebuggerNotification::ConditionallyNotifyUser();

	FEnvironment& ActiveEnvironment = GetActiveEnvironmentChecked(EntityManager);

	ActiveEnvironment.bHasBreakpoint = true;
	UE::Mass::Debug::FBreakpoint::bHasBreakpoint = true;

	UE::Mass::Debug::FBreakpoint& NewBreakpoint = ActiveEnvironment.Breakpoints.Emplace_GetRef();
	NewBreakpoint.bEnabled = true;
	NewBreakpoint.TriggerType = UE::Mass::Debug::FBreakpoint::ETriggerType::FragmentWrite;
	NewBreakpoint.Trigger.Set<TObjectKey<const UScriptStruct>>(FragmentType);
	if (Entity.IsSet())
	{
		NewBreakpoint.FilterType = UE::Mass::Debug::FBreakpoint::EFilterType::SpecificEntity;
		NewBreakpoint.Filter.Set<FMassEntityHandle>(Entity);
	}

	ActiveEnvironment.FragmentsWithBreakpoints.Add(FragmentType);
	OnBreakpointsChangedDelegate.Broadcast();
}

void FMassDebugger::SetFragmentWriteBreakForSelectedEntity(const FMassEntityManager& EntityManager, TNotNull<const UScriptStruct*> FragmentType)
{
	UE::Mass::Debug::FNoDebuggerNotification::ConditionallyNotifyUser();

	FEnvironment& ActiveEnvironment = GetActiveEnvironmentChecked(EntityManager);

	ActiveEnvironment.bHasBreakpoint = true;
	UE::Mass::Debug::FBreakpoint::bHasBreakpoint = true;

	UE::Mass::Debug::FBreakpoint NewBreakpoint = ActiveEnvironment.Breakpoints.Emplace_GetRef();
	NewBreakpoint.bEnabled = true;
	NewBreakpoint.TriggerType = UE::Mass::Debug::FBreakpoint::ETriggerType::FragmentWrite;
	NewBreakpoint.Trigger.Set<TObjectKey<const UScriptStruct>>(FragmentType);
	NewBreakpoint.FilterType = UE::Mass::Debug::FBreakpoint::EFilterType::SelectedEntity;

	ActiveEnvironment.FragmentsWithBreakpoints.Add(FragmentType);
	OnBreakpointsChangedDelegate.Broadcast();
}

void FMassDebugger::SetBreakpointEnabled(UE::Mass::Debug::FBreakpointHandle Handle, bool bEnable)
{
	for (FEnvironment& Environment : ActiveEnvironments)
	{
		for (UE::Mass::Debug::FBreakpoint& Breakpoint : Environment.Breakpoints)
		{
			if (Breakpoint.Handle == Handle)
			{
				Breakpoint.bEnabled = bEnable;
				OnBreakpointsChangedDelegate.Broadcast();
				return;
			}
		}
	}
}

void FMassDebugger::ClearProcessorBreakpoint(const FMassEntityManager& EntityManager, const UMassProcessor* Processor, FMassEntityHandle Entity)
{
	FEnvironment& ActiveEnvironment = GetActiveEnvironmentChecked(EntityManager);

	if (ActiveEnvironment.ProcessorsWithBreakpoints.Contains(Processor))
	{
		for (int EnvironmentIndex = 0; EnvironmentIndex < ActiveEnvironment.Breakpoints.Num(); EnvironmentIndex++)
		{
			UE::Mass::Debug::FBreakpoint& Breakpoint = ActiveEnvironment.Breakpoints[EnvironmentIndex];

			if (Breakpoint.TriggerType == UE::Mass::Debug::FBreakpoint::ETriggerType::ProcessorExecute
				&& Breakpoint.Trigger.Get<TObjectKey<const UMassProcessor>>() == Processor
				&& Breakpoint.ApplyEntityFilter(EntityManager, Entity))
			{
				ActiveEnvironment.Breakpoints.RemoveAt(EnvironmentIndex);
			}
		}
	}
	OnBreakpointsChangedDelegate.Broadcast();
}

void FMassDebugger::ClearAllProcessorBreakpoints(const FMassEntityManager& EntityManager, const UMassProcessor* Processor)
{
	FEnvironment& ActiveEnvironment = GetActiveEnvironmentChecked(EntityManager);
	for (int EnvironmentIndex = 0; EnvironmentIndex < ActiveEnvironment.Breakpoints.Num(); EnvironmentIndex++)
	{
		UE::Mass::Debug::FBreakpoint& Breakpoint = ActiveEnvironment.Breakpoints[EnvironmentIndex];

		if (Breakpoint.TriggerType == UE::Mass::Debug::FBreakpoint::ETriggerType::ProcessorExecute
			&& Breakpoint.Trigger.Get<TObjectKey<const UMassProcessor>>() == Processor)
		{
			ActiveEnvironment.Breakpoints.RemoveAt(EnvironmentIndex);
		}
	}

	ActiveEnvironment.ProcessorsWithBreakpoints.Remove(Processor);
	OnBreakpointsChangedDelegate.Broadcast();
}

void FMassDebugger::ClearFragmentWriteBreak(const FMassEntityManager& EntityManager, const UScriptStruct* FragmentType, FMassEntityHandle Entity)
{
	FEnvironment& ActiveEnvironment = GetActiveEnvironmentChecked(EntityManager);

	if (ActiveEnvironment.FragmentsWithBreakpoints.Contains(FragmentType))
	{
		for (int EnvironmentIndex = 0; EnvironmentIndex < ActiveEnvironment.Breakpoints.Num(); EnvironmentIndex++)
		{
			UE::Mass::Debug::FBreakpoint& Breakpoint = ActiveEnvironment.Breakpoints[EnvironmentIndex];

			if (Breakpoint.TriggerType == UE::Mass::Debug::FBreakpoint::ETriggerType::FragmentWrite
				&& Breakpoint.Trigger.Get<TObjectKey<const UScriptStruct>>() == FragmentType
				&& Breakpoint.ApplyEntityFilter(EntityManager, Entity))
			{
				ActiveEnvironment.Breakpoints.RemoveAt(EnvironmentIndex);
			}
		}
	}
	OnBreakpointsChangedDelegate.Broadcast();
}

void FMassDebugger::ClearAllFragmentWriteBreak(const FMassEntityManager& EntityManager, const UScriptStruct* FragmentType)
{
	FEnvironment& ActiveEnvironment = GetActiveEnvironmentChecked(EntityManager);
	for (int EnvironmentIndex = 0; EnvironmentIndex < ActiveEnvironment.Breakpoints.Num(); EnvironmentIndex++)
	{
		UE::Mass::Debug::FBreakpoint& Breakpoint = ActiveEnvironment.Breakpoints[EnvironmentIndex];

		if (Breakpoint.TriggerType == UE::Mass::Debug::FBreakpoint::ETriggerType::ProcessorExecute
			&& Breakpoint.Trigger.Get<TObjectKey<const UScriptStruct>>() == FragmentType)
		{
			ActiveEnvironment.Breakpoints.RemoveAt(EnvironmentIndex);
		}
	}

	ActiveEnvironment.FragmentsWithBreakpoints.Remove(FragmentType);
	OnBreakpointsChangedDelegate.Broadcast();
}

void FMassDebugger::ClearAllEntityBreakpoints(const FMassEntityManager& EntityManager, FMassEntityHandle Entity)
{
	FEnvironment& ActiveEnvironment = GetActiveEnvironmentChecked(EntityManager);

	for (int EnvironmentIndex = 0; EnvironmentIndex < ActiveEnvironment.Breakpoints.Num(); EnvironmentIndex++)
	{
		UE::Mass::Debug::FBreakpoint& Breakpoint = ActiveEnvironment.Breakpoints[EnvironmentIndex];

		FMassEntityHandle* BreakHandle = Breakpoint.Filter.TryGet<FMassEntityHandle>();
		if (BreakHandle
			&& *BreakHandle == Entity)
		{
			ActiveEnvironment.Breakpoints.RemoveAt(EnvironmentIndex);
		}
	}

	OnBreakpointsChangedDelegate.Broadcast();
}

void FMassDebugger::BreakOnFragmentWriteForSelectedEntity(FName FragmentName)
{
	for (FEnvironment& Environment : ActiveEnvironments)
	{
		SetFragmentWriteBreakForSelectedEntity(*Environment.EntityManager.Pin(), GetFragmentTypeFromName(FragmentName));
	}
	OnBreakpointsChangedDelegate.Broadcast();
}

void FMassDebugger::ClearAllBreakpoints()
{
	for (FEnvironment& Environment : ActiveEnvironments)
	{
		Environment.ClearBreakpoints();
	}
	UE::Mass::Debug::FBreakpoint::bHasBreakpoint = false;
	OnBreakpointsChangedDelegate.Broadcast();
}

void FMassDebugger::RemoveBreakpoint(UE::Mass::Debug::FBreakpointHandle Handle)
{
	for (FEnvironment& Environment : ActiveEnvironments)
	{
		for (int EnvironmentIndex = 0; EnvironmentIndex < Environment.Breakpoints.Num(); EnvironmentIndex++)
		{
			if (Environment.Breakpoints[EnvironmentIndex].Handle == Handle)
			{
				Environment.Breakpoints.RemoveAt(EnvironmentIndex);
				RefreshBreakpoints();
				return;
			}
		}
	}
}

void FMassDebugger::ShutdownDebugger()
{
	// Don't call ClearAllBreakpoints here because we don't want to send the BreakpointsChanged delegate
	for (FEnvironment& Environment : ActiveEnvironments)
	{
		Environment.ClearBreakpoints();
	}
	UE::Mass::Debug::FBreakpoint::bHasBreakpoint = false;
	ActiveEnvironments.Empty();
	FragmentsByName.Empty();
}

const UScriptStruct* FMassDebugger::GetFragmentTypeFromName(FName FragmentName)
{
	const UScriptStruct** FoundType = FragmentsByName.Find(FragmentName);
	if (FoundType)
	{
		return *FoundType;
	}

	for (FEnvironment& Environment : ActiveEnvironments)
	{
		TArray<FMassArchetypeHandle> ArchetypeHandles = GetAllArchetypes(*Environment.EntityManager.Pin());
		for (FMassArchetypeHandle& ArchetypeHandle : ArchetypeHandles)
		{
			const FMassArchetypeCompositionDescriptor& Composition = GetArchetypeComposition(ArchetypeHandle);

			FMassFragmentBitSet::FIndexIterator It = Composition.DebugGetFragments().GetIndexIterator();
			while (It)
			{
				FName StructName = Composition.DebugGetFragments().DebugGetStructTypeName(*It);
				const UScriptStruct* StructType = Composition.DebugGetFragments().GetTypeAtIndex(*It);

				FragmentsByName.Add(StructName, StructType);
				++It;
			}

			FMassChunkFragmentBitSet::FIndexIterator ChunkIt = Composition.DebugGetChunkFragments().GetIndexIterator();
			while (ChunkIt)
			{
				FName StructName = Composition.DebugGetChunkFragments().DebugGetStructTypeName(*ChunkIt);
				const UScriptStruct* StructType = Composition.DebugGetChunkFragments().GetTypeAtIndex(*ChunkIt);

				FragmentsByName.Add(StructName, StructType);
				++ChunkIt;
			}

			FMassSharedFragmentBitSet::FIndexIterator SharedFragIt = Composition.DebugGetSharedFragments().GetIndexIterator();
			while (SharedFragIt)
			{
				FName StructName = Composition.DebugGetSharedFragments().DebugGetStructTypeName(*SharedFragIt);
				const UScriptStruct* StructType = Composition.DebugGetSharedFragments().GetTypeAtIndex(*SharedFragIt);

				FragmentsByName.Add(StructName, StructType);
				++SharedFragIt;
			}

			FMassConstSharedFragmentBitSet::FIndexIterator ConstSharedFragIt = Composition.DebugGetConstSharedFragments().GetIndexIterator();
			while (ConstSharedFragIt)
			{
				FName StructName = Composition.DebugGetConstSharedFragments().DebugGetStructTypeName(*ConstSharedFragIt);
				const UScriptStruct* StructType = Composition.DebugGetConstSharedFragments().GetTypeAtIndex(*ConstSharedFragIt);

				FragmentsByName.Add(StructName, StructType);
				++ConstSharedFragIt;
			}
		}
	}

	FoundType = FragmentsByName.Find(FragmentName);
	if (FoundType)
	{
		return *FoundType;
	}

	return nullptr;
}

TSharedPtr<FStructOnScope> FMassDebugger::GetFragmentData(const FMassEntityManager& EntityManager, const UScriptStruct* FragmentType, FMassEntityHandle Entity)
{
	TSharedPtr<FStructOnScope> StructOnScope = MakeShared<FStructOnScope>(FragmentType);
	if (GetFragmentData(EntityManager, FragmentType, Entity, StructOnScope))
	{
		return StructOnScope;
	}
	return nullptr;
}

bool FMassDebugger::GetFragmentData(const FMassEntityManager& EntityManager, const UScriptStruct* FragmentType, FMassEntityHandle Entity, TSharedPtr<FStructOnScope>& OutStructData)
{
	// Debugger reads are sanctioned at any time - the caller accepts potentially torn values mid-processing.
	const UE::Mass::Debug::FScopedSanctionedFragmentAccess SanctionedAccess;

	if (!EntityManager.IsEntityValid(Entity))
	{
		return false;
	}
	TSharedPtr<FMassArchetypeData> Archetype = EntityManager.DebugGetEntityStorageInterface().GetArchetypeAsShared(Entity.Index);
	if (Archetype.IsValid())
	{
		const void* FragmentData = Archetype->GetFragmentDataForEntity(FragmentType, Entity);
		if (FragmentData)
		{
			const UStruct* AsUStruct = FragmentType;
			if (OutStructData->GetStruct() != AsUStruct)
			{
				OutStructData->Initialize(FragmentType);
			}

			CastChecked<UScriptStruct>(OutStructData->GetStruct())->CopyScriptStruct(OutStructData->GetStructMemory(), FragmentData);
			return true;
		}
	}
	return false;
}

const FMassArchetypeSharedFragmentValues& FMassDebugger::GetSharedFragmentValues(const FMassEntityManager& EntityManager, FMassEntityHandle Entity)
{
	if (EntityManager.IsEntityValid(Entity))
	{
		TSharedPtr<FMassArchetypeData> Archetype = EntityManager.DebugGetEntityStorageInterface().GetArchetypeAsShared(Entity.Index);
		if (Archetype.IsValid())
		{
			return Archetype->GetSharedFragmentValues(Entity);
		}
	}

	static FMassArchetypeSharedFragmentValues Dummy;
	return Dummy;
}

TSharedPtr<FStructOnScope> FMassDebugger::GetSharedFragmentData(const FMassEntityManager& EntityManager, const UScriptStruct* FragmentType, FMassEntityHandle Entity)
{
	TSharedPtr<FStructOnScope> StructOnScope = MakeShared<FStructOnScope>(FragmentType);
	if (GetSharedFragmentData(EntityManager, FragmentType, Entity, StructOnScope))
	{
		return StructOnScope;
	}
	return nullptr;
}

bool FMassDebugger::GetSharedFragmentData(const FMassEntityManager& EntityManager, const UScriptStruct* FragmentType, FMassEntityHandle Entity, TSharedPtr<FStructOnScope>& OutStructData)
{
	if (!EntityManager.IsEntityValid(Entity))
	{
		return false;
	}
	TSharedPtr<FMassArchetypeData> Archetype = EntityManager.DebugGetEntityStorageInterface().GetArchetypeAsShared(Entity.Index);
	if (Archetype.IsValid())
	{
		const FSharedStruct* SharedFragment = Archetype->GetSharedFragmentValues(Entity).GetSharedFragments().FindByPredicate(FStructTypeEqualOperator(FragmentType));
		void* FragmentData = (SharedFragment != nullptr) ? SharedFragment->GetMemory() : nullptr;

		if (FragmentData)
		{
			const UStruct* AsUStruct = FragmentType;
			if (OutStructData->GetStruct() != AsUStruct)
			{
				OutStructData->Initialize(FragmentType);
			}

			CastChecked<UScriptStruct>(OutStructData->GetStruct())->CopyScriptStruct(OutStructData->GetStructMemory(), FragmentData);
			return true;
		}
	}
	return false;
}

TSharedPtr<FStructOnScope> FMassDebugger::GetConstSharedFragmentData(const FMassEntityManager& EntityManager, const UScriptStruct* FragmentType, FMassEntityHandle Entity)
{
	TSharedPtr<FStructOnScope> StructOnScope = MakeShared<FStructOnScope>(FragmentType);
	if (GetConstSharedFragmentData(EntityManager, FragmentType, Entity, StructOnScope))
	{
		return StructOnScope;
	}
	return nullptr;
}

bool FMassDebugger::GetConstSharedFragmentData(const FMassEntityManager& EntityManager, const UScriptStruct* FragmentType, FMassEntityHandle Entity, TSharedPtr<FStructOnScope>& OutStructData)
{
	if (!EntityManager.IsEntityValid(Entity))
	{
		return false;
	}
	TSharedPtr<FMassArchetypeData> Archetype = EntityManager.DebugGetEntityStorageInterface().GetArchetypeAsShared(Entity.Index);
	if (Archetype.IsValid())
	{
		const FConstSharedStruct* SharedFragment = Archetype->GetSharedFragmentValues(Entity).GetConstSharedFragments().FindByPredicate(FStructTypeEqualOperator(FragmentType));
		const void* FragmentData = (SharedFragment != nullptr) ? SharedFragment->GetMemory() : nullptr;

		if (FragmentData)
		{
			const UStruct* AsUStruct = FragmentType;
			if (OutStructData->GetStruct() != AsUStruct)
			{
				OutStructData->Initialize(FragmentType);
			}

			CastChecked<UScriptStruct>(OutStructData->GetStruct())->CopyScriptStruct(OutStructData->GetStructMemory(), FragmentData);
			return true;
		}
	}
	return false;
}

void FMassDebugger::RefreshBreakpoints()
{
	UE::Mass::Debug::FBreakpoint::bHasBreakpoint = false;

	for (FEnvironment& Environment : ActiveEnvironments)
	{
		Environment.ProcessorsWithBreakpoints.Reset();
		Environment.FragmentsWithBreakpoints.Reset();

		for (UE::Mass::Debug::FBreakpoint& BreakPoint : Environment.Breakpoints)
		{
			if(TObjectKey<const UMassProcessor>* BreakProcessor = BreakPoint.Trigger.TryGet<TObjectKey<const UMassProcessor>>())
			{
				Environment.ProcessorsWithBreakpoints.Add(*BreakProcessor);
			}
			else if (TObjectKey<const UScriptStruct>* BreakFragment = BreakPoint.Trigger.TryGet<TObjectKey<const UScriptStruct>>())
			{
				Environment.FragmentsWithBreakpoints.Add(*BreakFragment);
			}
		}

		Environment.bHasBreakpoint = Environment.ProcessorsWithBreakpoints.Num() != 0
			|| Environment.FragmentsWithBreakpoints.Num() != 0;
		UE::Mass::Debug::FBreakpoint::bHasBreakpoint |= Environment.bHasBreakpoint;
	}

	OnBreakpointsChangedDelegate.Broadcast();
}

FMassDebugger::FEnvironment& FMassDebugger::GetActiveEnvironmentChecked(const FMassEntityManager& EntityManager)
{
	const int32 Index = ActiveEnvironments.IndexOfByPredicate([WeakManager = EntityManager.AsWeak()](const FEnvironment& Element)
	{
		return Element.EntityManager == WeakManager;
	});

	checkf(Index != INDEX_NONE, TEXT("Mass Debug Environment not found for specified EntitManager"));

	return ActiveEnvironments[Index];
}

FMassDebugger::FEnvironment* FMassDebugger::GetActiveEnvironment(const FMassEntityManager& EntityManager)
{
	const int32 Index = ActiveEnvironments.IndexOfByPredicate([WeakManager = EntityManager.AsWeak()](const FEnvironment& Element)
	{
		return Element.EntityManager == WeakManager;
	});

	if (Index == INDEX_NONE)
	{
		return nullptr;
	}

	return &ActiveEnvironments[Index];
}

FMassDebugger::FEnvironment::FEnvironment(FMassEntityManager& InEntityManager)
	: EntityManager(InEntityManager.AsWeak())
	, MutableEntityManager(InEntityManager.AsWeak())
{
#if UE_MASS_TRACE_ENABLED
	// Advance the trace-session generation first so archetypes re-emit once MassChannel is active.
	// When MassChannel is already enabled on trace start (Insights/CLI), the bulk loop below stamps each archetype immediately.
	// Rewind Debugger disables channels before OnTraceStarted and re-enables MassChannel on connection,
	// so its archetypes rely on the bumped generation to re-register lazily on the next entity event.
	//
	// For a single entity manager the generation bumps exactly once per trace start. Multi-manager
	// setups bump N times (once per FEnvironment); archetypes of earlier-fired managers end up with
	// a slightly stale generation and re-emit on their next entity op. FMassTraceProvider::AddArchetype
	// deduplicates on the analyzer side, so this is just a handful of redundant events - preferable
	// to relying on TMulticastDelegate::Broadcast ordering (it fires in reverse registration order).
	auto ReRegisterAllArchetypes = [](const FMassEntityManager& Manager)
	{
		if (!FMassTrace::IsManagerAllowedToTrace(Manager))
		{
			return;
		}
		if (IsInGameThread())
		{
			Manager.RefreshTraceOwnerId(/*bStampGeneration=*/false);
		}
		if (!FMassTrace::ShouldTraceManager(Manager))
		{
			return;
		}
		ForEachArchetype(Manager, [](FMassArchetypeHandle ArchetypeHandle)
		{
			UE_TRACE_MASS_ARCHETYPE_CREATED(ArchetypeHandle)
		});
	};

	TraceStartedDelegateHandle = FTraceAuxiliary::OnTraceStarted.AddLambda(
		[WeakEntityManager = EntityManager, ReRegisterAllArchetypes](FTraceAuxiliary::EConnectionType TraceType, const FString& TraceDestination)
	{
		// Always advance the registration generation on trace start even while MassChannel is disabled or tracing is gated off.
		// Rewind Debugger disables channels before OnTraceStarted and re-enables MassChannel on connection.
		FMassTrace::AdvanceRegistrationGeneration();
		if (TSharedPtr<const FMassEntityManager> Manager = WeakEntityManager.Pin())
		{
			ReRegisterAllArchetypes(*Manager);
		}
	});

	// If trace is already running by the time this FEnvironment is constructed the OnTraceStarted delegate above will never fire for this session,
	// so run ReRegisterAllArchetypes inline to cover archetypes already present on this manager.
	// In typical usage a freshly-constructed FMassEntityManager has an empty archetype map,
	// so mid-trace operations rely on RegisterArchetype in EntityCreated, EntitiesCreated, and EntityMoved.
	// Do not advance GRegistrationGeneration here - mid-trace world creation must not invalidate stamps for other live worlds.
	if (FTraceAuxiliary::IsConnected() && UE_TRACE_CHANNELEXPR_IS_ENABLED(MassChannel))
	{
		ReRegisterAllArchetypes(InEntityManager);
	}
#endif
}

FMassDebugger::FEnvironment::~FEnvironment()
{
#if UE_MASS_TRACE_ENABLED
	FTraceAuxiliary::OnTraceStarted.Remove(TraceStartedDelegateHandle);
#endif
}

void FMassDebugger::FEnvironment::ClearBreakpoints()
{
	ProcessorsWithBreakpoints.Reset();
	FragmentsWithBreakpoints.Reset();
	Breakpoints.Reset();
	UE::Mass::Debug::FBreakpoint::bHasBreakpoint = false;
}

UE::Mass::Debug::FBreakpoint* FMassDebugger::FEnvironment::FindBreakpointByHandle(UE::Mass::Debug::FBreakpointHandle Handle)
{
	for (UE::Mass::Debug::FBreakpoint& Breakpoint : Breakpoints)
	{
		if (Breakpoint.Handle == Handle)
		{
			return &Breakpoint;
		}
	}
	return nullptr;
}

#undef LOCTEXT_NAMESPACE

#endif // WITH_MASSENTITY_DEBUG
