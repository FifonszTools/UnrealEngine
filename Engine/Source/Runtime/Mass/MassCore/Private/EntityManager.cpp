// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Mass/EntityManager.h"
#include "Mass/EntityManagerConstants.h"
#include "Async/TransactionallySafeMutex.h"
#include "DrainedArchetypeList.h"
#include "HAL/IConsoleManager.h"
#include "MassArchetypeData.h"
#include "Misc/OutputDevice.h"
#include "Misc/ScopeLock.h"
#include "Mass/CommandBuffer.h"
#include "Mass/EntityManagerStorage.h"
#include "Misc/ScopeExit.h"
#include "UObject/UObjectIterator.h"
#include "MassLogging.h"
#include "Mass/ExecutionContext.h"
#include "Mass/Debugger.h"
#include "Mass/ElementStats.h"
#include "Misc/Fork.h"
#include "Misc/CoreDelegates.h"
#include "Modules/ModuleManager.h"
#include "MassCoreModuleState.h"
#include "Algo/Find.h"
#include "Mass/EntityUtils.h"
#include "Mass/EntityBuilder.h"
#include "Mass/TypeManager.h"
#include "Mass/ProcessingContext.h"
#include "Mass/ObserverNotificationTypes.h"
#include "Mass/ModuleElementLedger.h"
#include "MassProcessingThreadMark.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/StrProperty.h"
#include "UObject/UnrealType.h"
#include "StructUtils/InstancedStruct.h"
#include "StructUtils/SharedStruct.h"
#include <atomic>

#define CHECK_SYNC_API() testableCheckf(IsProcessing() == false, "Synchronous API function %hs called during mass processing. Use asynchronous API instead.", __FUNCTION__)
#define CHECK_SYNC_API_RETURN(ReturnValue) testableCheckfReturn(IsProcessing() == false, ReturnValue , "Synchronous API function %hs called during mass processing. Use asynchronous API instead.", __FUNCTION__)
#define CHECK_ELEMENT(ElementType) checkf(UE::Mass::Private::IsElement(ElementType), TEXT("%hs: Only tags and fragments are considered 'elements', type provided: %s") \
		, __FUNCTION__ , *ElementType->GetName())
#define CHECK_SPARSE_ELEMENT(ElementType) checkf(UE::Mass::Private::IsSparseElement(ElementType), TEXT("%hs: Only sparse tags and fragments can be added or removed via this API, type provided: %s") \
		, __FUNCTION__ , *ElementType->GetName())

const FMassEntityHandle FMassEntityManager::InvalidEntity;

namespace UE::Mass::Private
{
	namespace SharedStructSize
	{
		constexpr int32 MaxReflectionDepth = 16;

		static SIZE_T EstimateStructDynamicMemory(const UScriptStruct* ScriptStruct, const void* StructMemory, int32 Depth);

		static bool CanPropertyHoldDynamicMemory(const FProperty* const Property)
		{
			if (!Property)
			{
				return false;
			}
			if (Property->IsA<FArrayProperty>()
				|| Property->IsA<FStrProperty>()
				|| Property->IsA<FMapProperty>()
				|| Property->IsA<FSetProperty>())
			{
				return true;
			}
			if (const FStructProperty* StructProp = CastField<FStructProperty>(Property))
			{
				if (StructProp->HasAnyPropertyFlags(CPF_IsPlainOldData | CPF_NoDestructor))
				{
					return false;
				}
				const UScriptStruct* InnerStruct = StructProp->Struct;
				return InnerStruct != nullptr && (InnerStruct->StructFlags & (STRUCT_IsPlainOldData | STRUCT_NoDestructor)) == 0;
			}
			return false;
		}

		// ValuePtr points directly to the property's value, never to its enclosing container.
		static SIZE_T EstimatePropertyDynamicMemory(const FProperty* const Property, const void* const ValuePtr, const int32 Depth)
		{
			if (!Property || !ValuePtr || Depth >= MaxReflectionDepth)
			{
				return 0;
			}

			if (const FStrProperty* StrProp = CastField<FStrProperty>(Property))
			{
				return StrProp->GetPropertyValuePtr(ValuePtr)->GetAllocatedSize();
			}

			if (const FArrayProperty* ArrayProp = CastField<FArrayProperty>(Property))
			{
				const FProperty* InnerProp = ArrayProp->Inner;
				if (!InnerProp)
				{
					return 0;
				}

				const FScriptArray* ScriptArray = ArrayProp->GetPropertyValuePtr(ValuePtr);
				SIZE_T TotalSize = ScriptArray->GetAllocatedSize(InnerProp->GetElementSize());

				if (CanPropertyHoldDynamicMemory(InnerProp) && ScriptArray->Num() > 0)
				{
					FScriptArrayHelper ArrayHelper(ArrayProp, ValuePtr);
					const int32 NumElements = ArrayHelper.Num();
					for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
					{
						TotalSize += EstimatePropertyDynamicMemory(InnerProp, ArrayHelper.GetRawPtr(ElementIndex), Depth + 1);
					}
				}
				return TotalSize;
			}

			if (const FMapProperty* MapProp = CastField<FMapProperty>(Property))
			{
				const FScriptMap* ScriptMap = MapProp->GetPropertyValuePtr(ValuePtr);
				const int32 AllocatedSlots = FMath::Max(0, ScriptMap->Max());
				SIZE_T TotalSize = static_cast<SIZE_T>(AllocatedSlots) * static_cast<SIZE_T>(FMath::Max(0, MapProp->MapLayout.SetLayout.Size));

				const bool bWalkKey = CanPropertyHoldDynamicMemory(MapProp->KeyProp);
				const bool bWalkValue = CanPropertyHoldDynamicMemory(MapProp->ValueProp);
				if ((bWalkKey || bWalkValue) && ScriptMap->Num() > 0)
				{
					FScriptMapHelper MapHelper(MapProp, ValuePtr);
					const int32 MaxIndex = MapHelper.GetMaxIndex();
					for (int32 EntryIndex = 0; EntryIndex < MaxIndex; ++EntryIndex)
					{
						if (MapHelper.IsValidIndex(EntryIndex))
						{
							if (bWalkKey)
							{
								TotalSize += EstimatePropertyDynamicMemory(MapProp->KeyProp, MapHelper.GetKeyPtr(EntryIndex), Depth + 1);
							}
							if (bWalkValue)
							{
								TotalSize += EstimatePropertyDynamicMemory(MapProp->ValueProp, MapHelper.GetValuePtr(EntryIndex), Depth + 1);
							}
						}
					}
				}
				return TotalSize;
			}

			if (const FSetProperty* SetProp = CastField<FSetProperty>(Property))
			{
				const FScriptSet* ScriptSet = SetProp->GetPropertyValuePtr(ValuePtr);
#if UE_USE_COMPACT_SET_AS_DEFAULT
				SIZE_T TotalSize = ScriptSet->GetAllocatedSize(SetProp->SetLayout);
#else
				const int32 AllocatedSlots = FMath::Max(0, ScriptSet->Max());
				SIZE_T TotalSize = static_cast<SIZE_T>(AllocatedSlots) * static_cast<SIZE_T>(FMath::Max(0, SetProp->SetLayout.Size));
#endif // UE_USE_COMPACT_SET_AS_DEFAULT

				if (CanPropertyHoldDynamicMemory(SetProp->ElementProp) && ScriptSet->Num() > 0)
				{
					FScriptSetHelper SetHelper(SetProp, ValuePtr);
					const int32 MaxIndex = SetHelper.GetMaxIndex();
					for (int32 EntryIndex = 0; EntryIndex < MaxIndex; ++EntryIndex)
					{
						if (SetHelper.IsValidIndex(EntryIndex))
						{
							TotalSize += EstimatePropertyDynamicMemory(SetProp->ElementProp, SetHelper.GetElementPtr(EntryIndex), Depth + 1);
						}
					}
				}
				return TotalSize;
			}

			if (const FStructProperty* StructProp = CastField<FStructProperty>(Property))
			{
				const UScriptStruct* InnerStruct = StructProp->Struct;
				if (!InnerStruct)
				{
					return 0;
				}

				if (InnerStruct == FInstancedStruct::StaticStruct())
				{
					const FInstancedStruct* Instanced = static_cast<const FInstancedStruct*>(ValuePtr);
					if (Instanced->IsValid())
					{
						const UScriptStruct* PayloadStruct = Instanced->GetScriptStruct();
						const SIZE_T PayloadSize = static_cast<SIZE_T>(FMath::Max(1, PayloadStruct->GetStructureSize()));
						return PayloadSize + EstimateStructDynamicMemory(PayloadStruct, Instanced->GetMemory(), Depth + 1);
					}
					return 0;
				}

				return EstimateStructDynamicMemory(InnerStruct, ValuePtr, Depth + 1);
			}

			return 0;
		}

		static SIZE_T EstimateStructDynamicMemory(const UScriptStruct* const ScriptStruct, const void* const StructMemory, const int32 Depth)
		{
			if (!ScriptStruct || !StructMemory || Depth >= MaxReflectionDepth
				|| (ScriptStruct->StructFlags & (STRUCT_IsPlainOldData | STRUCT_NoDestructor)) != 0)
			{
				return 0;
			}

			SIZE_T TotalSize = 0;
			for (TFieldIterator<const FProperty> PropIt(ScriptStruct); PropIt; ++PropIt)
			{
				const FProperty* Property = *PropIt;
				if (!CanPropertyHoldDynamicMemory(Property))
				{
					continue;
				}

				for (int32 DimIndex = 0; DimIndex < Property->ArrayDim; ++DimIndex)
				{
					const void* ValuePtr = Property->ContainerPtrToValuePtr<void>(StructMemory, DimIndex);
					TotalSize += EstimatePropertyDynamicMemory(Property, ValuePtr, Depth);
				}
			}
			return TotalSize;
		}
	} // namespace SharedStructSize

	/** Every manager between Initialize and Deinitialize. Managers are not guaranteed to be created on the game thread. */
	static TArray<TWeakPtr<FMassEntityManager>> GInitializedEntityManagers;
	static UE::FTransactionallySafeMutex GInitializedEntityManagersLock;

	static void ReclaimAllDrainedArchetypeSlack(FOutputDevice& OutputDevice);

	static std::atomic<uint32> GElementTypeSweepRequestedGeneration = 1;
	/** The requested generation the last completed sweep covered, 0 until the first sweep completes. */
	static std::atomic<uint32> GElementTypeSweepCompletedGeneration = 0;
	/** Held through a sweep, so a manager initializing concurrently waits for it instead of starting with part of the types. */
	static UE::FTransactionallySafeMutex GElementTypeSweepLock;

	void MarkElementTypeSweepPending()
	{
		// open because an atomic write aborts an AutoRTFM transaction, and a request that outlives a rollback only costs one more sweep
		UE_AUTORTFM_OPEN
		{
			GElementTypeSweepRequestedGeneration.fetch_add(1, std::memory_order_release);
		};
	}

	/**
	 * Registers every loaded Mass element type with the element bitsets' struct tracker.
	 * Tracker lookups are lock-free, so types are registered here rather than on first use, which could land during parallel processing.
	 * The tracker is shared by every manager of the process, so a sweep can still overlap lookups from another manager's parallel processing.
	 */
	static void RegisterAllElementTypes()
	{
		// creating these bitset instances to populate the element bitsets' shared struct tracker
		FMassFragmentBitSet Fragments;
		FMassTagBitSet Tags;
		FMassChunkFragmentBitSet ChunkFragments;
		FMassSharedFragmentBitSet LocalSharedFragments;
		FMassConstSharedFragmentBitSet LocalConstSharedFragments;

		for (TObjectIterator<UScriptStruct> StructIt; StructIt; ++StructIt)
		{
			// every base tested below derives from FMassElement
			if (!UE::Mass::IsA<FMassElement>(*StructIt))
			{
				continue;
			}

			if (UE::Mass::IsA<FMassFragment>(*StructIt))
			{
				if (*StructIt != FMassFragment::StaticStruct())
				{
					Fragments.Add(*StructIt);
				}
			}
			else if (UE::Mass::IsA<FMassTag>(*StructIt))
			{
				if (*StructIt != FMassTag::StaticStruct())
				{
					Tags.Add(*StructIt);
				}
			}
			else if (UE::Mass::IsA<FMassChunkFragment>(*StructIt))
			{
				if (*StructIt != FMassChunkFragment::StaticStruct())
				{
					ChunkFragments.Add(*StructIt);
				}
			}
			else if (UE::Mass::IsA<FMassSharedFragment>(*StructIt))
			{
				if (*StructIt != FMassSharedFragment::StaticStruct())
				{
					LocalSharedFragments.Add(*StructIt);
				}
			}
			else if (UE::Mass::IsA<FMassConstSharedFragment>(*StructIt))
			{
				if (*StructIt != FMassConstSharedFragment::StaticStruct())
				{
					LocalConstSharedFragments.Add(*StructIt);
				}
			}
		}
	}

	/**
	 * Runs the element type sweep unless one already covered every type registration the module element ledger reported.
	 * The sweep walks every script struct, which is too costly to repeat for each manager of a process hosting many worlds.
	 * The ledger does not report a struct created at runtime, nor one re-parented onto a Mass element base after its module registered.
	 * Nor does it report a module registered while it is not subscribed: before its deferred off-thread initialization lands, or while retired.
	 * Such a type is covered by the sweep the next report triggers, and is otherwise registered on first use.
	 * A first-use registration must not overlap lock-free tracker lookups from parallel processing, so register such a type before processing starts.
	 */
	static void RegisterAllElementTypesIfPending()
	{
		if (GElementTypeSweepCompletedGeneration.load(std::memory_order_acquire) == GElementTypeSweepRequestedGeneration.load(std::memory_order_acquire))
		{
			return;
		}

		UE::TScopeLock ScopeLock(GElementTypeSweepLock);
		// read before sweeping: a request made while the sweep runs stays pending for the next manager
		const uint32 RequestedGeneration = GElementTypeSweepRequestedGeneration.load(std::memory_order_acquire);
		if (GElementTypeSweepCompletedGeneration.load(std::memory_order_acquire) != RequestedGeneration)
		{
			RegisterAllElementTypes();
			GElementTypeSweepCompletedGeneration.store(RequestedGeneration, std::memory_order_release);
		}
	}

	/**
	 * Counts the sparse elements added in its scope as creation adds when Manager has a creation context alive.
	 * Additions made while a creation context is alive are taken to initialize the entities being created.
	 */
	struct FScopedSparseElementCreationIfCreatingEntities
	{
		explicit FScopedSparseElementCreationIfCreatingEntities(const FMassEntityManager& Manager)
		{
#if WITH_MASSENTITY_DEBUG
			if (Manager.IsDuringEntityCreation())
			{
				Scope.Emplace();
			}
#endif // WITH_MASSENTITY_DEBUG
		}

#if WITH_MASSENTITY_DEBUG
		TOptional<Debug::FScopedSparseElementCreation> Scope;
#endif // WITH_MASSENTITY_DEBUG
	};
} // namespace UE::Mass::Private

namespace UE::Mass::Tweakables
{
	bool bArchetypeMemoryReclaimEnabled = false;
	int32 ArchetypeMemoryReclaimBudgetMiB = 16;

	static FAutoConsoleVariableRef ArchetypeMemoryReclaimCVars[] = {
		{	TEXT("mass.ArchetypeMemoryReclaim.Enabled"), bArchetypeMemoryReclaimEnabled
			, TEXT("Releases the container capacity of empty archetypes once the capacity they keep in total exceeds ")
			TEXT("mass.ArchetypeMemoryReclaim.BudgetMiB. Turning it off restores the capacity released so far. ")
			TEXT("Entity managers with their own override ignore this.")
			, ECVF_Default },
		{	TEXT("mass.ArchetypeMemoryReclaim.BudgetMiB"), ArchetypeMemoryReclaimBudgetMiB
			, TEXT("Container capacity, in MiB, that empty archetypes of one entity manager may keep in total before the least ")
			TEXT("recently emptied ones release theirs. 0 releases on every drain, negative values count as 0. Only applies ")
			TEXT("while mass.ArchetypeMemoryReclaim.Enabled is set, and not to entity managers with their own override.")
			, ECVF_Default }
	};

	static FAutoConsoleCommandWithOutputDevice ArchetypeMemoryReclaimAllCommand(
		TEXT("mass.ArchetypeMemoryReclaim.ReclaimAll"),
		TEXT("Releases the container capacity of every empty archetype in every entity manager, regardless of the ")
		TEXT("mass.ArchetypeMemoryReclaim settings, and logs what each manager released."),
		FConsoleCommandWithOutputDeviceDelegate::CreateStatic(&UE::Mass::Private::ReclaimAllDrainedArchetypeSlack));

	bool bDestroyEntitiesEmptiedByUnload = true;

	static FAutoConsoleVariableRef ModuleUnloadCVars[] = {
		{	TEXT("mass.ModuleUnload.DestroyEmptiedEntities"), bDestroyEntitiesEmptiedByUnload
			, TEXT("Whether a module unload destroys entities whose composition becomes empty once the dying element ")
			TEXT("types are removed. When off, such entities are migrated to the empty archetype instead.")
			, ECVF_Default }
	};
} // namespace UE::Mass::Tweakables

namespace UE::Mass::Private
{
	// note: this function doesn't set EntityHandle.SerialNumber
	void ConvertArchetypelessSubchunksIntoEntityHandles(FMassArchetypeEntityCollection::FConstEntityRangeArrayView Subchunks, TArray<FMassEntityHandle>& OutEntityHandles)
	{
		int32 TotalCount = 0;
		for (const FMassArchetypeEntityCollection::FArchetypeEntityRange& Subchunk : Subchunks)
		{
			testableEnsureMsgf(Subchunk.Length > 0
				, "An archetype-less range has no chunk to resolve the Length == 0 'all remaining entities' convention"
					" against, so Length must be positive here (got %d)", Subchunk.Length);
			TotalCount += Subchunk.Length;
		}

		int32 Index = OutEntityHandles.Num();
		OutEntityHandles.AddDefaulted(TotalCount);

		for (const FMassArchetypeEntityCollection::FArchetypeEntityRange& Subchunk : Subchunks)
		{
			for (int i = Subchunk.SubchunkStart; i < Subchunk.SubchunkStart + Subchunk.Length; ++i)
			{
				OutEntityHandles[Index++].Index = i;
			}
		}
	}

	bool IsElement(TNotNull<const UScriptStruct*> ElementType)
	{
		return UE::Mass::IsA<FMassFragment>(ElementType)
			|| UE::Mass::IsA<FMassTag>(ElementType)
			|| UE::Mass::IsA<FMassSharedFragment>(ElementType)
			|| UE::Mass::IsA<FMassConstSharedFragment>(ElementType);
	}

	bool IsSparseElement(TNotNull<const UScriptStruct*> ElementType)
	{
		return ElementType->IsChildOf(FMassSparseFragment::StaticStruct())
			|| ElementType->IsChildOf(FMassSparseTag::StaticStruct());
	}

	static void ReclaimAllDrainedArchetypeSlack(FOutputDevice& OutputDevice)
	{
		FMassEntityManager::FArchetypeReclaimResult Total;
		FMassEntityManager::ForEachInitializedEntityManager([&OutputDevice, &Total](FMassEntityManager& EntityManager)
		{
			const FString ManagerName = GetPathNameSafe(EntityManager.GetOwner());
			if (EntityManager.IsProcessing())
			{
				OutputDevice.Logf(TEXT("%s: skipped, the entity manager is processing"), *ManagerName);
			}
			else
			{
				const FMassEntityManager::FArchetypeReclaimResult Result = EntityManager.ReclaimDrainedArchetypeSlack();
				OutputDevice.Logf(TEXT("%s: released %.1f KiB from %d empty archetypes"), *ManagerName
					, static_cast<double>(Result.ReleasedBytes) / 1024.0, Result.ArchetypeCount);

				Total.ReleasedBytes += Result.ReleasedBytes;
				Total.ArchetypeCount += Result.ArchetypeCount;
			}
		});

		OutputDevice.Logf(TEXT("Total: released %.1f KiB from %d empty archetypes"), static_cast<double>(Total.ReleasedBytes) / 1024.0
			, Total.ArchetypeCount);
	}
} // namespace UE::Mass::Private

//-----------------------------------------------------------------------------
// FMassEntityManager
//-----------------------------------------------------------------------------
template void FMassEntityManager::AddFragmentInstanceListToEntity<FInstancedStruct>(FMassEntityHandle EntityHandle, TConstArrayView<FInstancedStruct> FragmentInstanceList);
template void FMassEntityManager::AddFragmentInstanceListToEntity<FStructView>(FMassEntityHandle EntityHandle, TConstArrayView<FStructView> FragmentInstanceList);
template void FMassEntityManager::AddFragmentInstanceListToEntity<FConstStructView>(FMassEntityHandle EntityHandle, TConstArrayView<FConstStructView> FragmentInstanceList);
template void FMassEntityManager::SetEntityFragmentValues<FInstancedStruct>(FMassEntityHandle EntityHandle, TConstArrayView<FInstancedStruct> FragmentInstanceList);
template void FMassEntityManager::SetEntityFragmentValues<FStructView>(FMassEntityHandle EntityHandle, TConstArrayView<FStructView> FragmentInstanceList);
template void FMassEntityManager::SetEntityFragmentValues<FConstStructView>(FMassEntityHandle EntityHandle, TConstArrayView<FConstStructView> FragmentInstanceList);
template void FMassEntityManager::BatchSetEntityFragmentValues<FInstancedStruct>(const FMassArchetypeEntityCollection& SparseEntities, TConstArrayView<FInstancedStruct> FragmentInstanceList);
template void FMassEntityManager::BatchSetEntityFragmentValues<FStructView>(const FMassArchetypeEntityCollection& SparseEntities, TConstArrayView<FStructView> FragmentInstanceList);
template void FMassEntityManager::BatchSetEntityFragmentValues<FConstStructView>(const FMassArchetypeEntityCollection& SparseEntities, TConstArrayView<FConstStructView> FragmentInstanceList);
template void FMassEntityManager::BatchSetEntityFragmentValues<FInstancedStruct>(TConstArrayView<FMassArchetypeEntityCollection> EntityCollections, TConstArrayView<FInstancedStruct> FragmentInstanceList);
template void FMassEntityManager::BatchSetEntityFragmentValues<FStructView>(TConstArrayView<FMassArchetypeEntityCollection> EntityCollections, TConstArrayView<FStructView> FragmentInstanceList);
template void FMassEntityManager::BatchSetEntityFragmentValues<FConstStructView>(TConstArrayView<FMassArchetypeEntityCollection> EntityCollections, TConstArrayView<FConstStructView> FragmentInstanceList);

FMassEntityManager::FMassEntityManager(UObject* InOwner)
	: ProcessingWindowState(MakeShared<UE::Mass::FProcessingWindowState>())
	, ObserverManager(*this)
	, TypeManager(new UE::Mass::FTypeManager(*this))
	, RelationManager(*this)
	, DrainedArchetypes(MakeUnique<UE::Mass::Private::FDrainedArchetypeList>())
#if UE_MASS_TRACE_ENABLED
	, TraceOwnerInfo(MakeShared<UE::Mass::Trace::FTraceOwnerInfo>())
#endif // UE_MASS_TRACE_ENABLED
	, Owner(InOwner)
{
#if WITH_MASSENTITY_DEBUG
	DebugName = InOwner ? (InOwner->GetName() + TEXT("_EntityManager")) : TEXT("Unset");
#endif
#if UE_MASS_TRACE_ENABLED
	TraceOwnerInfo->SetOwner(InOwner);
#endif // UE_MASS_TRACE_ENABLED
}

FMassEntityManager::~FMassEntityManager()
{
	if (InitializationState == EInitializationState::Initialized)
	{
		Deinitialize();
	}
	UE::Mass::ModuleElementLedger::UnregisterUnloadParticipant(InstanceUnloadParticipantHandle);
}

SIZE_T FMassEntityManager::EstimateSharedStructAllocatedSize(const UScriptStruct* const ScriptStruct, const void* const StructMemory, const bool bIncludeDynamicMemory)
{
	if (!ScriptStruct || !StructMemory)
	{
		return 0;
	}

	const SIZE_T Alignment = static_cast<SIZE_T>(FMath::Max(1, ScriptStruct->GetMinAlignment()));
	const SIZE_T StructSize = static_cast<SIZE_T>(FMath::Max(0, ScriptStruct->GetStructureSize()));
	const SIZE_T BlockSize = Align(sizeof(FStructSharedMemory), Alignment) + StructSize;
	return bIncludeDynamicMemory
		? BlockSize + UE::Mass::Private::SharedStructSize::EstimateStructDynamicMemory(ScriptStruct, StructMemory, 0)
		: BlockSize;
}

void FMassEntityManager::GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize)
{
	SIZE_T MyExtraSize = FragmentHashToArchetypeMap.GetAllocatedSize()
		+ FragmentTypeToArchetypeMap.GetAllocatedSize();

	if (InitializationState == EInitializationState::Initialized)
	{
		// Mutable shared fragment payloads may be mutated by async workers during processing, so skip reflected dynamic walks while IsProcessing().
		// Const shared fragment payloads are immutable once created, so their reflected dynamic memory remains safe to read.
		const bool bIncludeMutableDynamicMemory = !IsProcessing();
		MyExtraSize += GetEntityStorageInterface().GetAllocatedSize()
			+ ConstSharedFragmentsContainer.GetAllocatedSize(/*bIncludeDynamicMemory=*/true)
			+ SharedFragmentsContainer.GetAllocatedSize(bIncludeMutableDynamicMemory);
	}

	for (const TSharedPtr<FMassCommandBuffer>& CommandBuffer : DeferredCommandBuffers)
	{
		MyExtraSize += (CommandBuffer ? CommandBuffer->GetAllocatedSize() : 0);
	}

	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(MyExtraSize);

	for (const auto& KVP : FragmentHashToArchetypeMap)
	{
		for (const TSharedPtr<FMassArchetypeData>& ArchetypePtr : KVP.Value)
		{
			CumulativeResourceSize.AddDedicatedSystemMemoryBytes(ArchetypePtr->GetAllocatedSize());
		}
	}
}

void FMassEntityManager::AddReferencedObjects(FReferenceCollector& Collector)
{
	if (InitializationState == EInitializationState::Uninitialized)
	{
		UE_MASS_DEBUG_LOGF(GetOwner(), LogMass, Log, "AddReferencedObjects called before Initialize call");
		return;
	}

	if (InitializationState == EInitializationState::Deinitialized)
	{
		// this is AddReferencedObjects called after Deinitialize call, which means we don't want to retain any object refs
		// since this FMassEntityManager instance is going away even if it's kept alive by some stored shared refs at the moment.
		return;
	}

	for (FConstSharedStruct& Struct : ConstSharedFragmentsContainer.GetAllInstances())
	{
		Struct.AddStructReferencedObjects(Collector);
	}

	for (FSharedStruct& Struct : SharedFragmentsContainer.GetAllInstances())
	{
		Struct.AddStructReferencedObjects(Collector);
	}

	const class UScriptStruct* ScriptStruct = FMassObserverManager::StaticStruct();
	TWeakObjectPtr<const UScriptStruct> ScriptStructPtr{ScriptStruct};
	Collector.AddReferencedObjects(ScriptStructPtr, &ObserverManager);
}

void FMassEntityManager::Initialize()
{
	FMassEntityManagerStorageInitParams InitializationParams;
PRAGMA_DISABLE_DEPRECATION_WARNINGS
	InitializationParams.Emplace<FMassEntityManager_InitParams_SingleThreaded>();
PRAGMA_ENABLE_DEPRECATION_WARNINGS
	Initialize(InitializationParams);
}

namespace UE::Mass::Private
{
	struct FEntityStorageInitializer
	{
PRAGMA_DISABLE_DEPRECATION_WARNINGS
		void operator()(const FMassEntityManager_InitParams_SingleThreaded& Params)

		{
			EntityStorage->Emplace<UE::Mass::FSingleThreadedEntityStorage>();
			EntityStorage->Get<FSingleThreadedEntityStorage>().Initialize(Params);
		}
PRAGMA_ENABLE_DEPRECATION_WARNINGS
		void operator()(const FMassEntityManager_InitParams_Concurrent& Params)
		{
#if WITH_MASS_CONCURRENT_RESERVE
			EntityStorage->Emplace<UE::Mass::FConcurrentEntityStorage>();
			EntityStorage->Get<UE::Mass::FConcurrentEntityStorage>().Initialize(Params);
#else
			checkf(false, TEXT("Mass does not support this storage backend"));
#endif
		}

		FMassEntityManager::FEntityStorageContainerType* EntityStorage = nullptr;
	};
} // namespace UE::Mass::Private

void FMassEntityManager::Initialize(const FMassEntityManagerStorageInitParams& InitializationParams)
{
	if (InitializationState == EInitializationState::Initialized)
	{
		UE_MASS_DEBUG_LOGF(GetOwner(), LogMass, Log, "Calling %hs on already initialized entity manager owned by %ls"
			, __FUNCTION__, *GetNameSafe(Owner.Get()));
		return;
	}

	LLM_SCOPE_BYNAME(TEXT("Mass/EntityManager"));

	// Load-order diagnostic: a configuration-owning module (MassEntity today) publishes the settings-configured
	// chunk memory size to the console variable read below and then raises the flag; a manager initialized
	// before that would silently cache the compiled-in default for its whole lifetime and run with unbound
	// hooks. Healing that ordering is the manager OWNER's job - Engine-side creation sites load the MassEntity
	// module before initializing their manager (see UMassEntitySubsystem::Initialize) - because forcing a
	// module load from here would drag the Engine-dependent MassEntity module into processes that deliberately
	// run MassCore alone. Those standalone binaries legitimately run on the cvar/compiled-in defaults;
	// ModuleExists supplies that presence bit passively (discoverability, not startup completion, so a binary
	// that stages the module without loading it trips this once - ensure-only, evaluated once per process).
	static const bool bMassEntityModulePresent = FModuleManager::Get().ModuleExists(TEXT("MassEntity"));
	ensureMsgf(UE::Mass::Private::bModuleDefaultsPublished.load(std::memory_order_acquire) || !bMassEntityModulePresent
		, TEXT("%hs called before the MassEntity module published its configured defaults - the cached default")
			TEXT(" chunk memory size may not reflect settings and hooks may be unbound; the manager's creation site")
			TEXT(" should load the MassEntity module first"), __FUNCTION__);

	// Fixed for the manager's lifetime from here on, so that this manager's archetypes stay consistent in
	// behavior and memory layout regardless of subsequent changes to the console variable.
	DefaultChunkMemorySize = UE::Mass::SanitizeChunkMemorySize(UE::Mass::GetDefaultChunkMemorySize());

	Visit(UE::Mass::Private::FEntityStorageInitializer{&EntityStorage}, InitializationParams);
#if WITH_MASSENTITY_DEBUG
	DebugEntityStoragePtr = &DebugGetEntityStorageInterface();
#endif // WITH_MASSENTITY_DEBUG

	for (TSharedPtr<FMassCommandBuffer>& CommandBuffer : DeferredCommandBuffers)
	{
		CommandBuffer = MakeShareable(new FMassCommandBuffer());
	}

	// if we get forked we need to update the CurrentThreadID of things like command buffers
	// and potentially active creation context
	if (FForkProcessHelper::IsForkRequested())
	{
		OnPostForkHandle = FCoreDelegates::OnPostFork.AddSP(AsShared(), &FMassEntityManager::OnPostFork);
	}

	InitializationState = EInitializationState::Initialized;
	bFirstCommandFlush = true;

	// this manager's own ledger sweep: migrates entities off dying element types at the InstanceData stage.
	// Registered here rather than in PostInitialize, unlike the type manager's participant: a manager that never
	// receives a PostInitialize call can already host entities, and their instance data must be swept.
	if (UE::Mass::ModuleElementLedger::IsParticipantRegistrationCurrent(InstanceUnloadParticipantHandle) == false
		&& UE::Mass::ModuleElementLedger::IsRetiredAtExit() == false)
	{
		InstanceUnloadParticipantHandle.Reset();
		InstanceUnloadParticipantHandle = UE::Mass::ModuleElementLedger::RegisterUnloadParticipant(
			[this, WeakThis = AsWeak()](const UE::Mass::EModuleUnloadStage Stage, const UE::Mass::FModuleUnloadContext& Context)
			{
				switch (Stage)
				{
				case UE::Mass::EModuleUnloadStage::SafePoint:
					// the sweep is a synchronous batch mutation and opens with its own command flush, so an active
					// processing scope, an off-game-thread call, or a flush already on the stack all defer the whole event
					if (CanMutateSynchronously() == false || IsFlushingCommands())
					{
						Context.RequestSweepDeferral();
					}
					break;
				case UE::Mass::EModuleUnloadStage::InstanceData:
				{
					// a last release on another thread blocks in Deinitialize's unregistration while this runs, its strong count already zero
					// the pin fails in that case, and otherwise keeps the destroy branch's AsShared() legal
					if (const TSharedPtr<FMassEntityManager> PinnedThis = WeakThis.Pin())
					{
						MigrateEntitiesOffUnloadingTypes(Context);
					}
					break;
				}
				default:
					break;
				}
			}
			, TEXT("MassEntityManagerInstance"));
	}

	// after the participant registration: its ledger access can create or revive the ledger, which requests a sweep
	// off the game thread the ledger defers its initialization, so that request lands later and the next manager sweeps once more
	UE::Mass::Private::RegisterAllElementTypesIfPending();

#if WITH_MASSENTITY_DEBUG
	RequirementAccessDetector.Initialize();
#if UE_MASS_TRACE_ENABLED
	// Prewarm OwnerId without stamping the generation so the first game-thread trace emit calls TRACE_OBJECT(Owner).
	if (FMassTrace::IsManagerAllowedToTrace(*this))
	{
		RefreshTraceOwnerId(/*bStampGeneration=*/false);
	}
#endif // UE_MASS_TRACE_ENABLED
	FMassDebugger::RegisterEntityManager(*this);
#endif // WITH_MASSENTITY_DEBUG

#if !NO_CVARS
	// Bound here since the console variable declarations cannot name a private member
	UE_CALL_ONCE([]()
	{
		for (FAutoConsoleVariableRef& Variable : UE::Mass::Tweakables::ArchetypeMemoryReclaimCVars)
		{
			Variable->OnChangedDelegate().AddStatic(&FMassEntityManager::OnArchetypeMemoryReclaimSettingsChanged);
		}
	});
#endif // !NO_CVARS

	UE::TScopeLock ScopeLock(UE::Mass::Private::GInitializedEntityManagersLock);
	UE::Mass::Private::GInitializedEntityManagers.Add(AsWeak());
}

void FMassEntityManager::PostInitialize()
{
	ensureMsgf(InitializationState == EInitializationState::Initialized,
		TEXT("This needs to be done after all the subsystems have been initialized since some processors might want to access"
			" them during processors' initialization"));

	TypeManager->RegisterBuiltInTypes();
	// now hook-in all relation observers
	// note that we're doing it only after RegisterBuiltInTypes is done, as opposed to doing it on
	// every type as it gets added, because there are ways to override the traits of built-in types.
	// Once RegisterBuiltInTypes is done the traits are set in stone, and we can handle the types.
	for (UE::Mass::FTypeManager::FTypeInfoConstIterator It = TypeManager->MakeIterator(); It; ++It)
	{
		OnNewTypeRegistered(It->Key);
	}

	ObserverManager.Initialize();
}

void FMassEntityManager::Deinitialize()
{
	if (InitializationState == EInitializationState::Initialized)
	{
		// from another thread, unregistration blocks until an executing callback returns, so the teardown below cannot race an in-flight sweep
		// from the sweep's own thread it passes straight through (CallbackCS is recursive), which happens when the sweep's pin is the last reference
		// deliberately no FlushDeferredSweep here: a replayed sweep's BatchDestroyEntityChunks constructs an FMassProcessingContext,
		// whose AsShared() call is illegal in the destructor chain
		UE::Mass::ModuleElementLedger::UnregisterUnloadParticipant(InstanceUnloadParticipantHandle);

		{
			UE::TScopeLock ScopeLock(UE::Mass::Private::GInitializedEntityManagersLock);
			// From the destructor this manager no longer pins, so its entry is found as an expired one
			UE::Mass::Private::GInitializedEntityManagers.RemoveAllSwap([this](const TWeakPtr<FMassEntityManager>& Entry)
			{
				return !Entry.IsValid() || Entry.HasSameObject(this);
			});
		}

		FCoreDelegates::OnPostFork.Remove(OnPostForkHandle);

		// closing down so no point in actually flushing commands, but need to clean them up to avoid warnings on destruction
		for (TSharedPtr<FMassCommandBuffer>& CommandBuffer : DeferredCommandBuffers)
		{
			if (CommandBuffer)
			{
				CommandBuffer->CleanUp();
			}
		}

#if WITH_MASSENTITY_DEBUG
		FMassDebugger::UnregisterEntityManager(*this);
#endif // WITH_MASSENTITY_DEBUG

		EntityStorage.Emplace<FEmptyVariantState>();

		ObserverManager.DeInitialize();

		SparseElementsStorage.Deinitialize();

		InitializationState = EInitializationState::Deinitialized;
	}
	else
	{
		UE_MASS_DEBUG_LOGF(GetOwner(), LogMass, Log, "Calling %hs on already deinitialized entity manager owned by %ls"
			, __FUNCTION__, *GetNameSafe(Owner.Get()));
	}
}

void FMassEntityManager::OnPostFork(EForkProcessRole Role)
{
	if (Role == EForkProcessRole::Child)
	{
		LLM_SCOPE_BYNAME(TEXT("Mass/EntityManager"));
		for (TSharedPtr<FMassCommandBuffer>& CommandBuffer : DeferredCommandBuffers)
		{
			if (CommandBuffer)
			{
				CommandBuffer->ForceUpdateCurrentThreadID();
			}
			else
			{
				CommandBuffer = MakeShareable(new FMassCommandBuffer());
			}
		}

		ObserverManager.OnPostFork(Role);
	}
}

FMassArchetypeHandle FMassEntityManager::CreateArchetype(TConstArrayView<const UScriptStruct*> FragmentsAndTagsList, const FMassArchetypeCreationParams& CreationParams)
{
	FMassArchetypeCompositionDescriptor Composition;
	InternalAppendFragmentsAndTagsToArchetypeCompositionDescriptor(Composition, FragmentsAndTagsList);
	return CreateArchetype(Composition, CreationParams);
}

FMassArchetypeHandle FMassEntityManager::CreateArchetype(FMassArchetypeHandle SourceArchetype, TConstArrayView<const UScriptStruct*> FragmentsAndTagsList)
{
	const FMassArchetypeData& ArchetypeData = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(SourceArchetype);
	return CreateArchetype(SourceArchetype, FragmentsAndTagsList, FMassArchetypeCreationParams(ArchetypeData));
}

FMassArchetypeHandle FMassEntityManager::CreateArchetype(FMassArchetypeHandle SourceArchetype,
	TConstArrayView<const UScriptStruct*> FragmentsAndTagsList, const FMassArchetypeCreationParams& CreationParams)
{
	const FMassArchetypeData& ArchetypeData = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(SourceArchetype);
	FMassArchetypeCompositionDescriptor Composition = FMassArchetypeCompositionDescriptor(ArchetypeData.GetCompositionBitSet());
	InternalAppendFragmentsAndTagsToArchetypeCompositionDescriptor(Composition, FragmentsAndTagsList);
	return CreateArchetype(Composition, CreationParams);
}

FMassArchetypeHandle FMassEntityManager::CreateArchetype(const TSharedPtr<FMassArchetypeData>& SourceArchetype, const FMassFragmentBitSet& AddedFragments)
{
	return CreateArchetype(SourceArchetype, AddedFragments, FMassArchetypeCreationParams(*SourceArchetype));
}

FMassArchetypeHandle FMassEntityManager::CreateArchetype(const TSharedPtr<FMassArchetypeData>& SourceArchetype, const FMassFragmentBitSet& AddedFragments, const FMassArchetypeCreationParams& CreationParams)
{
	check(SourceArchetype.IsValid());
	checkf(AddedFragments.IsEmpty() == false, TEXT("%hs Adding an empty fragment list to an archetype is not supported."), __FUNCTION__);

	FMassArchetypeCompositionDescriptor Composition(SourceArchetype->GetCompositionBitSet() + AddedFragments);
	return CreateArchetype(Composition, CreationParams);
}

FMassArchetypeHandle FMassEntityManager::GetOrCreateSuitableArchetype(const FMassArchetypeHandle& ArchetypeHandle
	, const FMassSharedFragmentBitSet& SharedFragmentBitSet
	, const FMassConstSharedFragmentBitSet& ConstSharedFragmentBitSet
	, const FMassArchetypeCreationParams& CreationParams)
{
	return GetOrCreateSuitableArchetype(ArchetypeHandle, FMassElementBitSet(SharedFragmentBitSet) + ConstSharedFragmentBitSet, CreationParams);
}

FMassArchetypeHandle FMassEntityManager::GetOrCreateSuitableArchetype(const FMassArchetypeHandle& ArchetypeHandle
	, const FMassElementBitSet& SharedElementsBitSet, const FMassArchetypeCreationParams& CreationParams)
{
	const FMassArchetypeData& ArchetypeData = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(ArchetypeHandle);
	if (UE::Mass::DoContainEquivalentSharedFragments(ArchetypeData.GetCompositionBitSet(), SharedElementsBitSet) == false)
	{
		checkf(UE::Mass::DoesContainOnlySharedFragments(SharedElementsBitSet)
			, TEXT("SharedElementsBitSet is expected to contain only shared fragments (const and non-const)"));

		FMassArchetypeCompositionDescriptor NewDescriptor(ArchetypeData.GetCompositionBitSet());
		NewDescriptor.SetAllSharedElements(SharedElementsBitSet);
		return CreateArchetype(NewDescriptor, CreationParams);
	}
	return ArchetypeHandle;
}

FMassArchetypeHandle FMassEntityManager::CreateArchetype(const FMassArchetypeCompositionDescriptor& Composition, const FMassArchetypeCreationParams& CreationParams)
{
	return CreateArchetype(Composition.GetElementsBitSet(), CreationParams);
}

FMassArchetypeHandle FMassEntityManager::CreateArchetype(const FMassElementBitSet& ElementBitSet, const FMassArchetypeCreationParams& CreationParams)
{
	LLM_SCOPE_BYNAME(TEXT("Mass/EntityManager"));
	const FMassElementBitSet NonSparseComposition = ElementBitSet.AndNot(FMassElementBitSet::GetAllSparseElements());
	const uint32 TypeHash = HashCombine(GetTypeHash(NonSparseComposition), GetTypeHash(UE::Mass::FArchetypeGroups()));

	TArray<TSharedPtr<FMassArchetypeData>>& HashRow = FragmentHashToArchetypeMap.FindOrAdd(TypeHash);

	TSharedPtr<FMassArchetypeData> ArchetypeDataPtr;
	for (const TSharedPtr<FMassArchetypeData>& Ptr : HashRow)
	{
		if (Ptr->IsEquivalent(NonSparseComposition, /*Groups=*/{}))
		{
#if WITH_MASSENTITY_DEBUG
			// Keep track of all names for this archetype.
			if (!CreationParams.DebugName.IsNone())
			{
				Ptr->AddUniqueDebugName(CreationParams.DebugName);
			}
#endif // WITH_MASSENTITY_DEBUG
			if (CreationParams.ChunkMemorySize > 0 && CreationParams.ChunkMemorySize != Ptr->GetChunkAllocSize())
			{
				UE_LOGF(LogMass, Warning, "Reusing existing Archetype, but the requested ChunkMemorySize is different. Requested %d, existing: %llu"
					, CreationParams.ChunkMemorySize, Ptr->GetChunkAllocSize());
			}
			ArchetypeDataPtr = Ptr;
			break;
		}
	}

	if (!ArchetypeDataPtr.IsValid())
	{
		// Important to pre-increment the version as the queries will use this value to do incremental updates
		++ArchetypeDataVersion;

		// Create a new archetype
		FMassArchetypeData* NewArchetype = new FMassArchetypeData(CreationParams, DefaultChunkMemorySize);
		NewArchetype->Initialize(*this, NonSparseComposition, ArchetypeDataVersion, SparseElementsStorage);
		ArchetypeDataPtr = HashRow.Add_GetRef(MakeShareable(NewArchetype));
		AllArchetypes.Add(ArchetypeDataPtr);
		ensure(AllArchetypes.Num() == ArchetypeDataVersion);

		for (const FMassArchetypeFragmentConfig& FragmentConfig : NewArchetype->GetFragmentConfigs())
		{
			checkSlow(FragmentConfig.GetFragmentType())
			FragmentTypeToArchetypeMap.FindOrAdd(FragmentConfig.GetFragmentType()).Add(ArchetypeDataPtr);
		}

		OnNewArchetypeEvent.Broadcast(FMassArchetypeHandle(ArchetypeDataPtr));
		UE_TRACE_MASS_ARCHETYPE_CREATED(ArchetypeDataPtr)
	}

	return FMassArchetypeHelper::ArchetypeHandleFromData(ArchetypeDataPtr);
}

FMassArchetypeHandle FMassEntityManager::InternalCreateSimilarArchetype(const TSharedPtr<FMassArchetypeData>& SourceArchetype, FMassElementBitSet&& NewCompositionBitSet)
{
	checkSlow(SourceArchetype.IsValid());
	const FMassArchetypeData& SourceArchetypeRef = *SourceArchetype.Get();

	return InternalCreateSimilarArchetype(SourceArchetypeRef, MoveTemp(NewCompositionBitSet), SourceArchetypeRef.GetGroups());
}

FMassArchetypeHandle FMassEntityManager::InternalCreateSimilarArchetype(const TSharedPtr<FMassArchetypeData>& SourceArchetype, const UE::Mass::FArchetypeGroups& GroupsOverride)
{
	checkSlow(SourceArchetype.IsValid());
	const FMassArchetypeData& SourceArchetypeRef = *SourceArchetype.Get();
	return InternalCreateSimilarArchetype(SourceArchetypeRef, FMassArchetypeCompositionDescriptor(SourceArchetype->GetCompositionBitSet()), GroupsOverride);
}

FMassArchetypeHandle FMassEntityManager::InternalCreateSimilarArchetype(const FMassArchetypeData& SourceArchetypeRef, FMassArchetypeCompositionDescriptor&& NewComposition, const UE::Mass::FArchetypeGroups& Groups)
{
	LLM_SCOPE_BYNAME(TEXT("Mass/EntityManager"));
	// we require Groups to be already shrunk. Shrinking is required to remove any trailing, invalid group IDs that would
	// be there if IDs were added and removed to this specific Groups container instance
	checkf(Groups.IsShrunk(), TEXT("A group container with invalid trailing IDs has been passed to archetype creation - this is not expected and will cause issues. Make sure to Shrink your Groups before passing to %hs"), __FUNCTION__);

	FMassElementBitSet NonSparseComposition = NewComposition.GetElementsBitSet().AndNot(FMassElementBitSet::GetAllSparseElements());
	const uint32 TypeHash = HashCombine(GetTypeHash(NonSparseComposition), GetTypeHash(UE::Mass::FArchetypeGroups()));

	TArray<TSharedPtr<FMassArchetypeData>>& HashRow = FragmentHashToArchetypeMap.FindOrAdd(TypeHash);

	TSharedPtr<FMassArchetypeData> ArchetypeDataPtr;
	for (const TSharedPtr<FMassArchetypeData>& Ptr : HashRow)
	{
		if (Ptr->IsEquivalent(NonSparseComposition, Groups))
		{
			ArchetypeDataPtr = Ptr;
			break;
		}
	}

	if (!ArchetypeDataPtr.IsValid())
	{
		// Important to pre-increment the version as the queries will use this value to do incremental updates
		++ArchetypeDataVersion;

		// Create a new archetype
		FMassArchetypeData* NewArchetype = new FMassArchetypeData(FMassArchetypeCreationParams(SourceArchetypeRef), DefaultChunkMemorySize);
		NewArchetype->InitializeWithSimilar(*this, SourceArchetypeRef, MoveTemp(NonSparseComposition), Groups, ArchetypeDataVersion, SparseElementsStorage);
		NewArchetype->CopyDebugNamesFrom(SourceArchetypeRef);

		ArchetypeDataPtr = HashRow.Add_GetRef(MakeShareable(NewArchetype));
		AllArchetypes.Add(ArchetypeDataPtr);
		ensure(AllArchetypes.Num() == ArchetypeDataVersion);

		for (const FMassArchetypeFragmentConfig& FragmentConfig : NewArchetype->GetFragmentConfigs())
		{
			checkSlow(FragmentConfig.GetFragmentType())
			FragmentTypeToArchetypeMap.FindOrAdd(FragmentConfig.GetFragmentType()).Add(ArchetypeDataPtr);
		}

		OnNewArchetypeEvent.Broadcast(FMassArchetypeHandle(ArchetypeDataPtr));
		UE_TRACE_MASS_ARCHETYPE_CREATED(ArchetypeDataPtr)
	}

	return FMassArchetypeHelper::ArchetypeHandleFromData(ArchetypeDataPtr);
}

void FMassEntityManager::InternalAppendFragmentsAndTagsToArchetypeCompositionDescriptor(
	FMassArchetypeCompositionDescriptor& InOutComposition, TConstArrayView<const UScriptStruct*> FragmentsAndTagsList) const
{
	for (const UScriptStruct* Type : FragmentsAndTagsList)
	{
		if (UE::Mass::IsA<FMassFragment>(Type)
			|| UE::Mass::IsA<FMassTag>(Type)
			|| UE::Mass::IsA<FMassChunkFragment>(Type))
		{
			InOutComposition.Add(Type);
		}
		else
		{
			UE_LOGF(LogMass, Warning, "%s: %ls is not a valid fragment nor tag type. Ignoring."
				, __FUNCTION__, *GetNameSafe(Type));
		}
	}
}

FMassArchetypeHandle FMassEntityManager::GetArchetypeForEntity(FMassEntityHandle Entity) const
{
	if (IsEntityValid(Entity))
	{
		return FMassArchetypeHelper::ArchetypeHandleFromData(GetEntityStorageInterface().GetArchetypeAsShared(Entity.Index));
	}
	return FMassArchetypeHandle();
}

FMassArchetypeHandle FMassEntityManager::GetArchetypeForEntityUnsafe(FMassEntityHandle Entity) const
{
	check(GetEntityStorageInterface().IsValidIndex(Entity.Index));
	return FMassArchetypeHelper::ArchetypeHandleFromData(GetEntityStorageInterface().GetArchetypeAsShared(Entity.Index));
}

FMassArchetypeIdentity FMassEntityManager::GetArchetypeIdentityForEntity(FMassEntityHandle Entity) const
{
	return FMassArchetypeIdentity(IsEntityValid(Entity)
		? GetEntityStorageInterface().GetArchetype(Entity.Index)
		: nullptr);
}

void FMassEntityManager::GetMatchingArchetypes(const FMassFragmentRequirements& Requirements, TArray<FMassArchetypeHandle>& OutValidArchetypes) const
{
	GetMatchingArchetypes(Requirements, OutValidArchetypes, 0);
}

void FMassEntityManager::ForEachArchetypeElementType(const FMassArchetypeHandle& ArchetypeHandle, TFunctionRef< bool(const UScriptStruct*)> Function)
{
	const FMassArchetypeData& ArchetypeData = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(ArchetypeHandle);
	ArchetypeData.GetCompositionBitSet().ExportTypes(Function);
}

void FMassEntityManager::ForEachArchetypeFragmentType(const FMassArchetypeHandle& ArchetypeHandle, TFunction< void(const UScriptStruct*)> Function)
{
	const FMassArchetypeData& ArchetypeData = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(ArchetypeHandle);
	ArchetypeData.ForEachFragmentType(Function);
}

void FMassEntityManager::ForEachArchetypeChunkEntityList(const FMassArchetypeHandle& ArchetypeHandle, TFunctionRef<void(TConstArrayView<FMassEntityHandle>)> Function)
{
	const FMassArchetypeData& ArchetypeData = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(ArchetypeHandle);
	ArchetypeData.ListEntitiesForEachChunk(Function);
}

void FMassEntityManager::DoEntityCompaction(const double TimeAllowed)
{
	int32 TotalEntitiesMoved = 0;
	const double TimeAllowedEnd = FPlatformTime::Seconds() + TimeAllowed;

	bool bReachedTimeLimit = false;
	for (const auto& KVP : FragmentHashToArchetypeMap)
	{
		for (const TSharedPtr<FMassArchetypeData>& ArchetypePtr : KVP.Value)
		{
			// settled archetypes are skipped before the clock read, since the pass visits every archetype every tick
			if (!ArchetypePtr->MayHaveCompactableChunks())
			{
				ArchetypePtr->DebugValidateSkippedCompaction();
				continue;
			}

			const double TimeAllowedLeft = TimeAllowedEnd - FPlatformTime::Seconds();
			bReachedTimeLimit = TimeAllowedLeft <= 0.0;
			if (bReachedTimeLimit)
			{
 				break;
			}
			TotalEntitiesMoved += ArchetypePtr->CompactEntities(TimeAllowedLeft);
		}
		if (bReachedTimeLimit)
		{
			break;
		}
	}

	UE_MASS_DEBUG_CLOGF(TotalEntitiesMoved, GetOwner(), LogMass, Verbose, "Entity Compaction: moved %d entities", TotalEntitiesMoved);
}

FMassEntityHandle FMassEntityManager::CreateEntity(const FMassArchetypeHandle& ArchetypeHandle, const FMassArchetypeSharedFragmentValues& SharedFragmentValues)
{
	CHECK_SYNC_API_RETURN(return {});
	check(ArchetypeHandle.IsValid());

	MASS_BREAKPOINT(UE::Mass::Debug::FBreakpoint::CheckCreateEntityBreakpoints(ArchetypeHandle));

	const FMassEntityHandle Entity = ReserveEntity();
	// ReserveEntity already reported the failure; skipping the build keeps InternalBuildEntity from reporting it again.
	if (LIKELY(Entity.IsSet()))
	{
		InternalBuildEntity(Entity
			, GetOrCreateSuitableArchetype(ArchetypeHandle, SharedFragmentValues.GetBitSet())
			, SharedFragmentValues);
	}

	return Entity;
}

FMassEntityHandle FMassEntityManager::CreateEntity(TConstArrayView<FInstancedStruct> FragmentInstanceList, const FMassArchetypeSharedFragmentValues& SharedFragmentValues, const FMassArchetypeCreationParams& CreationParams)
{
	CHECK_SYNC_API_RETURN(return {});
	check(FragmentInstanceList.Num() > 0);

	FMassArchetypeCompositionDescriptor Composition(FragmentInstanceList, FMassTagBitSet(), FMassChunkFragmentBitSet(), FMassSharedFragmentBitSet()
		, FMassConstSharedFragmentBitSet());
	Composition.SetAllSharedElements(SharedFragmentValues.GetBitSet());

	const FMassArchetypeHandle& ArchetypeHandle = CreateArchetype(Composition, CreationParams);
	check(ArchetypeHandle.IsValid());

	const FMassEntityHandle Entity = ReserveEntity();
	// ReserveEntity already reported the failure; skipping the build keeps InternalBuildEntity from reporting it again.
	if (LIKELY(Entity.IsSet()))
	{
		// Using a creation context to prevent InternalBuildEntity from notifying observers before we set fragments data
		const TSharedRef<FEntityCreationContext> CreationContext = ObserverManager.GetOrMakeCreationContext();

		InternalBuildEntity(Entity, ArchetypeHandle, SharedFragmentValues);

		FMassArchetypeData* CurrentArchetype = GetEntityStorageInterface().GetArchetype(Entity.Index);
		check(CurrentArchetype);
		UE::Mass::Debug::FScopedSparseElementCreation SparseElementCreation;
		CurrentArchetype->SetFragmentsData(Entity, FragmentInstanceList);
	}

	return Entity;
}

FMassEntityHandle FMassEntityManager::CreateEntityAsyncUnsafe(const FMassArchetypeHandle& ArchetypeHandle, const FMassArchetypeSharedFragmentValues& SharedFragmentValues)
{
	check(ArchetypeHandle.IsValid());

	MASS_BREAKPOINT(UE::Mass::Debug::FBreakpoint::CheckCreateEntityBreakpoints(ArchetypeHandle));

	const FMassEntityHandle Entity = ReserveEntity();
	// ReserveEntity already reported the failure; skipping the build keeps InternalBuildEntity from reporting it again.
	if (LIKELY(Entity.IsSet()))
	{
		InternalBuildEntity(Entity
			, GetOrCreateSuitableArchetype(ArchetypeHandle, SharedFragmentValues.GetBitSet())
			, SharedFragmentValues);
	}
	return Entity;
}

void FMassEntityManager::BuildEntityAsyncUnsafe(const FMassArchetypeHandle& ArchetypeHandle, const FMassEntityHandle& ReservedEntityHandle, const FMassArchetypeSharedFragmentValues& SharedFragmentValues)
{
	check(ArchetypeHandle.IsValid());

	MASS_BREAKPOINT(UE::Mass::Debug::FBreakpoint::CheckCreateEntityBreakpoints(ArchetypeHandle));

	InternalBuildEntity(ReservedEntityHandle
		, GetOrCreateSuitableArchetype(ArchetypeHandle, SharedFragmentValues.GetBitSet())
		, SharedFragmentValues);
}

FMassEntityHandle FMassEntityManager::ReserveEntity()
{
	FMassEntityHandle Result = GetEntityStorageInterface().AcquireOne();
	testableEnsureMsgf(Result.IsSet(), "Failed to reserve an entity, entity storage could not grow");

	return Result;
}

void FMassEntityManager::ReleaseReservedEntity(FMassEntityHandle Entity)
{
	checkf(!IsEntityBuilt(Entity), TEXT("Entity is already built, use DestroyEntity() instead"));

	InternalReleaseEntity(Entity);
}

void FMassEntityManager::BuildEntity(FMassEntityHandle Entity, const FMassArchetypeHandle& ArchetypeHandle, const FMassArchetypeSharedFragmentValues& SharedFragmentValues)
{
	CHECK_SYNC_API();
	checkf(!IsEntityBuilt(Entity), TEXT("Expecting an entity that is not already built"));
	check(ArchetypeHandle.IsValid());

	InternalBuildEntity(Entity, ArchetypeHandle, SharedFragmentValues);
}

void FMassEntityManager::BuildEntity(FMassEntityHandle Entity, TConstArrayView<FInstancedStruct> FragmentInstanceList, const FMassArchetypeSharedFragmentValues& SharedFragmentValues)
{
	CHECK_SYNC_API();
	check(FragmentInstanceList.Num() > 0);
	checkf(!IsEntityBuilt(Entity), TEXT("Expecting an entity that is not already built"));

	checkf(SharedFragmentValues.IsSorted(), TEXT("Expecting shared fragment values to be previously sorted"));
	FMassArchetypeCompositionDescriptor Composition(FragmentInstanceList, FMassTagBitSet(), FMassChunkFragmentBitSet(), FMassSharedFragmentBitSet(), FMassConstSharedFragmentBitSet());
	for (const FConstSharedStruct& SharedFragment : SharedFragmentValues.GetConstSharedFragments())
	{
		Composition.Add(SharedFragment.GetScriptStruct());
	}
	for (const FSharedStruct& SharedFragment : SharedFragmentValues.GetSharedFragments())
	{
		Composition.Add(SharedFragment.GetScriptStruct());
	}

	const FMassArchetypeHandle& ArchetypeHandle = CreateArchetype(Composition);
	check(ArchetypeHandle.IsValid());

	// Using a creation context to prevent InternalBuildEntity from notifying observers before we set fragments data
	const TSharedRef<FEntityCreationContext> CreationContext = ObserverManager.GetOrMakeCreationContext();

	// A declined build leaves the slot without an archetype, so the tail only runs when the build happened.
	if (InternalBuildEntity(Entity, ArchetypeHandle, SharedFragmentValues))
	{
		FMassArchetypeData* CurrentArchetype = GetEntityStorageInterface().GetArchetype(Entity.Index);
		check(CurrentArchetype);
		UE::Mass::Debug::FScopedSparseElementCreation SparseElementCreation;
		CurrentArchetype->SetFragmentsData(Entity, FragmentInstanceList);
	}
}

TConstArrayView<FMassEntityHandle> FMassEntityManager::BatchReserveEntities(const int32 Count, TArray<FMassEntityHandle>& InOutEntities)
{
	const int32 Index = InOutEntities.Num();
	const int32 NumAdded = GetEntityStorageInterface().Acquire(Count, InOutEntities);
	testableEnsureMsgf(NumAdded == Count, "Failed to reserve %d entities, was able to only reserve %d", Count, NumAdded);

	return MakeArrayView(InOutEntities.GetData() + Index, NumAdded);
}

int32 FMassEntityManager::BatchReserveEntities(TArrayView<FMassEntityHandle> InOutEntities)
{
	return GetEntityStorageInterface().Acquire(InOutEntities);
}

TSharedRef<FMassEntityManager::FEntityCreationContext> FMassEntityManager::BatchBuildEntities(
	const FMassArchetypeEntityCollectionWithPayload& EncodedEntitiesWithPayload
	, const FMassFragmentBitSet& FragmentsAffected
	, const FMassArchetypeSharedFragmentValues& SharedFragmentValues
	, const FMassArchetypeCreationParams& CreationParams)
{
	CHECK_SYNC_API_RETURN(return FMassObserverManager::FCreationContext::DebugCreateDummyCreationContext());
	check(SharedFragmentValues.IsSorted());

	FMassArchetypeCompositionDescriptor Composition(FragmentsAffected, FMassTagBitSet(), FMassChunkFragmentBitSet(), FMassSharedFragmentBitSet(), FMassConstSharedFragmentBitSet());
	for (const FConstSharedStruct& SharedFragment : SharedFragmentValues.GetConstSharedFragments())
	{
		Composition.Add(SharedFragment.GetScriptStruct());
	}
	for (const FSharedStruct& SharedFragment : SharedFragmentValues.GetSharedFragments())
	{
		Composition.Add(SharedFragment.GetScriptStruct());
	}

	return BatchBuildEntities(EncodedEntitiesWithPayload, MoveTemp(Composition), SharedFragmentValues, CreationParams);
}

TSharedRef<FMassEntityManager::FEntityCreationContext> FMassEntityManager::BatchBuildEntities(const FMassArchetypeEntityCollectionWithPayload& EncodedEntitiesWithPayload
	, const FMassArchetypeCompositionDescriptor& Composition
	, const FMassArchetypeSharedFragmentValues& SharedFragmentValues, const FMassArchetypeCreationParams& CreationParams)
{
	return BatchBuildEntities(EncodedEntitiesWithPayload, Composition.GetElementsBitSet(), SharedFragmentValues, CreationParams);
}

TSharedRef<FMassEntityManager::FEntityCreationContext> FMassEntityManager::BatchBuildEntities(
	const FMassArchetypeEntityCollectionWithPayload& EncodedEntitiesWithPayload
	, const FMassElementBitSet& Composition
	, const FMassArchetypeSharedFragmentValues& SharedFragmentValues
	, const FMassArchetypeCreationParams& CreationParams)
{
	CHECK_SYNC_API_RETURN(return FMassObserverManager::FCreationContext::DebugCreateDummyCreationContext());

	TRACE_CPUPROFILER_EVENT_SCOPE(Mass_BatchBuildEntities);

	FMassArchetypeEntityCollection::FEntityRangeArray TargetArchetypeEntityRanges;

	// "built" entities case, this is verified during FMassArchetypeEntityCollectionWithPayload construction
	FMassArchetypeHandle TargetArchetypeHandle = CreateArchetype(Composition, CreationParams);
	check(TargetArchetypeHandle.IsValid());

	// there are some extra steps in creating EncodedEntities from the original given entity handles and then back
	// to handles here, but this way we're consistent in how stuff is handled, and there are some slight benefits
	// to having entities ordered by their index (like accessing the Entities data below).
	TArray<FMassEntityHandle> EntityHandles;
	UE::Mass::Private::ConvertArchetypelessSubchunksIntoEntityHandles(EncodedEntitiesWithPayload.GetEntityCollection().GetRanges(), EntityHandles);

	if (!EntityHandles.IsEmpty())
	{
		// since the handles encoded via FMassArchetypeEntityCollectionWithPayload miss the SerialNumber we need to update it
		// before passing over the new archetype. Thankfully we need to iterate over all the entity handles anyway
		// to update the manager's information on these entities (stored in FMassEntityManager::Entities)
		for (FMassEntityHandle& Entity : EntityHandles)
		{
			check(GetEntityStorageInterface().IsValidIndex(Entity.Index));

			const UE::Mass::IEntityStorageInterface::EEntityState EntityState = GetEntityStorageInterface().GetEntityState(Entity.Index);
			checkf(EntityState == UE::Mass::IEntityStorageInterface::EEntityState::Reserved, TEXT("Trying to build entities that are not reserved. Check all handles are reserved or consider using BatchCreateEntities"));

			const int32 SerialNumber = GetEntityStorageInterface().GetSerialNumber(Entity.Index);
			Entity.SerialNumber = SerialNumber;

			GetEntityStorageInterface().SetArchetypeFromShared(Entity.Index, TargetArchetypeHandle.DataPtr);
		}

		PrepareArchetypeForAdd(*TargetArchetypeHandle.DataPtr);
	}
	TargetArchetypeHandle.DataPtr->BatchAddEntities(EntityHandles, SharedFragmentValues, TargetArchetypeEntityRanges);
	UE_TRACE_MASS_ENTITIES_CREATED(EntityHandles, *TargetArchetypeHandle.DataPtr.Get());

	if (EncodedEntitiesWithPayload.GetPayload().IsEmpty() == false)
	{
		// at this point all the entities are in the target archetype, we can set the values
		// note that even though the "subchunk" information could have changed the order of entities is the same and
		// corresponds to the order in FMassArchetypeEntityCollectionWithPayload's payload
		UE::Mass::Debug::FScopedSparseElementCreation SparseElementCreation;
		const bool bAllValuesApplied = TargetArchetypeHandle.DataPtr->BatchSetFragmentValues(TargetArchetypeEntityRanges
			, EncodedEntitiesWithPayload.GetPayload());
		UE_CLOGF(bAllValuesApplied == false, LogMass, Error
			, "%hs: fragment value application refused, on an invalid entity range or on the ranges' resolved total disagreeing with the payload size; every entity in the batch keeps default values"
			, __FUNCTION__);
	}

	// With this call we're either creating a fresh context populated with EntityHandles, or it will append
	// EntityHandles to active context.
	// Not creating the context sooner since we want to reuse TargetArchetypeEntityRanges by moving it over to the context.
	// Note that we can afford to create this context so late since all previous operations were on the archetype level
	// and as such won't cause observers triggering (which usually is prevented by context's existence), and that we
	// strongly assume the all entity creation/building (not to be mistaken with "reserving") takes place in a single thread
	// @todo add checks/ensures enforcing the assumption mentioned above.
	return ObserverManager.GetOrMakeCreationContext(EntityHandles, FMassArchetypeEntityCollection(TargetArchetypeHandle, MoveTemp(TargetArchetypeEntityRanges)));
}

TSharedRef<FMassEntityManager::FEntityCreationContext> FMassEntityManager::BatchCreateReservedEntities(const FMassArchetypeHandle& ArchetypeHandle
	, const FMassArchetypeSharedFragmentValues& SharedFragmentValues, TConstArrayView<FMassEntityHandle> ReservedEntities)
{
	CHECK_SYNC_API_RETURN(return FMassObserverManager::FCreationContext::DebugCreateDummyCreationContext());
	checkf(!ReservedEntities.IsEmpty(), TEXT("No reserved entities given to batch create."));

	TRACE_CPUPROFILER_EVENT_SCOPE(Mass_BatchCreateReservedEntities);

	return InternalBatchCreateReservedEntities(
		GetOrCreateSuitableArchetype(ArchetypeHandle, SharedFragmentValues.GetBitSet())
		, SharedFragmentValues, ReservedEntities, /*bCreateContext=*/true).ToSharedRef();
}

TSharedRef<FMassEntityManager::FEntityCreationContext> FMassEntityManager::BatchCreateEntities(const FMassArchetypeHandle& ArchetypeHandle
	, const FMassArchetypeSharedFragmentValues& SharedFragmentValues, const int32 Count, TArray<FMassEntityHandle>& InOutEntities)
{
	CHECK_SYNC_API_RETURN(return FMassObserverManager::FCreationContext::DebugCreateDummyCreationContext());
	testableCheckfReturn(ArchetypeHandle.IsValid(), return FMassObserverManager::FCreationContext::DebugCreateDummyCreationContext()
		, "%hs expecting a valid ArchetypeHandle", __FUNCTION__);

	TRACE_CPUPROFILER_EVENT_SCOPE(Mass_BatchCreateEntities);

	MASS_BREAKPOINT(UE::Mass::Debug::FBreakpoint::CheckCreateEntityBreakpoints(ArchetypeHandle));

	TConstArrayView<FMassEntityHandle> ReservedEntities = BatchReserveEntities(Count, InOutEntities);

	return InternalBatchCreateReservedEntities(
		GetOrCreateSuitableArchetype(ArchetypeHandle, SharedFragmentValues.GetBitSet())
		, SharedFragmentValues, ReservedEntities, /*bCreateContext=*/true).ToSharedRef();
}

void FMassEntityManager::BatchCreateEntitiesAsyncUnsafe(const FMassArchetypeHandle& ArchetypeHandle
	, const FMassArchetypeSharedFragmentValues& SharedFragmentValues, const int32 Count, TArray<FMassEntityHandle>& InOutEntities)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Mass_BatchCreateEntitiesAsyncUnsafe);

	testableCheckfReturn(ArchetypeHandle.IsValid(), return, "%hs expecting a valid ArchetypeHandle", __FUNCTION__);

	MASS_BREAKPOINT(UE::Mass::Debug::FBreakpoint::CheckCreateEntityBreakpoints(ArchetypeHandle));

	TConstArrayView<FMassEntityHandle> ReservedEntities = BatchReserveEntities(Count, InOutEntities);

	InternalBatchCreateReservedEntities(ArchetypeHandle, SharedFragmentValues, ReservedEntities, /*bCreateContext=*/false);
}

TSharedPtr<FMassEntityManager::FEntityCreationContext> FMassEntityManager::InternalBatchCreateReservedEntities(const FMassArchetypeHandle& ArchetypeHandle
	, const FMassArchetypeSharedFragmentValues& SharedFragmentValues, TConstArrayView<FMassEntityHandle> ReservedEntities
	, const bool bCreateContext)
{
	// Functions calling into this one are required to verify that the archetype handle is valid
	FMassArchetypeData* ArchetypeData = FMassArchetypeHelper::ArchetypeDataFromHandle(ArchetypeHandle);
	checkf(ArchetypeData, TEXT("Functions calling into this one are required to verify that the archetype handle is valid"));

	MASS_BREAKPOINT(UE::Mass::Debug::FBreakpoint::CheckCreateEntityBreakpoints(ArchetypeHandle));

	if (!ReservedEntities.IsEmpty())
	{
		for (FMassEntityHandle Entity : ReservedEntities)
		{
			check(IsEntityValid(Entity));
			const UE::Mass::IEntityStorageInterface::EEntityState EntityState = GetEntityStorageInterface().GetEntityState(Entity.Index);
			checkf(EntityState == UE::Mass::IEntityStorageInterface::EEntityState::Reserved, TEXT("Trying to build entities that are not reserved. Check all handles are reserved or consider using BatchCreateEntities"));

			GetEntityStorageInterface().SetArchetypeFromShared(Entity.Index, ArchetypeHandle.DataPtr);
		}

		PrepareArchetypeForAdd(*ArchetypeData);
	}

	FMassArchetypeEntityCollection::FEntityRangeArray TargetArchetypeEntityRanges;
	ArchetypeData->BatchAddEntities(ReservedEntities, SharedFragmentValues, TargetArchetypeEntityRanges);

	UE_TRACE_MASS_ENTITIES_CREATED(ReservedEntities, *ArchetypeData)

	if (bCreateContext)
	{
		return ObserverManager.GetOrMakeCreationContext(ReservedEntities, FMassArchetypeEntityCollection(ArchetypeHandle, MoveTemp(TargetArchetypeEntityRanges)));
	}

	return nullptr;
}

void FMassEntityManager::DestroyEntity(FMassEntityHandle Entity)
{
	CHECK_SYNC_API();

	CheckIfEntityIsActive(Entity);

	FMassArchetypeData* Archetype = GetEntityStorageInterface().GetArchetype(Entity.Index);

	MASS_BREAKPOINT(UE::Mass::Debug::FBreakpoint::CheckDestroyEntityBreakpoints(Entity));

	if (Archetype)
	{
		ObserverManager.OnPreEntityDestroyed(Archetype->GetCompositionDescriptor(), Entity);
		Archetype->RemoveEntity(Entity);
		HandleArchetypeRemoval(*Archetype);
	}

	UE_TRACE_MASS_ENTITY_DESTROYED(Entity, *this)

	InternalReleaseEntity(Entity);
}

void FMassEntityManager::BatchDestroyEntities(TConstArrayView<FMassEntityHandle> InEntities)
{
	CHECK_SYNC_API();
	// A locked destroy delivers removals before the data goes on the game thread (see FMassObserverManager::OnCompositionChanged).
	checkf(ObserverManager.IsLocked() == false || IsInGameThread()
		, TEXT("%hs: destroying entities off the game thread while observers are locked prevents remove observers from running")
			TEXT(" before the data is gone.")
		, __FUNCTION__);

	TRACE_CPUPROFILER_EVENT_SCOPE(Mass_BatchDestroyEntities);

	MASS_BREAKPOINT(UE::Mass::Debug::FBreakpoint::CheckDestroyEntityBreakpoints(InEntities));

	// Stale handles are filtered out while building the collections. Reserved entities (valid handles not assigned
	// to any archetype yet) end up in an invalid-archetype collection that BatchDestroyEntityChunks releases
	// without observer notification.
	TArray<FMassArchetypeEntityCollection> Collections;
	UE::Mass::Utils::CreateEntityCollections(*this, InEntities, FMassArchetypeEntityCollection::FoldDuplicates, Collections);
	BatchDestroyEntityChunks(Collections);
}

void FMassEntityManager::BatchDestroyEntityChunks(const FMassArchetypeEntityCollection& EntityCollection)
{
	BatchDestroyEntityChunks(MakeArrayView(&EntityCollection, 1));
}

void FMassEntityManager::BatchDestroyEntityChunks(TConstArrayView<FMassArchetypeEntityCollection> Collections)
{
	CHECK_SYNC_API();
	// A locked destroy delivers removals before the data goes on the game thread (see FMassObserverManager::OnCompositionChanged).
	checkf(ObserverManager.IsLocked() == false || IsInGameThread()
		, TEXT("%hs: destroying entities off the game thread while observers are locked prevents remove observers from running")
			TEXT(" before the data is gone.")
		, __FUNCTION__);

	TRACE_CPUPROFILER_EVENT_SCOPE(Mass_BatchDestroyEntityChunks);

	TArray<FMassEntityHandle> EntitiesRemoved;
	FMassProcessingContext ProcessingContext(*this);

	for (const FMassArchetypeEntityCollection& EntityCollection : Collections)
	{
		EntitiesRemoved.Reset();
		if (EntityCollection.GetArchetype().IsValid() == false)
		{
			// A collection without an archetype represents reserved entities (not built yet, no fragment data).
			// There's nothing to notify observers about; releasing the handles is all that's needed.
			UE::Mass::Private::ConvertArchetypelessSubchunksIntoEntityHandles(EntityCollection.GetRanges(), EntitiesRemoved);
			GetEntityStorageInterface().ForceRelease(EntitiesRemoved);
		}
		else if (ensureMsgf(EntityCollection.IsUpToDate(), TEXT("Provided collection is out of date")))
		{
			ObserverManager.OnPreEntitiesDestroyed(ProcessingContext, EntityCollection);

			checkf(EntityCollection.IsUpToDate(), TEXT("Remove-type observers resulted in additional mutating of entity composition. This is not allowed."))

			FMassArchetypeData& ArchetypeData = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(EntityCollection.GetArchetype());
			ArchetypeData.BatchDestroyEntityChunks(EntityCollection.GetRanges(), EntitiesRemoved);
			HandleArchetypeRemoval(ArchetypeData);

			UE_TRACE_MASS_ENTITIES_DESTROYED(EntitiesRemoved, *this)

			GetEntityStorageInterface().Release(EntitiesRemoved);
		}
		// else: a valid-archetype collection that's out of date - a programmer error reported by the ensure above.
		// The ranges can no longer be trusted to identify the original entities, so no destruction is attempted.
	}
}

void FMassEntityManager::BatchGroupEntities(const UE::Mass::FArchetypeGroupHandle GroupHandle, TConstArrayView<FMassArchetypeEntityCollection> Collections)
{
	CHECK_SYNC_API();

	if (GroupHandle.IsValid() == false)
	{
		UE_LOGF(LogMass, Warning, "%s called with an invalid GroupHandle", __FUNCTION__);
		return;
	}

	TArray<FMassEntityHandle> EntitiesBeingMoved;

	for (const FMassArchetypeEntityCollection& EntityCollection : Collections)
	{
		if (EntityCollection.GetArchetype().IsValid())
		{
			FMassArchetypeData& CurrentArchetype = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(EntityCollection.GetArchetype());
			if (CurrentArchetype.IsInGroup(GroupHandle) == false)
			{
				UE::Mass::FArchetypeGroups NewGroups = CurrentArchetype.GetGroups();
				NewGroups.Add(GroupHandle);

				const FMassArchetypeHandle NewArchetypeHandle = InternalCreateSimilarArchetype(EntityCollection.GetArchetype().DataPtr, MoveTemp(NewGroups));

				EntitiesBeingMoved.Reset();
				PrepareArchetypeForAdd(*NewArchetypeHandle.DataPtr);
				CurrentArchetype.BatchMoveEntitiesToAnotherArchetype(EntityCollection, *NewArchetypeHandle.DataPtr.Get(), EntitiesBeingMoved
				// we need something like the following to support observers
				//, bTagsAddedAreObserved ? &NewArchetypeEntityRanges : nullptr
				);
				HandleArchetypeRemoval(CurrentArchetype);

				for (const FMassEntityHandle& Entity : EntitiesBeingMoved)
				{
					check(GetEntityStorageInterface().IsValidIndex(Entity.Index));
					GetEntityStorageInterface().SetArchetypeFromShared(Entity.Index, NewArchetypeHandle.DataPtr);
				}
			}
		}
	}
}

void FMassEntityManager::BatchGroupEntities(const UE::Mass::FArchetypeGroupHandle GroupHandle, TConstArrayView<FMassEntityHandle> InEntities)
{
	TArray<FMassArchetypeEntityCollection> Collections;
	UE::Mass::Utils::CreateEntityCollections(*this, InEntities, FMassArchetypeEntityCollection::FoldDuplicates, Collections);
	BatchGroupEntities(GroupHandle, Collections);
}

void FMassEntityManager::RemoveEntityFromGroupType(FMassEntityHandle EntityHandle, UE::Mass::FArchetypeGroupType GroupType)
{
	CHECK_SYNC_API();

	const FMassArchetypeHandle CurrentArchetypeHandle = GetArchetypeForEntity(EntityHandle);
	if (FMassArchetypeData* CurrentArchetype = CurrentArchetypeHandle.DataPtr.Get())
	{
		if (CurrentArchetype->IsInGroupOfType(GroupType))
		{
			const FMassArchetypeHandle NewArchetypeHandle = InternalCreateSimilarArchetype(CurrentArchetypeHandle.DataPtr, CurrentArchetype->GetGroups().Remove(GroupType));

			PrepareArchetypeForAdd(*NewArchetypeHandle.DataPtr);
			CurrentArchetype->MoveEntityToAnotherArchetype(EntityHandle, *NewArchetypeHandle.DataPtr.Get());
			HandleArchetypeRemoval(*CurrentArchetype);

			GetEntityStorageInterface().SetArchetypeFromShared(EntityHandle.Index, NewArchetypeHandle.DataPtr);
		}
	}
}

UE::Mass::FArchetypeGroupHandle FMassEntityManager::GetGroupForEntity(FMassEntityHandle EntityHandle, UE::Mass::FArchetypeGroupType GroupType) const
{
	if (FMassArchetypeData* CurrentArchetype = GetArchetypeForEntity(EntityHandle).DataPtr.Get())
	{
		return UE::Mass::FArchetypeGroupHandle(GroupType, CurrentArchetype->GetGroups().GetID(GroupType));
	}

	return UE::Mass::FArchetypeGroupHandle();
}

UE::Mass::FArchetypeGroupType FMassEntityManager::FindOrAddArchetypeGroupType(const FName GroupName)
{
	LLM_SCOPE_BYNAME(TEXT("Mass/EntityManager"));
	const int32* FoundGroupIndex = GroupNameToTypeIndex.Find(GroupName);
	if (LIKELY(FoundGroupIndex))
	{
		return UE::Mass::FArchetypeGroupType(*FoundGroupIndex);
	}

	const int32 NewGroupIndex = GroupTypes.Add(GroupName);
	GroupNameToTypeIndex.Add(GroupName, NewGroupIndex);
	return UE::Mass::FArchetypeGroupType(NewGroupIndex);
}

const UE::Mass::FArchetypeGroups& FMassEntityManager::GetGroupsForArchetype(const FMassArchetypeHandle& ArchetypeHandle) const
{
	if (ArchetypeHandle.IsValid() == false)
	{
		static UE::Mass::FArchetypeGroups DummyGroups;
		return DummyGroups;
	}

	return ArchetypeHandle.DataPtr->GetGroups();
}

void FMassEntityManager::AddFragmentToEntity(FMassEntityHandle Entity, TNotNull<const UScriptStruct*> FragmentType)
{
	CHECK_SYNC_API();

	CheckIfEntityIsActive(Entity);

	FMassFragmentBitSet AddedBits = InternalAddFragmentListToEntityChecked(Entity, FMassFragmentBitSet(FragmentType));

	ObserverManager.OnPostCompositionAdded(Entity, AddedBits);
}

void FMassEntityManager::AddFragmentToEntity(FMassEntityHandle Entity, TNotNull<const UScriptStruct*> FragmentType, const FStructInitializationCallback& Initializer)
{
	CHECK_SYNC_API();

	CheckIfEntityIsActive(Entity);

	FMassFragmentBitSet Fragments = InternalAddFragmentListToEntityChecked(Entity, FMassFragmentBitSet(FragmentType));
	FMassArchetypeData* CurrentArchetype = GetEntityStorageInterface().GetArchetype(Entity.Index);
	check(CurrentArchetype);
	void* FragmentData = CurrentArchetype->GetMutableFragmentDataForEntity(FragmentType, Entity);
	Initializer(FragmentData, *FragmentType);

	ObserverManager.OnPostCompositionAdded(Entity, Fragments);
}

void FMassEntityManager::AddFragmentListToEntity(FMassEntityHandle Entity, TConstArrayView<const UScriptStruct*> FragmentList)
{
	CHECK_SYNC_API();

	CheckIfEntityIsActive(Entity);

	const FMassElementBitSet AddedElements(InternalAddFragmentListToEntityChecked(Entity, FMassElementBitSet(FragmentList)));

	ObserverManager.OnPostCompositionAdded(Entity, AddedElements);
}

void FMassEntityManager::AddCompositionToEntity_GetDelta(FMassEntityHandle Entity, FMassArchetypeCompositionDescriptor& InOutDescriptor, const FMassArchetypeSharedFragmentValues* AddedSharedFragmentValues)
{
	CHECK_SYNC_API();

	CheckIfEntityIsActive(Entity);

	FMassArchetypeData* OldArchetype = GetEntityStorageInterface().GetArchetype(Entity.Index);
	check(OldArchetype);

	InOutDescriptor.Remove(OldArchetype->GetCompositionDescriptor());

	ensureMsgf(InOutDescriptor.HasAny<FMassChunkFragment>() == false, TEXT("Adding new chunk fragments is not supported"));
	ensureMsgf(InOutDescriptor.HasAny<FMassSharedFragment>() == false
		|| (AddedSharedFragmentValues && AddedSharedFragmentValues->DoesMatchComposition(InOutDescriptor))
		, TEXT("When adding new shared fragments it's required to provide values for said fragments"));

	if (InOutDescriptor.IsEmpty() == false)
	{
		// sparse elements live outside archetypes: only the regular part drives the archetype change, and sparse
		// elements the entity already has are filtered out of the add, the notification, and the out-delta
		const FMassElementBitSet SparseElements = InOutDescriptor.GetElementsBitSet().GetSparseElements();

		// observers are notified only about elements that actually landed on the entity, covering the archetype-move
		// failure path below too
		FMassElementBitSet AppliedElements;
		if (SparseElements.IsEmpty() == false)
		{
			const FMassElementBitSet NewSparseElements = SparseElements - OldArchetype->GetSparseElementsBitSetForEntity(Entity);
			if (NewSparseElements.IsEmpty() == false)
			{
				AddSparseElementsToEntity(Entity, NewSparseElements);
				AppliedElements = NewSparseElements;
			}
		}

		const FMassElementBitSet RegularElements = InOutDescriptor.GetElementsBitSet() - SparseElements;
		if (RegularElements.IsEmpty() == false)
		{
			FMassArchetypeCompositionDescriptor NewDescriptor = OldArchetype->GetCompositionDescriptor();
			NewDescriptor.Append(RegularElements);

			const FMassArchetypeHandle NewArchetypeHandle = CreateArchetype(NewDescriptor, FMassArchetypeCreationParams(*OldArchetype));

			if (ensure(NewArchetypeHandle.DataPtr.Get() != OldArchetype))
			{
				// Move the entity over
				FMassArchetypeData& NewArchetype = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(NewArchetypeHandle);
				NewArchetype.CopyDebugNamesFrom(*OldArchetype);
				PrepareArchetypeForAdd(NewArchetype);
				if (AddedSharedFragmentValues)
				{
					// we need to merge AddedSharedFragmentValues with OldArchetype's shared fragments
					FMassArchetypeSharedFragmentValues CurrentSharedFragment = OldArchetype->GetSharedFragmentValues(Entity);
					CurrentSharedFragment.Append(*AddedSharedFragmentValues);
					CurrentSharedFragment.Sort();
					OldArchetype->MoveEntityToAnotherArchetype(Entity, NewArchetype, &CurrentSharedFragment);
				}
				else
				{
					OldArchetype->MoveEntityToAnotherArchetype(Entity, NewArchetype);
				}
				HandleArchetypeRemoval(*OldArchetype);

				GetEntityStorageInterface().SetArchetypeFromShared(Entity.Index, NewArchetypeHandle.DataPtr);
				AppliedElements += RegularElements;
			}
		}

		if (AppliedElements.IsEmpty() == false)
		{
			ObserverManager.OnPostCompositionAdded(Entity, AppliedElements);
		}

		// the out-delta reports what landed on the entity, so it agrees with the notification above on the
		// archetype-move failure path as well
		InOutDescriptor = AppliedElements;
	}
}

void FMassEntityManager::RemoveCompositionFromEntity(FMassEntityHandle Entity, const FMassArchetypeCompositionDescriptor& InDescriptor)
{
	CHECK_SYNC_API();

	CheckIfEntityIsActive(Entity);

	if(InDescriptor.IsEmpty() == false)
	{
		FMassArchetypeData* OldArchetype = GetEntityStorageInterface().GetArchetype(Entity.Index);
		check(OldArchetype);

		FMassArchetypeCompositionDescriptor NewDescriptor = OldArchetype->GetCompositionDescriptor();
		NewDescriptor.Remove(InDescriptor);

		ensureMsgf(InDescriptor.HasAny<FMassChunkFragment>() == false, TEXT("Removing chunk fragments is not supported"));

		const bool bRegularElementsChange = NewDescriptor.IsEquivalent(OldArchetype->GetCompositionDescriptor()) == false;
		if (bRegularElementsChange)
		{
			// notified set excludes elements absent from the entity's composition, since those were never removed
			ObserverManager.OnPreCompositionRemoved(Entity, OldArchetype->GetCompositionBitSet().GetOverlap(InDescriptor.GetElementsBitSet()));

			const FMassArchetypeHandle NewArchetypeHandle = CreateArchetype(NewDescriptor, FMassArchetypeCreationParams(*OldArchetype));

			if (ensure(NewArchetypeHandle.DataPtr.Get() != OldArchetype))
			{
				// Move the entity over
				FMassArchetypeData& NewArchetype = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(NewArchetypeHandle);
				NewArchetype.CopyDebugNamesFrom(*OldArchetype);
				PrepareArchetypeForAdd(NewArchetype);
				if (InDescriptor.GetElementsBitSet().HasAnySharedElements() == false)
				{
					OldArchetype->MoveEntityToAnotherArchetype(Entity, NewArchetype);
				}
				else
				{
					// we need to remove the shared fragment values to match the new composition
					FMassArchetypeSharedFragmentValues CurrentSharedFragment = OldArchetype->GetSharedFragmentValues(Entity);
					CurrentSharedFragment.Remove(InDescriptor);
					CurrentSharedFragment.Sort();
					OldArchetype->MoveEntityToAnotherArchetype(Entity, NewArchetype, &CurrentSharedFragment);
				}
				HandleArchetypeRemoval(*OldArchetype);
				GetEntityStorageInterface().SetArchetypeFromShared(Entity.Index, NewArchetypeHandle.DataPtr);
			}
		}

		// sparse element removal is unobserved here, consistent with every sibling removal path in this class
		const FMassElementBitSet SparseElements = InDescriptor.GetElementsBitSet().GetSparseElements();
		if (SparseElements.IsEmpty() == false)
		{
			// if regular elements got removed then the entity's archetype has changed
			FMassArchetypeData* CurrentArchetype = bRegularElementsChange
				? GetEntityStorageInterface().GetArchetype(Entity.Index)
				: OldArchetype;
			check(CurrentArchetype);

			CurrentArchetype->RemoveSparseElementFromEntity(Entity, SparseElements);
		}
	}
}

FMassArchetypeCompositionDescriptor FMassEntityManager::GetArchetypeComposition(const FMassArchetypeHandle& ArchetypeHandle) const
{
	const FMassArchetypeData& ArchetypeData = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(ArchetypeHandle);
	return ArchetypeData.GetCompositionDescriptor();
}

bool FMassEntityManager::InternalBuildEntity(FMassEntityHandle Entity, const FMassArchetypeHandle& ArchetypeHandle
	, const FMassArchetypeSharedFragmentValues& SharedFragmentValues)
{
	// BuildEntity and BuildEntityAsyncUnsafe pass a caller-supplied handle straight through. Index 0 is the reserved
	// sentinel, so an unset handle would corrupt it.
	if (!testableEnsureMsgf(Entity.IsSet(), "%hs: entity handle is expected to be set", __FUNCTION__))
	{
		return false;
	}

	const TSharedPtr<FMassArchetypeData>& NewArchetype = ArchetypeHandle.DataPtr;
	GetEntityStorageInterface().SetArchetypeFromShared(Entity.Index, ArchetypeHandle.DataPtr);
	PrepareArchetypeForAdd(*NewArchetype);
	NewArchetype->AddEntity(Entity, SharedFragmentValues);

	UE_TRACE_MASS_ENTITY_CREATED(Entity, *NewArchetype)
	ObserverManager.OnPostEntityCreated(Entity, NewArchetype->GetCompositionDescriptor());

	return true;
}

void FMassEntityManager::InternalReleaseEntity(FMassEntityHandle Entity)
{
	// ForceReleaseOne bypasses the serial number check, so an unset handle would put the reserved sentinel index
	// onto the free list to be handed out as an ordinary entity.
	if (!testableEnsureMsgf(Entity.IsSet(), "%hs: entity handle is expected to be set", __FUNCTION__))
	{
		return;
	}

	// Using force release by bypass serial number check since we have verified the validity of the handle earlier.
	GetEntityStorageInterface().ForceReleaseOne(Entity);
}

FMassElementBitSet FMassEntityManager::InternalAddFragmentListToEntityChecked(FMassEntityHandle Entity, const FMassElementBitSet& FragmentList)
{
	TSharedPtr<FMassArchetypeData>& OldArchetype = GetEntityStorageInterface().GetArchetypeAsShared(Entity.Index);
	check(OldArchetype);

	FMassElementBitSet SparseElements = FMassElementBitSet::GetAllSparseElements() & FragmentList;
	FMassElementBitSet RegularElements = FragmentList - SparseElements;

	FMassFragmentBitSet NewFragments = RegularElements - OldArchetype->GetCompositionBitSet();
	if (NewFragments.IsEmpty() == false)
	{
		InternalAddFragmentListToEntity(Entity, NewFragments);
	}
	if (SparseElements.IsEmpty() == false)
	{
		AddSparseElementsToEntity(Entity, SparseElements);
	}

	return NewFragments + SparseElements;
}

void FMassEntityManager::InternalAddFragmentListToEntity(FMassEntityHandle Entity, const FMassElementBitSet& FragmentList)
{
	checkf(FragmentList.IsEmpty() == false, TEXT("%hs is intended for internal calls with non empty NewFragments parameter"), __FUNCTION__);
	check(GetEntityStorageInterface().IsValidIndex(Entity.Index));
	TSharedPtr<FMassArchetypeData>& OldArchetype = GetEntityStorageInterface().GetArchetypeAsShared(Entity.Index);
	check(OldArchetype.IsValid());

	// fetch or create the new archetype
	const FMassArchetypeHandle NewArchetypeHandle = CreateArchetype(OldArchetype, FragmentList);
	checkf(NewArchetypeHandle.DataPtr != OldArchetype, TEXT("%hs is intended for internal calls with non overlapping fragment list."), __FUNCTION__);

	// Move the entity over
	FMassArchetypeData& NewArchetype = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(NewArchetypeHandle);
	NewArchetype.CopyDebugNamesFrom(*OldArchetype);
	PrepareArchetypeForAdd(NewArchetype);
	OldArchetype->MoveEntityToAnotherArchetype(Entity, NewArchetype);
	HandleArchetypeRemoval(*OldArchetype);

	GetEntityStorageInterface().SetArchetypeFromShared(Entity.Index, NewArchetypeHandle.DataPtr);
}

template<UE::Mass::CStructType TStruct>
void FMassEntityManager::AddFragmentInstanceListToEntity(FMassEntityHandle Entity, TConstArrayView<TStruct> FragmentInstanceList)
{
	CHECK_SYNC_API();

	CheckIfEntityIsActive(Entity);
	checkf(FragmentInstanceList.Num() > 0, TEXT("Need to specify at least one fragment instances for this operation"));

	const FMassArchetypeCompositionDescriptor Descriptor(InternalAddFragmentListToEntityChecked(Entity, FMassFragmentBitSet(FragmentInstanceList)));

	FMassArchetypeData* CurrentArchetype = GetEntityStorageInterface().GetArchetype(Entity.Index);
	check(CurrentArchetype);
	CurrentArchetype->SetFragmentsData(Entity, FragmentInstanceList);

	ObserverManager.OnPostCompositionAdded(Entity, Descriptor);
}

void FMassEntityManager::RemoveFragmentFromEntity(FMassEntityHandle Entity, const UScriptStruct* FragmentType)
{
	RemoveFragmentListFromEntity(Entity, MakeArrayView(&FragmentType, 1));
}

void FMassEntityManager::RemoveFragmentListFromEntity(FMassEntityHandle EntityHandle, TConstArrayView<const UScriptStruct*> FragmentList)
{
	CHECK_SYNC_API();

	CheckIfEntityIsActive(EntityHandle);

	FMassArchetypeData* OldArchetype = GetEntityStorageInterface().GetArchetype(EntityHandle.Index);
	check(OldArchetype);

	const FMassElementBitSet FragmentsToRemove(FragmentList);
	const FMassElementBitSet SparseElements = FragmentsToRemove.GetSparseElements();
	const bool bRegularFragmentsChange = OldArchetype->GetCompositionBitSet().HasAny(FragmentsToRemove);

	if (bRegularFragmentsChange)
	{
		// If all the fragments got removed this will result in fetching of the empty archetype
		const FMassArchetypeCompositionDescriptor NewComposition(OldArchetype->GetCompositionBitSet() - FragmentsToRemove);
		const FMassArchetypeHandle NewArchetypeHandle = CreateArchetype(NewComposition, FMassArchetypeCreationParams(*OldArchetype));

		// Find overlap.  It isn't guaranteed that the old archetype has all the fragments being removed.
		ObserverManager.OnPreCompositionRemoved(EntityHandle, OldArchetype->GetCompositionBitSet().GetOverlap(FragmentsToRemove));

		// Move the entity over and its new shared fragments
		FMassArchetypeData& NewArchetype = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(NewArchetypeHandle);
		NewArchetype.CopyDebugNamesFrom(*OldArchetype);
		const FMassArchetypeSharedFragmentValues& OldSharedFragmentValues = OldArchetype->GetSharedFragmentValues(EntityHandle.Index);
		FMassArchetypeSharedFragmentValues NewSharedFragmentValues(OldSharedFragmentValues);
		NewSharedFragmentValues.Remove(FragmentsToRemove.GetSharedFragments());
		// @Todo, optimization, sorting should not be required when only removing elements.
		NewSharedFragmentValues.Sort();

		PrepareArchetypeForAdd(NewArchetype);
		OldArchetype->MoveEntityToAnotherArchetype(EntityHandle, NewArchetype, &NewSharedFragmentValues);
		HandleArchetypeRemoval(*OldArchetype);

		GetEntityStorageInterface().SetArchetypeFromShared(EntityHandle.Index, NewArchetypeHandle.DataPtr);
	}
	if (SparseElements.IsEmpty() == false)
	{
		// if there were regular fragments removed then the entity's archetype has changed.
		FMassArchetypeData* CurrentArchetype = bRegularFragmentsChange
			? GetEntityStorageInterface().GetArchetype(EntityHandle.Index)
			: OldArchetype;

		check(CurrentArchetype);

		CurrentArchetype->RemoveSparseElementFromEntity(EntityHandle, SparseElements);
	}
}

void FMassEntityManager::SwapTagsForEntity(FMassEntityHandle Entity, TNotNull<const UScriptStruct*> OldTagType, TNotNull<const UScriptStruct*> NewTagType)
{
	CHECK_SYNC_API();

	checkf(UE::Mass::IsA<FMassTag>(OldTagType), TEXT("%hs works only with tags while '%s' is not one."), __FUNCTION__, *GetPathNameSafe(OldTagType));
	checkf(UE::Mass::IsA<FMassTag>(NewTagType), TEXT("%hs works only with tags while '%s' is not one."), __FUNCTION__, *GetPathNameSafe(NewTagType));

	if (OldTagType == NewTagType
		|| !ensureMsgf(UE::Mass::IsSparse(OldTagType) == false, TEXT("%hs: %s is a sparse element, not supported"), __FUNCTION__, *OldTagType->GetName())
		|| !ensureMsgf(UE::Mass::IsSparse(NewTagType) == false, TEXT("%hs: %s is a sparse element, not supported"), __FUNCTION__, *NewTagType->GetName()))
	{
		return;
	}

	CheckIfEntityIsActive(Entity);

	TSharedPtr<FMassArchetypeData>& CurrentArchetype = GetEntityStorageInterface().GetArchetypeAsShared(Entity.Index);
	check(CurrentArchetype);

	const FMassElementBitSet& OldCompositionBitSet = CurrentArchetype->GetCompositionBitSet();

	FMassElementBitSet NewCompositionBitSet = OldCompositionBitSet;
	NewCompositionBitSet.Remove(OldTagType);
	NewCompositionBitSet.Add(NewTagType);

	// equivalent composition means the entity already lacks OldTagType and has NewTagType: a no-op swap
	if (NewCompositionBitSet.IsEquivalent(OldCompositionBitSet))
	{
		return;
	}

	// the caller-supplied tags need not match the entity's composition: OldTagType may be absent and NewTagType may already be present.
	// Observers hear only about the halves that actually change.
	const FMassElementBitSet RemovedTag = OldCompositionBitSet.GetOverlap(FMassElementBitSet(OldTagType));
	const FMassElementBitSet AddedTag = FMassElementBitSet(NewTagType) - OldCompositionBitSet;

	const FMassArchetypeHandle NewArchetypeHandle = InternalCreateSimilarArchetype(CurrentArchetype, MoveTemp(NewCompositionBitSet));
	checkSlow(NewArchetypeHandle.IsValid());

	if (RemovedTag.IsEmpty() == false)
	{
		ObserverManager.OnPreCompositionRemoved(Entity, RemovedTag);
	}

	// Move the entity over
	PrepareArchetypeForAdd(*NewArchetypeHandle.DataPtr);
	CurrentArchetype->MoveEntityToAnotherArchetype(Entity, *NewArchetypeHandle.DataPtr.Get());
	HandleArchetypeRemoval(*CurrentArchetype);

	// Change the entity archetype
	GetEntityStorageInterface().SetArchetypeFromShared(Entity.Index, NewArchetypeHandle.DataPtr);

	if (AddedTag.IsEmpty() == false)
	{
		ObserverManager.OnPostCompositionAdded(Entity, AddedTag);
	}
}

void FMassEntityManager::AddTagToEntity(FMassEntityHandle Entity, TNotNull<const UScriptStruct*> TagType)
{
	CHECK_SYNC_API();
	checkf(UE::Mass::IsA<FMassTag>(TagType), TEXT("%hs works only with tags while '%s' is not one."), __FUNCTION__, *GetPathNameSafe(TagType));

	CheckIfEntityIsActive(Entity);

	if (UE::Mass::IsSparse(TagType) == false)
	{
		TSharedPtr<FMassArchetypeData>& CurrentArchetype = GetEntityStorageInterface().GetArchetypeAsShared(Entity.Index);
		check(CurrentArchetype);

		if (CurrentArchetype->HasTagType(TagType) == false)
		{
			FMassElementBitSet NewCompositionBitSet = CurrentArchetype->GetCompositionBitSet();
			NewCompositionBitSet.Add(TagType);
			const FMassArchetypeHandle NewArchetypeHandle = InternalCreateSimilarArchetype(CurrentArchetype, MoveTemp(NewCompositionBitSet));
			checkSlow(NewArchetypeHandle.IsValid());

			// Move the entity over
			PrepareArchetypeForAdd(*NewArchetypeHandle.DataPtr);
			CurrentArchetype->MoveEntityToAnotherArchetype(Entity, *NewArchetypeHandle.DataPtr.Get());
			HandleArchetypeRemoval(*CurrentArchetype);
			GetEntityStorageInterface().SetArchetypeFromShared(Entity.Index, NewArchetypeHandle.DataPtr);

			ObserverManager.OnPostCompositionAdded(Entity, FMassElementBitSet(TagType));
		}
	}
	else
	{
		FStructView _ = AddSparseElementToEntity(Entity, TagType);
	}
}

void FMassEntityManager::RemoveTagFromEntity(FMassEntityHandle Entity, TNotNull<const UScriptStruct*> TagType)
{
	CHECK_SYNC_API();
	checkf(UE::Mass::IsA<FMassTag>(TagType), TEXT("%hs works only with tags while '%s' is not one."), __FUNCTION__, *GetPathNameSafe(TagType));

	CheckIfEntityIsActive(Entity);

	if (UE::Mass::IsSparse(TagType) == false)
	{
		TSharedPtr<FMassArchetypeData>& CurrentArchetype = GetEntityStorageInterface().GetArchetypeAsShared(Entity.Index);
		check(CurrentArchetype);

		if (CurrentArchetype->HasTagType(TagType))
		{
			FMassElementBitSet TagDelta(TagType);
			FMassElementBitSet NewComposition = CurrentArchetype->GetCompositionBitSet() - TagDelta;

			ObserverManager.OnPreCompositionRemoved(Entity, MoveTemp(TagDelta));

			const FMassArchetypeHandle NewArchetypeHandle = InternalCreateSimilarArchetype(CurrentArchetype, MoveTemp(NewComposition));
			checkSlow(NewArchetypeHandle.IsValid());

			// Move the entity over
			PrepareArchetypeForAdd(*NewArchetypeHandle.DataPtr);
			CurrentArchetype->MoveEntityToAnotherArchetype(Entity, *NewArchetypeHandle.DataPtr.Get());
			HandleArchetypeRemoval(*CurrentArchetype);
			GetEntityStorageInterface().SetArchetypeFromShared(Entity.Index, NewArchetypeHandle.DataPtr);
		}
	}
	else
	{
		RemoveSparseElementFromEntity(Entity, TagType);
	}
}

FStructView FMassEntityManager::AddSparseElementToEntity(FMassEntityHandle EntityHandle, TNotNull<const UScriptStruct*> ElementType)
{
	CHECK_SPARSE_ELEMENT(ElementType);

	CHECK_SYNC_API_RETURN(return {});
	CheckIfEntityIsActive(EntityHandle);

	TSharedPtr<FMassArchetypeData>& CurrentArchetype = GetEntityStorageInterface().GetArchetypeAsShared(EntityHandle.Index);
	check(CurrentArchetype);

	const UE::Mass::Private::FScopedSparseElementCreationIfCreatingEntities SparseElementCreation(*this);
	return CurrentArchetype->AddSparseElementToEntity(EntityHandle, ElementType);
}

void FMassEntityManager::AddSparseElementsToEntity(FMassEntityHandle EntityHandle, const FMassElementBitSet& ElementsBitset)
{
	CHECK_SYNC_API_RETURN(return);
	CheckIfEntityIsActive(EntityHandle);

	TSharedPtr<FMassArchetypeData>& CurrentArchetype = GetEntityStorageInterface().GetArchetypeAsShared(EntityHandle.Index);
	check(CurrentArchetype);

	const UE::Mass::Private::FScopedSparseElementCreationIfCreatingEntities SparseElementCreation(*this);
	for (FMassElementBitSet::FIndexIterator It = ElementsBitset.GetIndexIterator(); It; ++It)
	{
		const UScriptStruct* SparseElementType = FMassElementBitSet::GetTypeAtIndex(*It);
		CA_ASSUME(SparseElementType);
		// assuming SparseElementType is indeed sparse, as tested by UE::Mass::IsSparse,
		// AddSparseElementToEntity will ensure that.
		FStructView _ = CurrentArchetype->AddSparseElementToEntity(EntityHandle, SparseElementType);
	}
}

void FMassEntityManager::RemoveSparseElementFromEntity(FMassEntityHandle EntityHandle, TNotNull<const UScriptStruct*> ElementType)
{
	CHECK_SPARSE_ELEMENT(ElementType);

	CHECK_SYNC_API();
	CheckIfEntityIsActive(EntityHandle);

	TSharedPtr<FMassArchetypeData>& CurrentArchetype = GetEntityStorageInterface().GetArchetypeAsShared(EntityHandle.Index);
	check(CurrentArchetype);

	CurrentArchetype->RemoveSparseElementFromEntity(EntityHandle, ElementType);
}

bool FMassEntityManager::DoesEntityHaveElement(FMassEntityHandle Entity, TNotNull<const UScriptStruct*> ElementType) const
{
	CHECK_ELEMENT(ElementType);

	CheckIfEntityIsActive(Entity);
	const TSharedPtr<FMassArchetypeData>& CurrentArchetype = GetEntityStorageInterface().GetArchetypeAsShared(Entity.Index);
	check(CurrentArchetype);
	if (UE::Mass::IsSparse(ElementType))
	{
		return CurrentArchetype->HasSparseElementForEntity(ElementType, Entity);
	}

	return CurrentArchetype->GetCompositionBitSet().Contains(ElementType);
}

void FMassEntityManager::BatchAddElementToEntities(TConstArrayView<FMassEntityHandle> Entities, TNotNull<const UScriptStruct*> ElementType)
{
	testableCheckfReturn(UE::Mass::Private::IsElement(ElementType)
		&& !UE::Mass::IsA<FMassSharedFragment>(ElementType)
		&& !UE::Mass::IsA<FMassConstSharedFragment>(ElementType)
		&& !UE::Mass::IsA<FMassChunkFragment>(ElementType)
		, return
		, "%hs: Only tags, fragments, and sparse elements can be added via this API."
			" Shared fragments require a value, chunk fragments require dedicated APIs."
			" Type provided: %ls"
		, __FUNCTION__, *ElementType->GetName());

	TArray<FMassArchetypeEntityCollection> EntityCollections;
	UE::Mass::Utils::CreateEntityCollections(*this, Entities, FMassArchetypeEntityCollection::EDuplicatesHandling::FoldDuplicates, EntityCollections);

	if (UE::Mass::IsSparse(ElementType))
	{
		BatchAddSparseElementToEntities(EntityCollections, ElementType);
	}
	else if (UE::Mass::IsA<FMassTag>(ElementType))
	{
		BatchChangeTagsForEntities(EntityCollections, FMassTagBitSet(ElementType), {});
	}
	else
	{
		BatchChangeFragmentCompositionForEntities(EntityCollections, FMassFragmentBitSet(ElementType), {});
	}
}

void FMassEntityManager::AddElementToEntity(FMassEntityHandle EntityHandle, TNotNull<const UScriptStruct*> ElementType)
{
	testableCheckfReturn(UE::Mass::Private::IsElement(ElementType)
		&& !UE::Mass::IsA<FMassSharedFragment>(ElementType)
		&& !UE::Mass::IsA<FMassConstSharedFragment>(ElementType)
		&& !UE::Mass::IsA<FMassChunkFragment>(ElementType)
		, return
		, "%hs: Only tags, fragments, and sparse elements can be added via this API."
			" Shared fragments require a value, chunk fragments require dedicated APIs."
			" Type provided: %ls"
		, __FUNCTION__, *ElementType->GetName());

	if (UE::Mass::IsSparse(ElementType))
	{
		TSharedPtr<FMassArchetypeData>& CurrentArchetype = GetEntityStorageInterface().GetArchetypeAsShared(EntityHandle.Index);
		checkf(CurrentArchetype, TEXT("Entity (ID: %d, SN:%d) not assigned an archetype yet"), EntityHandle.Index, EntityHandle.SerialNumber);

		const UE::Mass::Private::FScopedSparseElementCreationIfCreatingEntities SparseElementCreation(*this);
		FStructView _ = CurrentArchetype->AddSparseElementToEntity(EntityHandle, ElementType);
	}
	else if (UE::Mass::IsA<FMassTag>(ElementType))
	{
		AddTagToEntity(EntityHandle, ElementType);
	}
	else
	{
		AddFragmentToEntity(EntityHandle, ElementType);
	}
}

void FMassEntityManager::BatchRemoveElementFromEntities(TConstArrayView<FMassEntityHandle> Entities, TNotNull<const UScriptStruct*> ElementType)
{
	CHECK_ELEMENT(ElementType);

	TArray<FMassArchetypeEntityCollection> EntityCollections;
	UE::Mass::Utils::CreateEntityCollections(*this, Entities, FMassArchetypeEntityCollection::EDuplicatesHandling::FoldDuplicates, EntityCollections);
	if (UE::Mass::IsSparse(ElementType))
	{
		BatchRemoveSparseElementFromEntities(EntityCollections, ElementType);
	}
	else if (UE::Mass::IsA<FMassTag>(ElementType))
	{
		BatchChangeTagsForEntities(EntityCollections, {}, FMassTagBitSet(ElementType));
	}
	else if (UE::Mass::IsA<FMassSharedFragment>(ElementType))
	{
		BatchRemoveSharedFragmentFromEntities(EntityCollections, FMassSharedFragmentBitSet(ElementType));
	}
	else if (UE::Mass::IsA<FMassConstSharedFragment>(ElementType))
	{
		BatchRemoveConstSharedFragmentFromEntities(EntityCollections, FMassConstSharedFragmentBitSet(ElementType));
	}
	else
	{
		BatchChangeFragmentCompositionForEntities(EntityCollections, {}, FMassFragmentBitSet(ElementType));
	}
}

void FMassEntityManager::RemoveElementFromEntity(FMassEntityHandle Entity, TNotNull<const UScriptStruct*> ElementType)
{
	CHECK_ELEMENT(ElementType);

	if (UE::Mass::IsSparse(ElementType))
	{
		RemoveSparseElementFromEntity(Entity, ElementType);
	}
	else if (UE::Mass::IsA<FMassTag>(ElementType))
	{
		RemoveTagFromEntity(Entity, ElementType);
	}
	else if (UE::Mass::IsA<FMassSharedFragment>(ElementType))
	{
		RemoveSharedFragmentFromEntity(Entity, ElementType);
	}
	else if (UE::Mass::IsA<FMassConstSharedFragment>(ElementType))
	{
		RemoveConstSharedFragmentFromEntity(Entity, ElementType);
	}
	else
	{
		RemoveFragmentFromEntity(Entity, ElementType);
	}
}

bool FMassEntityManager::SwapConstSharedFragmentForEntity(const FMassEntityHandle Entity, const FConstSharedStruct& InConstSharedFragment
	, const EMassSharedFragmentSwapNotification Notification)
{
	CHECK_SYNC_API_RETURN(return false);

	if (!ensureMsgf(InConstSharedFragment.IsValid(), TEXT("%hs parameter Fragment is expected to be valid"), __FUNCTION__))
	{
		return false;
	}

	if (!testableEnsureMsgf(ConstSharedFragmentsContainer.Find(InConstSharedFragment.GetScriptStruct()) != nullptr
		, "Provided shared struct requires to be registered first (i.e., GetOrCreateConstSharedFragment)"))
	{
		return false;
	}

	CheckIfEntityIsActive(Entity);

	FMassArchetypeData* CurrentArchetype = GetEntityStorageInterface().GetArchetypeAsShared(Entity.Index).Get();
	check(CurrentArchetype);

	const UScriptStruct* FragmentType = InConstSharedFragment.GetScriptStruct();
	if (!CurrentArchetype->GetCompositionBitSet().Contains(FragmentType))
	{
		AddConstSharedFragmentToEntity(Entity, InConstSharedFragment);
	}
	else if (Notification == EMassSharedFragmentSwapNotification::NotifyObservers)
	{
		// SetSharedFragmentsData notifies no observer; the replacement is reported as the type leaving and re-entering the entity.
		ObserverManager.OnPreCompositionRemoved(Entity, FMassArchetypeCompositionDescriptor(FMassElementBitSet{FragmentType}));

		CurrentArchetype->SetSharedFragmentsData(Entity, MakeArrayView<FConstSharedStruct>({ InConstSharedFragment }));

		ObserverManager.OnPostCompositionAdded(Entity, FMassElementBitSet(FragmentType));
	}
	else
	{
		CurrentArchetype->SetSharedFragmentsData(Entity, MakeArrayView<FConstSharedStruct>({ InConstSharedFragment }));
	}

	return true;
}

bool FMassEntityManager::AddConstSharedFragmentToEntity(const FMassEntityHandle Entity, const FConstSharedStruct& InConstSharedFragment)
{
	CHECK_SYNC_API_RETURN(return false);

	if (!ensureMsgf(InConstSharedFragment.IsValid(), TEXT("%hs parameter Fragment is expected to be valid"), __FUNCTION__))
	{
		return false;
	}

	if (!testableEnsureMsgf(ConstSharedFragmentsContainer.Find(InConstSharedFragment.GetScriptStruct()) != nullptr
		, "Provided shared struct requires to be registered first (i.e., GetOrCreateConstSharedFragment)"))
	{
		return false;
	}

	CheckIfEntityIsActive(Entity);

	FMassArchetypeData* CurrentArchetype = GetEntityStorageInterface().GetArchetypeAsShared(Entity.Index).Get();
	check(CurrentArchetype);

	const UScriptStruct* StructType = InConstSharedFragment.GetScriptStruct();
	CA_ASSUME(StructType);
	if (CurrentArchetype->GetCompositionDescriptor().Contains(StructType))
	{
		const FMassArchetypeSharedFragmentValues& SharedFragmentValues = CurrentArchetype->GetSharedFragmentValues(Entity);
		FConstSharedStruct ExistingConstSharedStruct = SharedFragmentValues.GetConstSharedFragmentStruct(StructType);
		if (ExistingConstSharedStruct == InConstSharedFragment || ExistingConstSharedStruct.CompareStructValues(InConstSharedFragment))
		{
			// nothing to do
			return true;
		}
		UE_LOGF(LogMass, Warning, "Changing shared fragment value of entities is not supported");
		return false;
	}

	FMassArchetypeCompositionDescriptor NewComposition(CurrentArchetype->GetCompositionDescriptor());
	NewComposition.Add(StructType);
	const FMassArchetypeHandle NewArchetypeHandle = CreateArchetype(NewComposition, FMassArchetypeCreationParams(*CurrentArchetype));
	check(NewArchetypeHandle.IsValid());
	FMassArchetypeData* NewArchetype = NewArchetypeHandle.DataPtr.Get();
	check(NewArchetype);

	NewArchetype->CopyDebugNamesFrom(*CurrentArchetype);

	const FMassArchetypeSharedFragmentValues& OldSharedFragmentValues = CurrentArchetype->GetSharedFragmentValues(Entity.Index);
	check(!OldSharedFragmentValues.ContainsType(StructType));
	FMassArchetypeSharedFragmentValues NewSharedFragmentValues(OldSharedFragmentValues);
	NewSharedFragmentValues.Add(InConstSharedFragment);
	NewSharedFragmentValues.Sort();

	// Move the entity over
	PrepareArchetypeForAdd(*NewArchetype);
	CurrentArchetype->MoveEntityToAnotherArchetype(Entity, *NewArchetype, &NewSharedFragmentValues);
	HandleArchetypeRemoval(*CurrentArchetype);

	// Change the entity archetype
	GetEntityStorageInterface().SetArchetypeFromShared(Entity.Index, NewArchetypeHandle.DataPtr);

	ObserverManager.OnPostCompositionAdded(Entity, FMassElementBitSet(StructType));

	return true;
}

bool FMassEntityManager::RemoveConstSharedFragmentFromEntity(const FMassEntityHandle Entity, TNotNull<const UScriptStruct*> ConstSharedFragmentType)
{
	CHECK_SYNC_API_RETURN(return false);

	if (!ensureMsgf(UE::Mass::IsA<FMassConstSharedFragment>(ConstSharedFragmentType), TEXT("%hs parameter ConstSharedFragmentType is expected to be a FMassConstSharedFragment"), __FUNCTION__))
	{
		return false;
	}

	CheckIfEntityIsActive(Entity);

	FMassArchetypeData* CurrentArchetype = GetEntityStorageInterface().GetArchetypeAsShared(Entity.Index).Get();
	check(CurrentArchetype);

	if (!CurrentArchetype->GetCompositionDescriptor().Contains(ConstSharedFragmentType))
	{
		// Nothing to do. Returning false to indicate nothing has been removed, as per function's documentation
		return false;
	}

	FMassArchetypeCompositionDescriptor NewComposition(CurrentArchetype->GetCompositionDescriptor());
	NewComposition.GetElementsBitSet().Remove(ConstSharedFragmentType);
	const FMassArchetypeHandle NewArchetypeHandle = CreateArchetype(NewComposition);
	check(NewArchetypeHandle.IsValid());
	FMassArchetypeData* NewArchetype = NewArchetypeHandle.DataPtr.Get();
	check(NewArchetype);

	NewArchetype->CopyDebugNamesFrom(*CurrentArchetype);

	const FMassArchetypeSharedFragmentValues& OldSharedFragmentValues = CurrentArchetype->GetSharedFragmentValues(Entity.Index);
	check(OldSharedFragmentValues.ContainsType(ConstSharedFragmentType));
	FMassArchetypeSharedFragmentValues NewSharedFragmentValues(OldSharedFragmentValues);

	const FMassConstSharedFragmentBitSet ToRemove(ConstSharedFragmentType);
	NewSharedFragmentValues.Remove(ToRemove);
	NewSharedFragmentValues.Sort();

	ObserverManager.OnPreCompositionRemoved(Entity, FMassElementBitSet(ToRemove));

	// Move the entity over
	PrepareArchetypeForAdd(*NewArchetype);
	CurrentArchetype->MoveEntityToAnotherArchetype(Entity, *NewArchetype, &NewSharedFragmentValues);
	HandleArchetypeRemoval(*CurrentArchetype);

	// Change the entity archetype
	GetEntityStorageInterface().SetArchetypeFromShared(Entity.Index, NewArchetypeHandle.DataPtr);

	return true;
}

bool FMassEntityManager::AddSharedFragmentToEntity(const FMassEntityHandle Entity, const FSharedStruct& InSharedFragment)
{
	CHECK_SYNC_API_RETURN(return false);

	if (!ensureMsgf(InSharedFragment.IsValid(), TEXT("%hs parameter Fragment is expected to be valid"), __FUNCTION__))
	{
		return false;
	}

	if (!testableEnsureMsgf(SharedFragmentsContainer.Find(InSharedFragment.GetScriptStruct()) != nullptr
		, "Provided shared struct requires to be registered first (i.e., GetOrCreateSharedFragment)"))
	{
		return false;
	}

	CheckIfEntityIsActive(Entity);

	FMassArchetypeData* CurrentArchetype = GetEntityStorageInterface().GetArchetypeAsShared(Entity.Index).Get();
	check(CurrentArchetype);

	const UScriptStruct* StructType = InSharedFragment.GetScriptStruct();
	CA_ASSUME(StructType);
	if (CurrentArchetype->GetCompositionBitSet().Contains(StructType))
	{
		const FMassArchetypeSharedFragmentValues& SharedFragmentValues = CurrentArchetype->GetSharedFragmentValues(Entity);
		FConstSharedStruct ExistingSharedStruct = SharedFragmentValues.GetSharedFragmentStruct(StructType);
		if (ExistingSharedStruct == InSharedFragment || ExistingSharedStruct.CompareStructValues(InSharedFragment))
		{
			// nothing to do
			return true;
		}
		UE_LOGF(LogMass, Warning, "Changing shared fragment value of entities is not supported");
		return false;
	}

	FMassArchetypeCompositionDescriptor NewComposition(CurrentArchetype->GetCompositionDescriptor());
	NewComposition.GetElementsBitSet().Add(StructType);
	const FMassArchetypeHandle NewArchetypeHandle = CreateArchetype(NewComposition, FMassArchetypeCreationParams(*CurrentArchetype));
	check(NewArchetypeHandle.IsValid());
	FMassArchetypeData* NewArchetype = NewArchetypeHandle.DataPtr.Get();
	check(NewArchetype);

	NewArchetype->CopyDebugNamesFrom(*CurrentArchetype);

	const FMassArchetypeSharedFragmentValues& OldSharedFragmentValues = CurrentArchetype->GetSharedFragmentValues(Entity.Index);
	check(!OldSharedFragmentValues.ContainsType(StructType));
	FMassArchetypeSharedFragmentValues NewSharedFragmentValues(OldSharedFragmentValues);
	NewSharedFragmentValues.Add(InSharedFragment);
	NewSharedFragmentValues.Sort();

	// Move the entity over
	PrepareArchetypeForAdd(*NewArchetype);
	CurrentArchetype->MoveEntityToAnotherArchetype(Entity, *NewArchetype, &NewSharedFragmentValues);
	HandleArchetypeRemoval(*CurrentArchetype);

	// Change the entity archetype
	GetEntityStorageInterface().SetArchetypeFromShared(Entity.Index, NewArchetypeHandle.DataPtr);

	ObserverManager.OnPostCompositionAdded(Entity, FMassElementBitSet(StructType));

	return true;
}

bool FMassEntityManager::RemoveSharedFragmentFromEntity(const FMassEntityHandle Entity, TNotNull<const UScriptStruct*> SharedFragmentType)
{
	CHECK_SYNC_API_RETURN(return false);

	if (!ensureMsgf(UE::Mass::IsA<FMassSharedFragment>(SharedFragmentType), TEXT("%hs parameter SharedFragmentType is expected to be a FMassSharedFragment"), __FUNCTION__))
	{
		return false;
	}

	CheckIfEntityIsActive(Entity);

	FMassArchetypeData* CurrentArchetype = GetEntityStorageInterface().GetArchetypeAsShared(Entity.Index).Get();
	check(CurrentArchetype);

	if (!CurrentArchetype->GetCompositionBitSet().Contains(SharedFragmentType))
	{
		// Nothing to do. Returning false to indicate nothing has been removed, as per function's documentation
		return false;
	}

	FMassArchetypeCompositionDescriptor NewComposition(CurrentArchetype->GetCompositionDescriptor());
	NewComposition.GetElementsBitSet().Remove(SharedFragmentType);
	const FMassArchetypeHandle NewArchetypeHandle = CreateArchetype(NewComposition);
	check(NewArchetypeHandle.IsValid());
	FMassArchetypeData* NewArchetype = NewArchetypeHandle.DataPtr.Get();
	check(NewArchetype);

	NewArchetype->CopyDebugNamesFrom(*CurrentArchetype);

	const FMassArchetypeSharedFragmentValues& OldSharedFragmentValues = CurrentArchetype->GetSharedFragmentValues(Entity.Index);
	check(OldSharedFragmentValues.ContainsType(SharedFragmentType));
	FMassArchetypeSharedFragmentValues NewSharedFragmentValues(OldSharedFragmentValues);

	const FMassSharedFragmentBitSet ToRemove(SharedFragmentType);
	NewSharedFragmentValues.Remove(ToRemove);
	NewSharedFragmentValues.Sort();

	ObserverManager.OnPreCompositionRemoved(Entity, FMassElementBitSet(ToRemove));

	// Move the entity over
	PrepareArchetypeForAdd(*NewArchetype);
	CurrentArchetype->MoveEntityToAnotherArchetype(Entity, *NewArchetype, &NewSharedFragmentValues);
	HandleArchetypeRemoval(*CurrentArchetype);

	// Change the entity archetype
	GetEntityStorageInterface().SetArchetypeFromShared(Entity.Index, NewArchetypeHandle.DataPtr);

	return true;
}

void FMassEntityManager::BatchChangeCompositionForEntities(TConstArrayView<FMassArchetypeEntityCollection> EntityCollections, const FMassElementBitSet& ElementsToAdd, const FMassElementBitSet& ElementsToRemove)
{
	// Adding shared or sparse element types via this overload is not supported -- shared fragments require
	// values (use the overload with FMassArchetypeSharedFragmentValues, or AddSharedFragmentToEntity),
	// sparse elements have separate storage, and chunk fragments require dedicated APIs.
	// Removing shared fragments is supported (extracted in the implementation and passed to BatchMoveEntitiesToAnotherArchetype).
	testableCheckfReturn(ElementsToAdd.ContainsOnlyTagsAndFragments() && ElementsToAdd.GetSparseElements().IsEmpty()
		, return
		, "%hs: ElementsToAdd contains shared, chunk, or sparse element types."
			" Only non-sparse tags and fragments can be added via this API."
		, __FUNCTION__);

	static const FMassArchetypeSharedFragmentValues EmptySharedValues;
	BatchChangeCompositionForEntities(EntityCollections, ElementsToAdd, ElementsToRemove, EmptySharedValues);
}

void FMassEntityManager::BatchChangeCompositionForEntities(
	TConstArrayView<FMassArchetypeEntityCollection> EntityCollections,
	const FMassElementBitSet& ElementsToAdd,
	const FMassElementBitSet& ElementsToRemove,
	const FMassArchetypeSharedFragmentValues& SharedFragmentValuesToAdd)
{
	CHECK_SYNC_API();

	TRACE_CPUPROFILER_EVENT_SCOPE(Mass_BatchChangeCompositionForEntitiesWithSharedFragments);

	testableCheckfReturn(ElementsToAdd.GetSparseElements().IsEmpty()
		, return
		, "%hs: ElementsToAdd contains sparse element types."
			" Sparse elements have separate storage and cannot be added via composition change."
		, __FUNCTION__);

	// Extract shared fragment removal bitsets for BatchMoveEntitiesToAnotherArchetype
	const FMassSharedFragmentBitSet SharedToRemove = ElementsToRemove.Get<FMassSharedFragmentBitSet>();
	const FMassConstSharedFragmentBitSet ConstSharedToRemove = ElementsToRemove.Get<FMassConstSharedFragmentBitSet>();
	const bool bRemoveSharedFragments = !SharedToRemove.IsEmpty() || !ConstSharedToRemove.IsEmpty();

	const bool bElementsAddedAreObserved = ObserverManager.HasObserversForBitSet(ElementsToAdd, EMassObservedOperation::AddElement);
	const bool bElementsRemovedAreObserved = ObserverManager.HasObserversForBitSet(ElementsToRemove, EMassObservedOperation::RemoveElement);

	for (const FMassArchetypeEntityCollection& Collection : EntityCollections)
	{
		if (FMassArchetypeData* CurrentArchetype = Collection.GetArchetype().DataPtr.Get())
		{
			FMassElementBitSet ElementsAdded;
			// an empty resulting composition is legal and resolves to the empty archetype, same as RemoveFragmentListFromEntity
			FMassElementBitSet NewComposition = CurrentArchetype->GetCompositionBitSet() + ElementsToAdd - ElementsToRemove;
			if (UNLIKELY(CurrentArchetype->GetCompositionBitSet().IsEquivalent(NewComposition)))
			{
				continue;
			}

			if (bElementsAddedAreObserved)
			{
				ElementsAdded = ElementsToAdd - CurrentArchetype->GetCompositionBitSet();
			}

			if (bElementsRemovedAreObserved)
			{
				FMassElementBitSet ElementsRemoved = ElementsToRemove.GetOverlap(CurrentArchetype->GetCompositionBitSet());
				if (ElementsRemoved.IsEmpty() == false)
				{
					ObserverManager.OnCompositionChanged(Collection, MoveTemp(ElementsRemoved), EMassObservedOperation::RemoveElement);
				}
			}

			FMassArchetypeHandle NewArchetypeHandle = InternalCreateSimilarArchetype(Collection.GetArchetype().DataPtr, MoveTemp(NewComposition));
			checkSlow(NewArchetypeHandle.IsValid());

			// Move the entity over; single move handles fragment/tag changes + shared fragment removal
			FMassArchetypeEntityCollection::FEntityRangeArray NewArchetypeEntityRanges;
			TArray<FMassEntityHandle> EntitiesBeingMoved;
			const bool bAddSharedFragments = !SharedFragmentValuesToAdd.IsEmpty();
			PrepareArchetypeForAdd(*NewArchetypeHandle.DataPtr);
			CurrentArchetype->BatchMoveEntitiesToAnotherArchetype(Collection, *NewArchetypeHandle.DataPtr.Get(), EntitiesBeingMoved
				, bElementsAddedAreObserved && (ElementsAdded.IsEmpty() == false) ? &NewArchetypeEntityRanges : nullptr
				, bAddSharedFragments ? &SharedFragmentValuesToAdd : nullptr
				, bRemoveSharedFragments ? &SharedToRemove : nullptr
				, bRemoveSharedFragments ? &ConstSharedToRemove : nullptr);
			HandleArchetypeRemoval(*CurrentArchetype);

			for (const FMassEntityHandle& Entity : EntitiesBeingMoved)
			{
				check(GetEntityStorageInterface().IsValidIndex(Entity.Index));

				GetEntityStorageInterface().SetArchetypeFromShared(Entity.Index, NewArchetypeHandle.DataPtr);
			}

			if (ElementsAdded.IsEmpty() == false)
			{
				ObserverManager.OnCompositionChanged(
					FMassArchetypeEntityCollection(NewArchetypeHandle, MoveTemp(NewArchetypeEntityRanges))
					, MoveTemp(ElementsAdded)
					, EMassObservedOperation::AddElement);
			}
		}
		else // only valid if there are fragments in NewComposition
		{
			FMassElementBitSet NewComposition = (ElementsToAdd - ElementsToRemove);
			BatchBuildEntities(FMassArchetypeEntityCollectionWithPayload(Collection), MoveTemp(NewComposition), SharedFragmentValuesToAdd);
		}
	}
}

void FMassEntityManager::MigrateEntitiesOffUnloadingTypes(const UE::Mass::FModuleUnloadContext& Context)
{
	checkf(IsInGameThread(), TEXT("%hs: the ledger's staged sweep and every mutation below are game-thread-owned"), __FUNCTION__);

	if (InitializationState != EInitializationState::Initialized)
	{
		return;
	}

	// the SafePoint veto upholds this for the ledger-driven path, and direct callers get the same gate
	if (!testableEnsureMsgf(CanMutateSynchronously() && IsFlushingCommands() == false
		, "%hs: called while synchronous mutation is unsafe (processing, off the game thread, or a flush in progress)", __FUNCTION__))
	{
		return;
	}

	// checked before the flush, so an event that kills no tracked element type leaves pending commands alone
	if (UE::Mass::GatherUnloadingElementTypes(Context).IsEmpty())
	{
		return;
	}

	// pending commands can carry dying-type bitsets and typed payloads
	// replaying them after the sweep would re-create the swept state, so they run now, while the types are valid,
	// the same ordering the phase coordinator uses at the boundary: commands before FlushDeferredSweep
	// the budget is well above FlushCommands' own, since an unload cascades cleanup through observer-deferred commands
	constexpr int32 UnloadFlushMaxIterations = 64;
	FlushCommandsImpl(UnloadFlushMaxIterations);
	// whatever a chain re-defers past that budget would otherwise run after the sweep
	// dropping every remaining command destroys the payloads while the types are still valid
	if (Defer().HasPendingCommands())
	{
		UE_LOGF(LogMass, Error
			, "ModuleUnload: %d commands still pending after the pre-sweep flush; dropping them, since they may carry unloading element types"
			, Defer().ActiveCommandsCounter);
		Defer().CancelCommands();
	}

	// re-gathered after the flush: a flushed command can register a dying-package type at a fresh tracker index
	const FMassElementBitSet DyingElements = UE::Mass::GatherUnloadingElementTypes(Context);

	// migration relies on the manifest-pass scrub rather than suppression: FMassObserverManager::OnModuleUnloadManifest runs before any stage
	// with the dying types' observed bits cleared for every operation, neither branch below notifies about them,
	// while surviving types' observers keep working
	testableEnsureMsgf(ObserverManager.HasObserversForBitSet(DyingElements, EMassObservedOperation::RemoveElement) == false
		&& ObserverManager.HasObserversForBitSet(DyingElements, EMassObservedOperation::DestroyEntity) == false
		, "%hs: dying element types still observed at the InstanceData stage - the observer manager's manifest-pass scrub runs before any stage"
		, __FUNCTION__);

	// pre-sweep count for telemetry only: the loop bound is re-evaluated on purpose
	// the migration's target lookup can mint archetypes mid-loop, and a freshly minted stripped composition fails the HasAny check cheaply
	const int32 NumPreexistingArchetypes = AllArchetypes.Num();
	int32 NumAffectedArchetypes = 0;
	for (int32 ArchetypeIndex = 0; ArchetypeIndex < AllArchetypes.Num(); ++ArchetypeIndex)
	{
		// by value: the batch calls below append to AllArchetypes and can reallocate it
		const TSharedPtr<FMassArchetypeData> Archetype = AllArchetypes[ArchetypeIndex];
		checkf(Archetype.IsValid(), TEXT("We never expect to get any invalid shared ptrs in AllArchetypes"));
		// archetype compositions never carry sparse bits (see CreateArchetype's NonSparseComposition), so dying
		// sparse element types are swept storage-wide after this loop instead
		if (Archetype->GetCompositionBitSet().HasAny(DyingElements) == false)
		{
			continue;
		}
		++NumAffectedArchetypes;

		// retired: its composition keeps the dying bits while its chunk-fragment templates lose them below,
		// and once a reload revives the quarantined tracker index its fragment configs name dead types,
		// so neither query matching nor entity creation's hash lookup may hand it out again
		// the AllArchetypes slot stays - the index-never-reused contract queries build on
		// retired ahead of the move-out, so its drain stays off the archetype memory reclaim list
		Archetype->MarkRetired();
		{
			const uint32 TypeHash = HashCombine(GetTypeHash(Archetype->GetCompositionBitSet()), GetTypeHash(UE::Mass::FArchetypeGroups()));
			if (TArray<TSharedPtr<FMassArchetypeData>>* HashRow = FragmentHashToArchetypeMap.Find(TypeHash))
			{
				HashRow->RemoveSingleSwap(Archetype, EAllowShrinking::No);
				if (HashRow->IsEmpty())
				{
					FragmentHashToArchetypeMap.Remove(TypeHash);
				}
			}
		}

		const int32 NumEntities = Archetype->GetNumEntities();
		if (NumEntities > 0)
		{
			const FMassArchetypeEntityCollection Collection(Archetype);
			const bool bCompositionDiesEntirely = (Archetype->GetCompositionBitSet() - DyingElements).IsEmpty();
			if (bCompositionDiesEntirely && UE::Mass::Tweakables::bDestroyEntitiesEmptiedByUnload)
			{
				// no observer fires here: every type in this composition is dying, and the manifest pass cleared their observed bits
				BatchDestroyEntityChunks(Collection);
				UE_LOGF(LogMass, Log, "ModuleUnload: destroyed %d entities of archetype %d - every element type in their composition is unloading"
					, NumEntities, ArchetypeIndex);
			}
			else
			{
				BatchChangeCompositionForEntities(MakeArrayView(&Collection, 1), FMassElementBitSet(), DyingElements);
				UE_LOGF(LogMass, Log, "ModuleUnload: migrated %d entities of archetype %d off unloading element types"
					, NumEntities, ArchetypeIndex);
			}
		}

		// guarded like the slack discard: pruning the templates under remaining entities would shift their chunks' fragment indices
		if (Archetype->GetNumEntities() == 0)
		{
			// the move-out freed the chunks, but the chunk-fragment templates survive them and hold typed defaults of the dying chunk-fragment types
			Archetype->RemoveChunkFragmentTemplatesOfTypes(DyingElements);
			// nothing refills a retired archetype, so its peak capacity would only come back when reclaim is disabled
			Archetype->DiscardDrainedSlack();
		}
		else
		{
			UE_LOGF(LogMass, Error
				, "ModuleUnload: %d entities stayed in retired archetype %d after the move-out; queries cached from now on no longer reach them"
				, Archetype->GetNumEntities(), ArchetypeIndex);
		}
		// an archetype already drained before the sweep can still be on the list
		DrainedArchetypes->Remove(*Archetype);
	}

	// chunks dropped their refs with the moves, but the manager's containers still host the dying types' shared
	// values, and the payload destructors need the live types
	ConstSharedFragmentsContainer.NeutralizeInstancesOfTypes(DyingElements);
	SharedFragmentsContainer.NeutralizeInstancesOfTypes(DyingElements);

	// sparse element instance data lives outside archetypes, keyed by entity index, and per-chunk presence bits
	// travel with migrated entities - both get swept storage-wide, over the freshly minted archetypes included
	const FMassElementBitSet DyingSparseElements = DyingElements.GetSparseElements();
	if (DyingSparseElements.IsEmpty() == false)
	{
		SparseElementsStorage.DropTypePools(DyingSparseElements);
		for (const TSharedPtr<FMassArchetypeData>& Archetype : AllArchetypes)
		{
			Archetype->RemoveSparseElementsPresence(DyingSparseElements);
		}
	}

	UE_LOGF(LogMass, Log, "ModuleUnload: entity manager sweep complete - %d of %d archetypes carried unloading element types"
		, NumAffectedArchetypes, NumPreexistingArchetypes);
}

void FMassEntityManager::BatchAddFragmentInstancesForEntities(TConstArrayView<FMassArchetypeEntityCollectionWithPayload> EntityCollections, const FMassFragmentBitSet& FragmentsAffected)
{
	static const FMassArchetypeSharedFragmentValues EmptySharedValues;
	BatchAddFragmentInstancesForEntities(EntityCollections, FragmentsAffected, FMassTagBitSet(), EmptySharedValues);
}

void FMassEntityManager::BatchAddFragmentInstancesForEntities(TConstArrayView<FMassArchetypeEntityCollectionWithPayload> EntityCollections
	, const FMassFragmentBitSet& FragmentsAffected, const FMassTagBitSet& TagsToAdd)
{
	static const FMassArchetypeSharedFragmentValues EmptySharedValues;
	BatchAddFragmentInstancesForEntities(EntityCollections, FragmentsAffected, TagsToAdd, EmptySharedValues);
}

void FMassEntityManager::BatchAddFragmentInstancesForEntities(TConstArrayView<FMassArchetypeEntityCollectionWithPayload> EntityCollections
	, const FMassFragmentBitSet& FragmentsAffected, const FMassArchetypeSharedFragmentValues& SharedFragmentValuesToAdd)
{
	BatchAddFragmentInstancesForEntities(EntityCollections, FragmentsAffected, FMassTagBitSet(), SharedFragmentValuesToAdd);
}

void FMassEntityManager::BatchAddFragmentInstancesForEntities(TConstArrayView<FMassArchetypeEntityCollectionWithPayload> EntityCollections
	, const FMassFragmentBitSet& FragmentsAffected, const FMassTagBitSet& TagsToAdd, const FMassArchetypeSharedFragmentValues& SharedFragmentValuesToAdd)
{
	CHECK_SYNC_API();

	TRACE_CPUPROFILER_EVENT_SCOPE(Mass_BatchAddFragmentInstancesForEntities);

	testableCheckfReturn(FMassElementBitSet(TagsToAdd).GetSparseElements().IsEmpty()
		, return
		, "%hs: TagsToAdd contains sparse tag types."
			" Sparse elements must be handled at the command level via BatchAddSparseElementToEntities before calling this function."
		, __FUNCTION__);

	// Sparse fragments are excluded from composition but their values are set via BatchSetFragmentValues.
	const FMassElementBitSet SparseElementsAffected = FragmentsAffected & FMassElementBitSet::GetAllSparseElements();
	const UE::Mass::Private::FScopedSparseElementCreationIfCreatingEntities SparseElementCreation(*this);
	FMassElementBitSet RegularFragmentsBits = FragmentsAffected;
	if (SparseElementsAffected.IsEmpty() == false)
	{
		RegularFragmentsBits -= SparseElementsAffected;
	}

	// here's the scenario:
	// * we get entities from potentially different archetypes
	// * adding a fragment instance consists of two operations: A) add fragment type & B) set fragment value
	//		* some archetypes might already have the "added" fragments so no need for step A
	//		* there might be an "empty" archetype in the mix - then step A results in archetype creation and assigning
	//		* if step A is required then the initial FMassArchetypeEntityCollection instance is no longer valid
	// * setting value can be done uniformly for all entities, remembering some might be in different chunks already
	// * @todo note that after adding fragment type some entities originally in different archetypes end up in the same
	//		archetype. This could be utilized as a basis for optimization. To be investigated.
	//
	const FMassElementBitSet AllRegularElementsToAdd = RegularFragmentsBits + TagsToAdd + SharedFragmentValuesToAdd.GetBitSet();
	const bool bElementsAddedAreObserved = ObserverManager.HasObserversForBitSet(AllRegularElementsToAdd, EMassObservedOperation::AddElement);

	for (const FMassArchetypeEntityCollectionWithPayload& EntityRangesWithPayload : EntityCollections)
	{
		FMassArchetypeHandle TargetArchetypeHandle = EntityRangesWithPayload.GetEntityCollection().GetArchetype();
		FMassArchetypeData* CurrentArchetype = TargetArchetypeHandle.DataPtr.Get();

		if (CurrentArchetype)
		{
			FMassArchetypeEntityCollection::FEntityRangeArray TargetArchetypeEntityRanges;
			FMassElementBitSet ElementsAdded;

			// New composition includes regular fragments, non-sparse tags, and shared fragment type bits
			FMassElementBitSet NewComposition = AllRegularElementsToAdd + CurrentArchetype->GetCompositionBitSet();

			if (CurrentArchetype->GetCompositionBitSet().IsEquivalent(NewComposition) == false)
			{
				if (bElementsAddedAreObserved)
				{
					ElementsAdded = AllRegularElementsToAdd - CurrentArchetype->GetCompositionBitSet();
				}

				FMassArchetypeHandle NewArchetypeHandle = InternalCreateSimilarArchetype(TargetArchetypeHandle.DataPtr, MoveTemp(NewComposition));
				checkSlow(NewArchetypeHandle.IsValid());

				TArray<FMassEntityHandle> EntitiesBeingMoved;
				const bool bAddSharedFragments = !SharedFragmentValuesToAdd.IsEmpty();
				PrepareArchetypeForAdd(*NewArchetypeHandle.DataPtr);
				CurrentArchetype->BatchMoveEntitiesToAnotherArchetype(EntityRangesWithPayload.GetEntityCollection(), *NewArchetypeHandle.DataPtr.Get()
					, EntitiesBeingMoved, &TargetArchetypeEntityRanges, bAddSharedFragments ? &SharedFragmentValuesToAdd : nullptr);
				HandleArchetypeRemoval(*CurrentArchetype);

				for (const FMassEntityHandle& Entity : EntitiesBeingMoved)
				{
					check(GetEntityStorageInterface().IsValidIndex(Entity.Index));
					GetEntityStorageInterface().SetArchetypeFromShared(Entity.Index, NewArchetypeHandle.DataPtr);
				}

				TargetArchetypeHandle = NewArchetypeHandle;
			}
			else
			{
				// @todo consider adding sparse elements to ElementsAdded once we start observing those.
				TargetArchetypeEntityRanges = EntityRangesWithPayload.GetEntityCollection().GetRanges();
				// The entity's composition already contains all target element types (including the shared fragment type bits from SharedFragmentValuesToAdd),
				// so no archetype move occurs. Updating shared fragment VALUES for already-present types requires a chunk move,
				// which BatchMoveEntitiesToAnotherArchetype does not support within the same archetype.
				// This matches the explicit limitation in BatchAddSharedFragmentsForEntities.
				testableCheckfReturn(SharedFragmentValuesToAdd.IsEmpty()
					, continue
					, "%hs: SharedFragmentValuesToAdd is non-empty but the entity composition is unchanged."
						" Updating shared fragment values for already-present types is not supported via this API."
					, __FUNCTION__);
			}

			// Set per-entity fragment values (order of entities is preserved through the move).
			// At this point all the entities are in the target archetype, we can set the values.
			// Note that even though the "subchunk" information could have changed, the order of entities is the same and
			// corresponds to the order in FMassArchetypeEntityCollectionWithPayload's payload
			// The payload must NOT contain tag arrays; tags have zero-size storage and are not in FragmentIndexMap.
			const bool bAllValuesApplied = TargetArchetypeHandle.DataPtr->BatchSetFragmentValues(TargetArchetypeEntityRanges
				, EntityRangesWithPayload.GetPayload());
			UE_CLOGF(bAllValuesApplied == false, LogMass, Error
				, "%hs: fragment value application refused, on an invalid entity range or on the ranges' resolved total disagreeing with the payload size; every entity in the batch keeps default values"
				, __FUNCTION__);

			if (bElementsAddedAreObserved && (ElementsAdded.IsEmpty() == false))
			{
				ObserverManager.OnCompositionChanged(
					FMassArchetypeEntityCollection(TargetArchetypeHandle, MoveTemp(TargetArchetypeEntityRanges))
					, MoveTemp(ElementsAdded)
					, EMassObservedOperation::AddElement);
			}
		}
		else
		{
			// Archetype-less entity: build with full composition (sparse elements handled at command level).
			// AllRegularElementsToAdd already combines non-sparse fragments, tags, and shared fragment type bits,
			// so a single path handles both the tag and no-tag cases.
			BatchBuildEntities(EntityRangesWithPayload, AllRegularElementsToAdd, SharedFragmentValuesToAdd);
		}
	}
}

void FMassEntityManager::BatchAddSharedFragmentsForEntities(TConstArrayView<FMassArchetypeEntityCollection> EntityCollections
	, const FMassArchetypeSharedFragmentValues& AddedFragmentValues)
{
	CHECK_SYNC_API();

	TRACE_CPUPROFILER_EVENT_SCOPE(Mass_BatchAddConstSharedFragmentForEntities);

	const FMassElementBitSet ElementsToAddBitSet = AddedFragmentValues.GetBitSet();
	const bool bElementsAddedAreObserved = ObserverManager.HasObserversForBitSet(ElementsToAddBitSet, EMassObservedOperation::AddElement);

	for (const FMassArchetypeEntityCollection& Collection : EntityCollections)
	{
		FMassArchetypeData* CurrentArchetype = Collection.GetArchetype().DataPtr.Get();
		testableCheckfReturn(CurrentArchetype, continue, "Adding shared fragments to archetype-less entities is not supported");

		FMassElementBitSet NewComposition(CurrentArchetype->GetCompositionBitSet());
		NewComposition += ElementsToAddBitSet;

		const FMassArchetypeHandle NewArchetypeHandle = CreateArchetype(NewComposition, FMassArchetypeCreationParams(*CurrentArchetype));
		check(NewArchetypeHandle.IsValid());
		FMassArchetypeData* NewArchetype = NewArchetypeHandle.DataPtr.Get();
		check(NewArchetype);
		if (!testableEnsureMsgf(CurrentArchetype != NewArchetype, "Setting shared fragment values without archetype change is not supported"))
		{
			UE_LOGF(LogMass, Warning, "Trying to set shared fragment values, without adding new shared fragments, is not supported.");
			continue;
		}

		// Compute BitSet of the elements actually added (i.e., not already present)
		FMassElementBitSet ElementsAdded;
		if (bElementsAddedAreObserved)
		{
			ElementsAdded = ElementsToAddBitSet - CurrentArchetype->GetCompositionBitSet();
		}

		TArray<FMassEntityHandle> EntitiesBeingMoved;
		FMassArchetypeEntityCollection::FEntityRangeArray NewArchetypeEntityRanges;

		PrepareArchetypeForAdd(*NewArchetype);
		CurrentArchetype->BatchMoveEntitiesToAnotherArchetype(Collection
			, *NewArchetype
			, EntitiesBeingMoved
			, !ElementsAdded.IsEmpty() ? &NewArchetypeEntityRanges : nullptr
			, &AddedFragmentValues);
		HandleArchetypeRemoval(*CurrentArchetype);

		for (const FMassEntityHandle& Entity : EntitiesBeingMoved)
		{
			check(GetEntityStorageInterface().IsValidIndex(Entity.Index));

			GetEntityStorageInterface().SetArchetypeFromShared(Entity.Index, NewArchetypeHandle.DataPtr);
		}

		if (!NewArchetypeEntityRanges.IsEmpty())
		{
			ObserverManager.OnCompositionChanged(
				FMassArchetypeEntityCollection(NewArchetypeHandle, MoveTemp(NewArchetypeEntityRanges))
				, MoveTemp(ElementsAdded)
				, EMassObservedOperation::AddElement);
		}
	}
}

void FMassEntityManager::BatchAddSparseElementToEntities(TConstArrayView<FMassArchetypeEntityCollection> EntityCollections, TNotNull<const UScriptStruct*> ElementType)
{
	CHECK_SPARSE_ELEMENT(ElementType);
	CHECK_SYNC_API();

	const UE::Mass::Private::FScopedSparseElementCreationIfCreatingEntities SparseElementCreation(*this);
	for (const FMassArchetypeEntityCollection& Collection : EntityCollections)
	{
		if (FMassArchetypeData* CurrentArchetype = Collection.GetArchetype().DataPtr.Get())
		{
			CurrentArchetype->BatchAddSparseElementToEntities(Collection, ElementType);
		}
	}
}

void FMassEntityManager::BatchAddSparseElementInstancesToEntities(TConstArrayView<FMassEntityHandle> Entities
	, TNotNull<const UScriptStruct*> ElementType, FStructArrayView&& Payload)
{
	CHECK_SPARSE_ELEMENT(ElementType);
	CHECK_SYNC_API();
	checkf(!UE::Mass::IsA<FMassTag>(ElementType), TEXT("%hs: tag types carry no payload; use BatchAddSparseElementToEntities"), __FUNCTION__);
	checkf(Payload.GetScriptStruct() == ElementType, TEXT("%hs: payload struct (%s) does not match ElementType (%s)"), __FUNCTION__
		, *GetNameSafe(Payload.GetScriptStruct()), *ElementType->GetName());
	checkf(Entities.Num() == Payload.Num(), TEXT("%hs: entity/payload count mismatch (%d vs %d)"), __FUNCTION__, Entities.Num(), Payload.Num());

	if (Entities.IsEmpty())
	{
		return;
	}

	// Group entities by archetype while preserving the caller's original ordering so payload index i
	// stays paired with Entities[i] inside each per-archetype range.
	// @todo we should use something like TInlineAllocator<4> here, but
	// FMassArchetypeEntityCollectionWithPayload::CreateEntityRangesWithPayload doesn't support it
	// at the moment - to be addressed
	TArray<FMassArchetypeEntityCollectionWithPayload> EntityCollections;
	TArray<FStructArrayView, TInlineAllocator<1>> MultiArray;
	MultiArray.Add(MoveTemp(Payload));
	FMassArchetypeEntityCollectionWithPayload::CreateEntityRangesWithPayload(*this, Entities
		, FMassArchetypeEntityCollection::FoldDuplicates, FMassGenericPayloadView(MultiArray), EntityCollections);

	const UE::Mass::Private::FScopedSparseElementCreationIfCreatingEntities SparseElementCreation(*this);
	for (FMassArchetypeEntityCollectionWithPayload& WithPayload : EntityCollections)
	{
		FMassArchetypeData* CurrentArchetype = WithPayload.GetEntityCollection().GetArchetype().DataPtr.Get();
		if (CurrentArchetype == nullptr)
		{
			continue;
		}
		FMassGenericPayloadViewSlice& Slice = WithPayload.GetPayload();
		checkf(Slice.Num() == 1, TEXT("%hs: payload slice expected to contain exactly one struct array view"), __FUNCTION__);
		const bool bPayloadApplied = CurrentArchetype->BatchAddSparseElementToEntities(WithPayload.GetEntityCollection(), ElementType, Slice[0]);
		UE_CLOGF(bPayloadApplied == false, LogMass, Error
			, "%hs: sparse element payload application was aborted on an invalid entity range", __FUNCTION__);
	}
}

void FMassEntityManager::BatchRemoveSparseElementFromEntities(TConstArrayView<FMassArchetypeEntityCollection> EntityCollections, TNotNull<const UScriptStruct*> ElementType)
{
	CHECK_SPARSE_ELEMENT(ElementType);
	CHECK_SYNC_API();

	for (const FMassArchetypeEntityCollection& Collection : EntityCollections)
	{
		if (FMassArchetypeData* CurrentArchetype = Collection.GetArchetype().DataPtr.Get())
		{
			CurrentArchetype->BatchRemoveSparseElementFromEntities(Collection, ElementType);
		}
	}
}

void FMassEntityManager::BatchRemoveSharedFragmentFromEntities(
	TConstArrayView<FMassArchetypeEntityCollection> EntityCollections,
	const FMassSharedFragmentBitSet& ToRemove)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Mass_BatchRemoveSharedFragmentFromEntities);
	InternalBatchRemoveSharedFragmentsFromEntities(EntityCollections, FMassElementBitSet(ToRemove)
		, &ToRemove, /*ConstSharedFragmentToRemoveBitSet=*/nullptr);
}

void FMassEntityManager::BatchRemoveConstSharedFragmentFromEntities(
	TConstArrayView<FMassArchetypeEntityCollection> EntityCollections,
	const FMassConstSharedFragmentBitSet& ToRemove)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Mass_BatchRemoveConstSharedFragmentFromEntities);
	InternalBatchRemoveSharedFragmentsFromEntities(EntityCollections, FMassElementBitSet(ToRemove)
		, /*SharedFragmentToRemoveBitSet=*/nullptr, &ToRemove);
}

void FMassEntityManager::InternalBatchRemoveSharedFragmentsFromEntities(
	TConstArrayView<FMassArchetypeEntityCollection> EntityCollections,
	const FMassElementBitSet& ElementsToRemoveBitSet,
	const FMassSharedFragmentBitSet* SharedFragmentToRemoveBitSet,
	const FMassConstSharedFragmentBitSet* ConstSharedFragmentToRemoveBitSet)
{
	CHECK_SYNC_API();

	const bool bElementsRemovedAreObserved = ObserverManager.HasObserversForBitSet(
		ElementsToRemoveBitSet, EMassObservedOperation::RemoveElement);

	for (const FMassArchetypeEntityCollection& Collection : EntityCollections)
	{
		FMassArchetypeData* CurrentArchetype = Collection.GetArchetype().DataPtr.Get();
		if (!CurrentArchetype)
		{
			continue;
		}

		if (!CurrentArchetype->GetCompositionBitSet().HasAny(ElementsToRemoveBitSet))
		{
			continue;
		}

		if (bElementsRemovedAreObserved)
		{
			FMassElementBitSet ElementsRemoved = ElementsToRemoveBitSet.GetOverlap(CurrentArchetype->GetCompositionBitSet());
			if (ElementsRemoved.IsEmpty() == false)
			{
				ObserverManager.OnCompositionChanged(Collection, MoveTemp(ElementsRemoved), EMassObservedOperation::RemoveElement);
			}
		}

		FMassArchetypeCompositionDescriptor NewComposition(CurrentArchetype->GetCompositionDescriptor());
		NewComposition.GetElementsBitSet().Remove(ElementsToRemoveBitSet);
		const FMassArchetypeHandle NewArchetypeHandle = CreateArchetype(NewComposition);
		check(NewArchetypeHandle.IsValid());
		FMassArchetypeData* NewArchetype = NewArchetypeHandle.DataPtr.Get();
		check(NewArchetype);

		NewArchetype->CopyDebugNamesFrom(*CurrentArchetype);

		TArray<FMassEntityHandle> EntitiesBeingMoved;
		PrepareArchetypeForAdd(*NewArchetype);
		CurrentArchetype->BatchMoveEntitiesToAnotherArchetype(Collection,
			*NewArchetype,
			EntitiesBeingMoved, /*OutNewRanges=*/nullptr,
			/*SharedFragmentValuesToAdd=*/nullptr,
			SharedFragmentToRemoveBitSet, ConstSharedFragmentToRemoveBitSet);
		HandleArchetypeRemoval(*CurrentArchetype);

		for (const FMassEntityHandle& Entity : EntitiesBeingMoved)
		{
			check(GetEntityStorageInterface().IsValidIndex(Entity.Index));
			GetEntityStorageInterface().SetArchetypeFromShared(Entity.Index, NewArchetypeHandle.DataPtr);
		}
	}
}

void FMassEntityManager::MoveEntityToAnotherArchetype(FMassEntityHandle Entity, FMassArchetypeHandle NewArchetypeHandle,
	const FMassArchetypeSharedFragmentValues* SharedFragmentValuesOverride)
{
	CHECK_SYNC_API();

	CheckIfEntityIsActive(Entity);

	FMassArchetypeData& NewArchetype = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(NewArchetypeHandle);

	// Move the entity over
	FMassArchetypeData* CurrentArchetype = GetEntityStorageInterface().GetArchetype(Entity.Index);
	check(CurrentArchetype);

	FMassArchetypeCompositionDescriptor CompositionRemoved = CurrentArchetype->GetCompositionDescriptor().CalculateDifference(NewArchetype.GetCompositionDescriptor());
	ObserverManager.OnCompositionChanged(Entity, MoveTemp(CompositionRemoved), EMassObservedOperation::RemoveElement);

	PrepareArchetypeForAdd(NewArchetype);
	CurrentArchetype->MoveEntityToAnotherArchetype(Entity, NewArchetype, SharedFragmentValuesOverride);
	HandleArchetypeRemoval(*CurrentArchetype);
	GetEntityStorageInterface().SetArchetypeFromShared(Entity.Index, NewArchetypeHandle.DataPtr);

	FMassArchetypeCompositionDescriptor CompositionAdded = NewArchetype.GetCompositionDescriptor().CalculateDifference(CurrentArchetype->GetCompositionDescriptor());
	ObserverManager.OnCompositionChanged(Entity, MoveTemp(CompositionAdded), EMassObservedOperation::AddElement);
}

template<UE::Mass::CStructType TStruct>
void FMassEntityManager::SetEntityFragmentValues(FMassEntityHandle Entity, TConstArrayView<TStruct> FragmentInstanceList)
{
	CheckIfEntityIsActive(Entity);

	FMassArchetypeData* CurrentArchetype = GetEntityStorageInterface().GetArchetype(Entity.Index);
	check(CurrentArchetype);

	const UE::Mass::Private::FScopedSparseElementCreationIfCreatingEntities SparseElementCreation(*this);

	CurrentArchetype->SetFragmentsData(Entity, FragmentInstanceList);
}

template<UE::Mass::CStructType TStruct>
void FMassEntityManager::BatchSetEntityFragmentValues(const FMassArchetypeEntityCollection& SparseEntities, TConstArrayView<TStruct> FragmentInstanceList)
{
	if (FragmentInstanceList.Num())
	{
		BatchSetEntityFragmentValues(MakeArrayView(&SparseEntities, 1), FragmentInstanceList);
	}
}

template<UE::Mass::CStructType TStruct>
void FMassEntityManager::BatchSetEntityFragmentValues(TConstArrayView<FMassArchetypeEntityCollection> EntityCollections, TConstArrayView<TStruct> FragmentInstanceList)
{
	CHECK_SYNC_API();

	if (FragmentInstanceList.IsEmpty())
	{
		return;
	}

	const UE::Mass::Private::FScopedSparseElementCreationIfCreatingEntities SparseElementCreation(*this);

	for (const FMassArchetypeEntityCollection& SparseEntities : EntityCollections)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Mass_BatchSetEntityFragmentValues);

		FMassArchetypeData* Archetype = SparseEntities.GetArchetype().DataPtr.Get();
		// testableEnsureMsgf rather than testableCheckfReturn: the skip has to survive builds that compile checks out
		if (!testableEnsureMsgf(Archetype != nullptr
			, "%hs: archetype-less (e.g. reserved-entity) collections have no fragment storage to write to", __FUNCTION__))
		{
			continue;
		}

		for (const TStruct& FragmentTemplate : FragmentInstanceList)
		{
			Archetype->SetFragmentData(SparseEntities.GetRanges(), FragmentTemplate);
		}
	}
}

void* FMassEntityManager::InternalGetFragmentDataChecked(FMassEntityHandle Entity, const UScriptStruct* FragmentType) const
{
	// note that FragmentType is guaranteed to be of valid type - it's either statically checked by the template versions
	// or `checkf`ed by the non-template one
	CheckIfEntityIsActive(Entity);
	FMassArchetypeData* CurrentArchetype = GetEntityStorageInterface().GetArchetype(Entity.Index);
	check(CurrentArchetype);
	return CurrentArchetype->GetMutableFragmentDataForEntityChecked(FragmentType, Entity);
}

void* FMassEntityManager::InternalGetFragmentDataPtr(FMassEntityHandle Entity, const UScriptStruct* FragmentType) const
{
	// note that FragmentType is guaranteed to be of valid type - it's either statically checked by the template versions
	// or `checkf`ed by the non-template one
	// IsEntityActive rather than IsEntityValid, matching GetFragmentDataChecked: rejects a stale handle aliasing
	// a recycled index's occupant, and a reserved entity whose archetype is still null.
	if (IsEntityActive(Entity) == false)
	{
		return nullptr;
	}
	FMassArchetypeData* CurrentArchetype = GetEntityStorageInterface().GetArchetype(Entity.Index);
	check(CurrentArchetype);
	return CurrentArchetype->GetMutableFragmentDataForEntity(FragmentType, Entity);
}

const FConstSharedStruct* FMassEntityManager::InternalGetConstSharedFragmentPtr(FMassEntityHandle Entity, const UScriptStruct* ConstSharedFragmentType) const
{
	// note that ConstSharedFragmentType is guaranteed to be of valid type - it's either statically checked by the template versions
	// or `checkf`ed by the non-template one
	// IsEntityActive rather than IsEntityValid, matching GetConstSharedFragmentDataChecked: rejects a stale handle aliasing
	// a recycled index's occupant, and a reserved entity whose archetype is still null.
	if (IsEntityActive(Entity) == false)
	{
		return nullptr;
	}
	const FMassArchetypeData* CurrentArchetype = GetEntityStorageInterface().GetArchetype(Entity.Index);
	check(CurrentArchetype);
	const FConstSharedStruct* SharedFragment = CurrentArchetype->GetSharedFragmentValues(Entity).GetConstSharedFragments().FindByPredicate(FStructTypeEqualOperator(ConstSharedFragmentType));
	return SharedFragment;
}

const FSharedStruct* FMassEntityManager::InternalGetSharedFragmentPtr(FMassEntityHandle Entity, const UScriptStruct* SharedFragmentType) const
{
	// note that SharedFragmentType is guaranteed to be of valid type - it's either statically checked by the template versions
	// or `checkf`ed by the non-template one
	// IsEntityActive rather than IsEntityValid, matching GetSharedFragmentDataChecked: rejects a stale handle aliasing
	// a recycled index's occupant, and a reserved entity whose archetype is still null.
	if (IsEntityActive(Entity) == false)
	{
		return nullptr;
	}
	const FMassArchetypeData* CurrentArchetype = GetEntityStorageInterface().GetArchetype(Entity.Index);
	check(CurrentArchetype);
	const FSharedStruct* SharedFragment = CurrentArchetype->GetSharedFragmentValues(Entity).GetSharedFragments().FindByPredicate(FStructTypeEqualOperator(SharedFragmentType));
	return SharedFragment;
}

bool FMassEntityManager::IsEntityReserved(FMassEntityHandle EntityHandle) const
{
	CheckIfEntityIsValid(EntityHandle);
	return GetEntityStorageInterface().GetEntityState(EntityHandle.Index) == UE::Mass::IEntityStorageInterface::EEntityState::Reserved;
}

FMassEntityHandle FMassEntityManager::CreateEntityIndexHandle(const int32 EntityIndex) const
{
	return GetEntityStorageInterface().GetActiveEntityHandle(EntityIndex);
}

void FMassEntityManager::GetMatchingArchetypes(const FMassFragmentRequirements& Requirements, TArray<FMassArchetypeHandle>& OutValidArchetypes, const uint32 FromArchetypeDataVersion) const
{
	const uint64 QuerySig = Requirements.GetCompositionSignature();
	// QuerySig == 0 means no RequiredAll* bitset has any bits set (e.g. default-constructed
	// requirements, or a query that specifies only RequiredAny*/RequiredNone*/RequiredOptional*/
	// sparse/linked/indirect requirements). In that case the prefilter would unconditionally pass,
	// so we skip it per-archetype.
	const bool bUsePrefilter = (QuerySig != 0);

	for (int32 ArchetypeIndex = FromArchetypeDataVersion; ArchetypeIndex < AllArchetypes.Num(); ++ArchetypeIndex)
	{
		checkf(AllArchetypes[ArchetypeIndex].IsValid(), TEXT("We never expect to get any invalid shared ptrs in AllArchetypes"));

		FMassArchetypeData& Archetype = *(AllArchetypes[ArchetypeIndex].Get());

		if (Archetype.IsRetired())
		{
			continue;
		}

		// Only return archetypes with a newer created version than the specified version, this is for incremental query updates
		ensureMsgf(Archetype.GetCreatedArchetypeDataVersion() > FromArchetypeDataVersion
			, TEXT("There's a stron assumption that archetype's data version corresponds to its index in AllArchetypes"));

		// Fast rejection via OR-folded composition signature. If any required bit in the folded
		// signature is missing from the archetype's signature, the full bitset match cannot succeed.
		// This is conservative: false positives (passing) are OK, false negatives (rejecting) are not.
		if (bUsePrefilter && (Archetype.GetCompositionSignature() & QuerySig) != QuerySig)
		{
			continue;
		}

		if (Requirements.DoesArchetypeMatchRequirements(Archetype.GetCompositionBitSet()))
		{
			OutValidArchetypes.Add(AllArchetypes[ArchetypeIndex]);
		}
#if WITH_MASSENTITY_DEBUG
		else
		{
			UE_MASS_DEBUG_LOGF(GetOwner(), LogMass, VeryVerbose, "%ls"
				, *FMassDebugger::GetArchetypeRequirementCompatibilityDescription(Requirements, Archetype.GetCompositionBitSet()));
		}
#endif // WITH_MASSENTITY_DEBUG
	}
}

FStructView FMassEntityManager::GetMutableSparseElementDataForEntity(TNotNull<const UScriptStruct*> ElementType, const FMassEntityHandle EntityHandle)
{
	check(UE::Mass::IsA<FMassTag>(ElementType) == false);
	return SparseElementsStorage.GetMutableElementDataForEntity(EntityHandle, ElementType);
}

FConstStructView FMassEntityManager::GetSparseElementDataForEntity(TNotNull<const UScriptStruct*> ElementType, const FMassEntityHandle EntityHandle) const
{
	check(UE::Mass::IsA<FMassTag>(ElementType) == false);
	return SparseElementsStorage.GetElementDataForEntity(EntityHandle, ElementType);
}

FMassElementBitSet FMassEntityManager::GetSparseElementsBitSetForEntity(const FMassEntityHandle EntityHandle) const
{
	FMassArchetypeHandle ArchetypeHandle = GetArchetypeForEntity(EntityHandle);
	return ArchetypeHandle.IsValid()
		? ArchetypeHandle.DataPtr->GetSparseElementsBitSetForEntity(EntityHandle)
		: FMassElementBitSet();
}

void FMassEntityManager::SetArchetypeMemoryReclaimOverride(bool bEnabled, int64 BudgetBytes)
{
	bHasArchetypeMemoryReclaimOverride = true;
	bArchetypeMemoryReclaimOverrideEnabled = bEnabled;
	ArchetypeMemoryReclaimOverrideBudgetBytes = BudgetBytes;
	ApplyArchetypeMemoryReclaimSettings();
}

void FMassEntityManager::ClearArchetypeMemoryReclaimOverride()
{
	bHasArchetypeMemoryReclaimOverride = false;
	ApplyArchetypeMemoryReclaimSettings();
}

int64 FMassEntityManager::GetRetainedArchetypeSlack() const
{
	return DrainedArchetypes->GetRetainedBytes();
}

void FMassEntityManager::ForEachInitializedEntityManager(TFunctionRef<void(FMassEntityManager&)> Function)
{
	// Outlives the lock, so a manager whose last reference is released here is destroyed, and unregistered, once the lock is free
	TArray<TSharedPtr<FMassEntityManager>, TInlineAllocator<8>> PinnedManagers;
	UE::TScopeLock ScopeLock(UE::Mass::Private::GInitializedEntityManagersLock);
	for (const TWeakPtr<FMassEntityManager>& WeakManager : UE::Mass::Private::GInitializedEntityManagers)
	{
		if (TSharedPtr<FMassEntityManager> Pinned = WeakManager.Pin())
		{
			Function(*Pinned);
			PinnedManagers.Add(MoveTemp(Pinned));
		}
	}
}

FMassEntityManager::FArchetypeReclaimResult FMassEntityManager::ReclaimDrainedArchetypeSlack()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Mass_ReclaimDrainedArchetypeSlack);

	FArchetypeReclaimResult Result;
	CHECK_SYNC_API_RETURN(return Result);

	for (const TSharedPtr<FMassArchetypeData>& Archetype : AllArchetypes)
	{
		if (Archetype->GetNumEntities() == 0)
		{
			const int64 SlackBytes = static_cast<int64>(Archetype->GetDrainedSlackSize());
			if (SlackBytes > 0)
			{
				DrainedArchetypes->Remove(*Archetype);
				Archetype->ReclaimDrainedSlack();
				Result.ReleasedBytes += SlackBytes;
				++Result.ArchetypeCount;
			}
		}
	}
	return Result;
}

FMassExecutionContext FMassEntityManager::CreateExecutionContext(const float DeltaSeconds)
{
	FMassExecutionContext ExecutionContext(*this, DeltaSeconds);
	ExecutionContext.SetDeferredCommandBuffer(DeferredCommandBuffers[OpenedCommandBufferIndex]);
	return MoveTemp(ExecutionContext);
}

bool FMassEntityManager::IsManagerOwnedBuffer(const TSharedPtr<FMassCommandBuffer>& InCommandBuffer) const
{
	// note: if called with InCommandBuffer == nullptr before manager's initialization
	// the function will return `true`
	return Algo::Find(DeferredCommandBuffers, InCommandBuffer) != nullptr;
}

void FMassEntityManager::FlushCommands(const TSharedPtr<FMassCommandBuffer>& InCommandBuffer)
{
	// a manager-owned buffer can legitimately be passed in (execution contexts alias Defer(), see CreateExecutionContext)
	if (!testableEnsureMsgf(IsInGameThread(), "Calling %hs is supported only on the Game Thread", __FUNCTION__))
	{
		// appending to Defer() off the game thread can overlap a flush's unsynchronized buffer swap, so the commands
		// cannot be preserved; the manager refuses ownership and drops them here deterministically rather than at a later destruction
		if (InCommandBuffer && IsManagerOwnedBuffer(InCommandBuffer) == false)
		{
			// logged unconditionally: cancelled commands leave no trace of their own
			// TryPin rather than GetOwner(): a plain weak-ptr resolve on this non-game thread would race GC, and
			// the pin keeps the owner alive across the log call. If we end up with a null we get a regular log anyway
			bool bOwnerPinned = false;
			const TStrongObjectPtr<UObject> PinnedOwner = Owner.TryPin(bOwnerPinned);
			UE_MASS_DEBUG_LOGF(PinnedOwner.Get(), LogMass, Warning
				, "%hs called off the game thread; cancelling the caller's commands.", __FUNCTION__);
			InCommandBuffer->CancelCommands();
		}
		return;
	}

	// checked ahead of the processing state on purpose: appending needs Defer(), and DeferredCommandBuffers is
	// only populated by Initialize, so a manager outside the initialized state can neither hold the commands nor
	// ever flush them
	if (UNLIKELY(InitializationState != EInitializationState::Initialized))
	{
		UE_MASS_DEBUG_CLOGF(InitializationState == EInitializationState::Uninitialized, GetOwner(), LogMass, Warning
			, "FlushCommands called before Initialize call, which means this FMassEntityManager instance is not ready to process commands and will cancel them.");
		UE_MASS_DEBUG_CLOGF(InitializationState == EInitializationState::Deinitialized, GetOwner(), LogMass, Log
			, "FlushCommands called after Deinitialize call, which means this FMassEntityManager instance is going away, can't process commands and will cancel them.");
		// manager-owned buffers are cancelled here too: no flush is left to carry their commands (~FMassEntityManager
		// skips Deinitialize once deinitialized), so exempting them would only defer the loss to ~FMassCommandBuffer's
		// pending-commands ensure
		if (InCommandBuffer)
		{
			InCommandBuffer->CancelCommands();
		}
		return;
	}

	if (!testableEnsureMsgf(IsProcessing() == false
		, "Calling %hs is not supported while Mass Processing is active. Call FMassEntityManager::AppendCommands instead; the commands have been preserved for the next flush.", __FUNCTION__))
	{
		if (InCommandBuffer && InCommandBuffer->HasPendingCommands() && IsManagerOwnedBuffer(InCommandBuffer) == false)
		{
			AppendCommands(InCommandBuffer);
		}
		return;
	}

	if (InCommandBuffer && InCommandBuffer->HasPendingCommands() && IsManagerOwnedBuffer(InCommandBuffer) == false)
	{
		AppendCommands(InCommandBuffer);
	}
	FlushCommands();
}

void FMassEntityManager::FlushCommands()
{
	FlushCommandsImpl(5);
}

void FMassEntityManager::FlushCommandsImpl(const int32 MaxIterations)
{
	if (!testableEnsureMsgf(IsInGameThread(), "Calling %hs is supported only on the Game Thread", __FUNCTION__))
	{
		return;
	}
	if (!testableEnsureMsgf(IsProcessing() == false, "Calling %hs is not supported while Mass Processing is active. Call FMassEntityManager::AppendCommands instead.", __FUNCTION__))
	{
		return;
	}

	if (ProcessingWindowState->bCommandBufferFlushingInProgress == false && IsProcessing() == false)
	{
#if WITH_MASSENTITY_DEBUG
		// The flush restructures archetype memory on the game thread; synchronous fragment access from executing
		// command lambdas is sanctioned framework execution, so the flushing thread carries the framework mark.
		// The flush also counts as an open window for the external-access detector's global early-out; declared
		// before the flag scope so the early-out closes only after the authoritative flag has been cleared.
		const UE::Mass::FProcessingThreadScope ProcessingThreadMark(*this);
		const UE::Mass::Debug::FScopedProcessingWindowCount FlushWindowCount;
#endif // WITH_MASSENTITY_DEBUG

		ON_SCOPE_EXIT
		{
			ProcessingWindowState->bCommandBufferFlushingInProgress = false;
		};
		ProcessingWindowState->bCommandBufferFlushingInProgress = true;

		int32 IterationCount = 0;
		do
		{
			const int32 CommandBufferIndexToFlush = OpenedCommandBufferIndex;

			// buffer swap. Code instigated by observers can still use Defer() to push commands.
			OpenedCommandBufferIndex = (OpenedCommandBufferIndex + 1) % DeferredCommandBuffers.Num();
			ensureMsgf(DeferredCommandBuffers[OpenedCommandBufferIndex]->HasPendingCommands() == false
				, TEXT("The freshly opened command buffer is expected to be empty upon switching"));

			DeferredCommandBuffers[CommandBufferIndexToFlush]->Flush(*this);

			// repeat if there were commands submitted while commands were being flushed (by observers for example)
		} while (DeferredCommandBuffers[OpenedCommandBufferIndex]->HasPendingCommands() && ++IterationCount < MaxIterations);

		UE_MASS_DEBUG_CLOGF(IterationCount >= MaxIterations, GetOwner(), LogMass, Error
			, "Reached the iteration limit (%d) while flushing commands; commands pushed during this flush remain pending until the next one."
				" Limiting the number of commands pushed during commands flushing could help.", MaxIterations);
	}
}

void FMassEntityManager::AppendCommands(const TSharedPtr<FMassCommandBuffer>& InOutCommandBuffer)
{
	// Defer() indexes DeferredCommandBuffers, whose slots only Initialize fills in
	if (UNLIKELY(!ensureMsgf(InitializationState == EInitializationState::Initialized
		, TEXT("AppendCommands is only supported on an initialized FMassEntityManager"))))
	{
		return;
	}

	if (IsManagerOwnedBuffer(InOutCommandBuffer))
	{
		ensureMsgf(false, TEXT("We don't expect AppendCommands to be called with EntityManager's command buffer as the input parameter"));
		return;
	}
	LLM_SCOPE_BYNAME(TEXT("Mass/EntityManager"));
	Defer().MoveAppend(*InOutCommandBuffer.Get());
}

TSharedRef<FMassEntityManager::FEntityCreationContext> FMassEntityManager::GetOrMakeCreationContext()
{
	return ObserverManager.GetOrMakeCreationContext();
}

UE::Mass::FEntityBuilder FMassEntityManager::MakeEntityBuilder()
{
	return UE::Mass::FEntityBuilder(AsShared());
}

void FMassEntityManager::OnNewTypeRegistered(UE::Mass::FTypeHandle RegisteredTypeHandle)
{
	const UE::Mass::FTypeInfo* NewTypeInfo = TypeManager->GetTypeInfo(RegisteredTypeHandle);
	if (testableEnsureMsgf(NewTypeInfo, "%hs input handle doesn't represent a registered type", __FUNCTION__))
	{
		if (const UE::Mass::FRelationTypeTraits* RelationTypeTraits = NewTypeInfo->GetAsRelationTraits())
		{
			OnRelationTypeRegistered(RegisteredTypeHandle, *RelationTypeTraits);
		}
	}
}

void FMassEntityManager::OnRelationTypeRegistered(UE::Mass::FTypeHandle RegisteredTypeHandle, const UE::Mass::FRelationTypeTraits& RelationTypeTraits)
{
	if (RelationTypeTraits.RegisterObserversDelegate.IsSet() == false
		|| RelationTypeTraits.RegisterObserversDelegate(*this) == true)
	{
		RelationManager.OnRelationTypeRegistered(RegisteredTypeHandle, RelationTypeTraits);
	}
}

bool FMassEntityManager::BatchCreateRelations(const UE::Mass::FTypeHandle RelationTypeHandle, TArrayView<FMassEntityHandle> Subjects, TArrayView<FMassEntityHandle> Objects)
{
	return RelationManager.CreateRelationInstances(RelationTypeHandle, Subjects, Objects).Num() > 0;
}

//-----------------------------------------------------------------------------
// DEBUG stuff
//-----------------------------------------------------------------------------
bool FMassEntityManager::DebugDoCollectionsOverlapCreationContext(TConstArrayView<FMassArchetypeEntityCollection> EntityCollections) const
{
	if (TSharedPtr<FMassObserverManager::FCreationContext> AsSharedPtr = ObserverManager.GetCreationContext())
	{
		TArray<FMassArchetypeEntityCollection> CreationCollections = AsSharedPtr->GetEntityCollections(*this);
		return CreationCollections.GetData() <= EntityCollections.GetData()
			&& EntityCollections.GetData() <= CreationCollections.GetData() + CreationCollections.Num();
	}

	return false;
}

void FMassEntityManager::PrepareArchetypeForAdd(FMassArchetypeData& Archetype)
{
	if (Archetype.GetNumEntities() == 0)
	{
		DrainedArchetypes->Remove(Archetype);
		if (IsArchetypeMemoryReclaimEnabled())
		{
			Archetype.ReserveForRefill();
		}
	}
}

void FMassEntityManager::HandleArchetypeRemoval(FMassArchetypeData& Archetype)
{
	if (Archetype.GetNumEntities() == 0 && Archetype.IsRetired() == false && IsArchetypeMemoryReclaimEnabled()
		&& !DrainedArchetypes->Contains(Archetype))
	{
		const int64 BudgetBytes = GetArchetypeMemoryReclaimBudgetBytes();
		const int64 SlackBytes = static_cast<int64>(Archetype.GetDrainedSlackSize());
		// Joining would release every older entry first and then this one anyway
		if (SlackBytes > BudgetBytes)
		{
			Archetype.ReclaimDrainedSlack();
		}
		else if (SlackBytes > 0)
		{
			DrainedArchetypes->Add(Archetype, SlackBytes);
			DrainedArchetypes->ReclaimOldestWhileOver(BudgetBytes);
		}
	}
}

void FMassEntityManager::ApplyArchetypeMemoryReclaimSettings()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Mass_ApplyArchetypeMemoryReclaimSettings);

	if (!IsProcessing())
	{
		// Disabling keeps the list, so re-enabling trims what is still retained
		if (IsArchetypeMemoryReclaimEnabled())
		{
			// Archetypes already empty when reclaim is enabled join in creation order
			for (const TSharedPtr<FMassArchetypeData>& Archetype : AllArchetypes)
			{
				HandleArchetypeRemoval(*Archetype);
			}
			DrainedArchetypes->ReclaimOldestWhileOver(GetArchetypeMemoryReclaimBudgetBytes());
		}
		else
		{
			for (const TSharedPtr<FMassArchetypeData>& Archetype : AllArchetypes)
			{
				Archetype->RestoreDrainedSlack();
			}
		}
	}
}

bool FMassEntityManager::IsArchetypeMemoryReclaimEnabled() const
{
	return bHasArchetypeMemoryReclaimOverride
		? bArchetypeMemoryReclaimOverrideEnabled
		: UE::Mass::Tweakables::bArchetypeMemoryReclaimEnabled;
}

int64 FMassEntityManager::GetArchetypeMemoryReclaimBudgetBytes() const
{
	const int64 BudgetBytes = bHasArchetypeMemoryReclaimOverride
		? ArchetypeMemoryReclaimOverrideBudgetBytes
		: static_cast<int64>(UE::Mass::Tweakables::ArchetypeMemoryReclaimBudgetMiB) * 1024 * 1024;
	return FMath::Max<int64>(BudgetBytes, 0);
}

void FMassEntityManager::OnArchetypeMemoryReclaimSettingsChanged(IConsoleVariable* Variable)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Mass_OnArchetypeMemoryReclaimSettingsChanged);

	// Archetypes are only mutated on the game thread
	if (ensureMsgf(IsInGameThread(), TEXT("mass.ArchetypeMemoryReclaim settings must be changed on the game thread")))
	{
		ForEachInitializedEntityManager([](FMassEntityManager& EntityManager)
		{
			if (!EntityManager.bHasArchetypeMemoryReclaimOverride)
			{
				EntityManager.ApplyArchetypeMemoryReclaimSettings();
			}
		});
	}
}

void FMassEntityManager::SetDebugName(const FString& NewDebugGame)
{
#if WITH_MASSENTITY_DEBUG
	DebugName = NewDebugGame;
#endif // WITH_MASSENTITY_DEBUG
}

#if WITH_MASSENTITY_DEBUG
void FMassEntityManager::DebugPrintArchetypes(FOutputDevice& Ar, const bool bIncludeEmpty) const
{
	Ar.Logf(ELogVerbosity::Log, TEXT("Listing archetypes contained in EntityManager owned by %s"), *GetPathNameSafe(GetOwner()));

	int32 NumBuckets = 0;
	int32 NumArchetypes = 0;
	int32 LongestArchetypeBucket = 0;
	for (const auto& KVP : FragmentHashToArchetypeMap)
	{
		for (const TSharedPtr<FMassArchetypeData>& ArchetypePtr : KVP.Value)
		{
			if (ArchetypePtr.IsValid() && (bIncludeEmpty == true || ArchetypePtr->GetChunkCount() > 0))
			{
				ArchetypePtr->DebugPrintArchetype(Ar);
			}
		}

		const int32 NumArchetypesInBucket = KVP.Value.Num();
		LongestArchetypeBucket = FMath::Max(LongestArchetypeBucket, NumArchetypesInBucket);
		NumArchetypes += NumArchetypesInBucket;
		++NumBuckets;
	}

	Ar.Logf(ELogVerbosity::Log, TEXT("FragmentHashToArchetypeMap: %d archetypes across %d buckets, longest bucket is %d"),
		NumArchetypes, NumBuckets, LongestArchetypeBucket);
}

void FMassEntityManager::DebugGetArchetypesStringDetails(FOutputDevice& Ar, const bool bIncludeEmpty) const
{
	Ar.SetAutoEmitLineTerminator(true);
	for (auto Pair : FragmentHashToArchetypeMap)
	{
		Ar.Logf(ELogVerbosity::Log, TEXT("\n-----------------------------------\nHash: %u"), Pair.Key);
		for (TSharedPtr<FMassArchetypeData> Archetype : Pair.Value)
		{
			if (Archetype.IsValid() && (bIncludeEmpty == true || Archetype->GetChunkCount() > 0))
			{
				Archetype->DebugPrintArchetype(Ar);
				Ar.Logf(ELogVerbosity::Log, TEXT("+++++++++++++++++++++++++\n"));
			}
		}
	}
}

void FMassEntityManager::DebugGetArchetypeFragmentTypes(const FMassArchetypeHandle& Archetype, TArray<const UScriptStruct*>& InOutFragmentList) const
{
	if (Archetype.IsValid())
	{
		const FMassArchetypeData& ArchetypeData = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(Archetype);
		ArchetypeData.GetCompositionDescriptor().Get<FMassFragmentBitSet>().ExportTypes(InOutFragmentList);
	}
}

int32 FMassEntityManager::DebugGetArchetypeEntitiesCount(const FMassArchetypeHandle& Archetype) const
{
	return Archetype.IsValid() ? FMassArchetypeHelper::ArchetypeDataFromHandleChecked(Archetype).GetNumEntities() : 0;
}

int32 FMassEntityManager::DebugGetArchetypeEntitiesCountPerChunk(const FMassArchetypeHandle& Archetype) const
{
	return Archetype.IsValid() ? FMassArchetypeHelper::ArchetypeDataFromHandleChecked(Archetype).GetNumEntitiesPerChunk() : 0;
}

int32 FMassEntityManager::DebugGetEntityCount() const
{
	return GetEntityStorageInterface().Num() - NumReservedEntities - GetEntityStorageInterface().ComputeFreeSize();
}

int32 FMassEntityManager::DebugGetArchetypesCount() const
{
	return AllArchetypes.Num();
}

void FMassEntityManager::DebugRemoveAllEntities()
{
	for (int EntityIndex = NumReservedEntities, EndIndex = GetEntityStorageInterface().Num(); EntityIndex < EndIndex; ++EntityIndex)
	{
		if (GetEntityStorageInterface().IsValid(EntityIndex) == false)
		{
			// already dead
			continue;
		}
		FMassArchetypeData* Archetype = GetEntityStorageInterface().GetArchetype(EntityIndex);
		check(Archetype);
		FMassEntityHandle Entity;
		Entity.Index = EntityIndex;
		Entity.SerialNumber = GetEntityStorageInterface().GetSerialNumber(EntityIndex);
		Archetype->RemoveEntity(Entity);
		HandleArchetypeRemoval(*Archetype);

		GetEntityStorageInterface().ForceReleaseOne(Entity);
	}
}

void FMassEntityManager::DebugForceArchetypeDataVersionBump()
{
	++ArchetypeDataVersion;
}

void FMassEntityManager::DebugGetArchetypeStrings(const FMassArchetypeHandle& Archetype, TArray<FName>& OutFragmentNames, TArray<FName>& OutTagNames)
{
	if (Archetype.IsValid() == false)
	{
		return;
	}

	const FMassArchetypeData& ArchetypeRef = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(Archetype);

	OutFragmentNames.Reserve(ArchetypeRef.GetFragmentConfigs().Num());
	for (const FMassArchetypeFragmentConfig& FragmentConfig : ArchetypeRef.GetFragmentConfigs())
	{
		checkSlow(FragmentConfig.GetFragmentType());
		OutFragmentNames.Add(FragmentConfig.GetFragmentType()->GetFName());
	}

	ArchetypeRef.GetCompositionBitSet().Get<FMassTagBitSet>().DebugGetIndividualNames(OutTagNames);
}

FMassEntityHandle FMassEntityManager::DebugGetEntityIndexHandle(const int32 EntityIndex) const
{
	return CreateEntityIndexHandle(EntityIndex);
}

const FString& FMassEntityManager::DebugGetName() const
{
	return DebugName;
}

void FMassEntityManager::DebugEnableDebugFeature(EDebugFeatures Features)
{
	EnumAddFlags(EnabledDebugFeatures, Features);
}

void FMassEntityManager::DebugDisableDebugFeature(EDebugFeatures Features)
{
	EnumRemoveFlags(EnabledDebugFeatures, Features);
}

bool FMassEntityManager::DebugHasAllDebugFeatures(EDebugFeatures Features) const
{
	return EnumHasAllFlags(EnabledDebugFeatures, Features);
}

FMassRequirementAccessDetector& FMassEntityManager::GetRequirementAccessDetector()
{
	return RequirementAccessDetector;
}

UE::Mass::FStorageType& FMassEntityManager::DebugGetEntityStorageInterface()
{
	return GetEntityStorageInterface();
}

const UE::Mass::FStorageType& FMassEntityManager::DebugGetEntityStorageInterface() const
{
	return GetEntityStorageInterface();
}

bool FMassEntityManager::DebugHasCommandsToFlush() const
{
	checkfSlow(NumCommandBuffers == 2, TEXT("This check relies on there being two command buffers."));
	return DeferredCommandBuffers[0]->HasPendingCommands() || DeferredCommandBuffers[1]->HasPendingCommands();
}

UE::Mass::FSparseElementsStorage& FMassEntityManager::DebugGetSparseElementsStorage()
{
	return SparseElementsStorage;
}
#endif // WITH_MASSENTITY_DEBUG

#if UE_MASS_TRACE_ENABLED
void FMassEntityManager::SetTraceIsEditorWorld(const bool bInIsEditorWorld)
{
	TraceOwnerInfo->SetIsEditorWorld(bInIsEditorWorld);
}

bool FMassEntityManager::IsEditorWorldForTrace() const
{
	return TraceOwnerInfo->IsEditorWorld();
}

void FMassEntityManager::SetTraceOwnerIdOverride(const uint64 InOwnerId)
{
	TraceOwnerInfo->SetExplicitOwnerId(InOwnerId);
}

void FMassEntityManager::RefreshTraceOwnerId(const bool bStampGeneration) const
{
	if (!IsInGameThread() || TraceOwnerInfo->HasExplicitOwnerId())
	{
		return;
	}
	if (const UE::Mass::Trace::FGetOwnerTraceIdFn Hook = UE::Mass::Trace::GetOwnerTraceIdHook.load(std::memory_order_acquire))
	{
		const uint64 CurrentGeneration = FMassTrace::GetOwnerIdGeneration();
		bool bDidEmitTraceObject = false;
		bool bIsFilteredOut = false;
		const uint64 ResolvedId = Hook(Owner.Get(), /*bEmitTraceObject=*/bStampGeneration, bDidEmitTraceObject, bIsFilteredOut);
		TraceOwnerInfo->SetIsFilteredOut(bIsFilteredOut);
		TraceOwnerInfo->StoreResolvedOwnerId(ResolvedId, bStampGeneration && bDidEmitTraceObject, CurrentGeneration);
	}
}

void FMassEntityManager::ResetTraceSessionState(const bool bClearOwnerId) const
{
	TraceOwnerInfo->ResetSessionState(bClearOwnerId);
}
#endif // UE_MASS_TRACE_ENABLED

#undef CHECK_SYNC_API
#undef CHECK_SYNC_API_RETURN
#undef CHECK_ELEMENT