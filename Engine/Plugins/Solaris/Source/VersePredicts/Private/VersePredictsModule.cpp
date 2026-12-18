// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "IVersePredictsModule.h"

#include "Algo/Count.h"
#include "Async/TransactionallySafeRecursiveMutex.h"
#include "Blueprint/BlueprintExceptionInfo.h"
#include "Containers/SparseArray.h"
#include "CoreGlobals.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Hash/CityHash.h"
#include "Misc/CoreDelegates.h"
#include "Misc/PackageName.h"
#include "Misc/PathViews.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "ProfilingDebugging/CountersTrace.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Templates/SharedPointer.h"
#include "UObject/ObjectInstancingGraph.h"
#include "UObject/ObjectKey.h"
#include "UObject/ObjectRedirector.h"
#include "UObject/Script.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectGlobals.h"
#include "VerseVM/VVMDiagnostic.h"
#include "VerseVM/VVMVerseFunction.h"
#include "VerseVM/VVMVerseStruct.h"
#if WITH_VERSE_BPVM
#include "VerseVM/VBPVMDynamicProperty.h"
#include "VerseRuntimeType.h"
#include "VerseTuple.h"
#endif
#include "VerseContentScope.h"
#include "VerseNativeCVars.h"
#include "VersePredictsContext.h"
#include "VersePredictsFieldLayout.h"
#include "VersePredictsLogging.h"
#include "VersePredictsModuleHooks.h"
#include "VersePredictsReplication.h"
#include "VersePredictsTestHooks.h"
#include "VerseStm.h"
#include "VerseVM/VVMGlobalHeapCensusRoot.h"
#include "VerseVM/VVMPredictsMutation.h"
#include "VerseVM/VVMRuntimeError.h"

#if WITH_ENGINE
#include "AnalyticsEventAttribute.h"
#include "Engine/ChildConnection.h"
#include "Engine/NetConnection.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Iris/ReplicationSystem/ReplicationSystem.h"
#include "Iris/ReplicationSystem/ReplicationSystemDelegates.h"
#include "Iris/ReplicationSystem/ObjectReplicationBridge.h"
#include "Net/Iris/ReplicationSystem/ReplicationSystemUtil.h"
#include "TimerManager.h"
#endif

#define ENSURE_OR_RETURN(Cond, ...) do { if (!ensure(Cond)) { return __VA_ARGS__; } } while (false)
#define RETURN_UNLESS(Cond, ...) do { if (!(Cond)) { return __VA_ARGS__; } } while(false)

#if !WITH_ENGINE
namespace TestEnv = Verse::Predicts::Testing;
#endif

static IVersePredictsModule* GVersePredictsModule;

CSV_DEFINE_CATEGORY(VersePredicts, true);
TRACE_DECLARE_FLOAT_COUNTER(VersePredictsClientExecutionMs, TEXT("VersePredicts/ClientExecutionMs"));
TRACE_DECLARE_INT_COUNTER(VersePredictsClientBytesReceived, TEXT("VersePredicts/ClientBytesReceived"));
TRACE_DECLARE_INT_COUNTER(VersePredictsClientInvokes, TEXT("VersePredicts/ClientInvokes"));
TRACE_DECLARE_INT_COUNTER(VersePredictsClientOverBudgetFrames, TEXT("VersePredicts/ClientOverBudgetFrames"));
TRACE_DECLARE_INT_COUNTER(VersePredictsClientBreakerTrips, TEXT("VersePredicts/ClientBreakerTrips"));
TRACE_DECLARE_FLOAT_COUNTER(VersePredictsClientBreakerLevel, TEXT("VersePredicts/ClientBreakerLevel"));

FServerOnPredictsClientRuntimeErrorReport IVersePredictsModule::ServerOnPredictsClientRuntimeErrorReport;
FClientOnPredictsFieldsReceived IVersePredictsModule::ClientOnFieldsReceived;
FClientOnPredictsPayloadReceived IVersePredictsModule::ClientOnPayloadReceived;

#if !UE_BUILD_SHIPPING
namespace VersePredictsTest
{
	FClientOnPayloadApplied ClientOnPayloadApplied;
	FServerOnPayloadBuilt ServerOnPayloadBuilt;
}
#endif

using VersePredictsNet::TWeakObjMap;
using VersePredictsNet::TWeakObjSet;

template <typename DataType>
struct TMutexedValue
{
	template <typename FuncType>
	void LockRW(FuncType&& Fun)
	{
		UE::TUniqueLock Lock(Mutex);
		Fun(Data);
	}

private:
	UE::FTransactionallySafeRecursiveMutex Mutex;
	DataType Data;
};

struct FNodeState
{
	explicit FNodeState(FVersePredictsNode InNodeID, IVersePredictsModule& InModule)
		: NodeID{InNodeID}, Module{InModule}
	{
	}

	~FNodeState()
	{
		PREDICTS_LOG(Verbose, NodeID, "\t... reset %d pending timers", PendingTimers.Num());
		TSet<FVersePredictsTimer> Timers = ::MoveTemp(PendingTimers);
		for (FVersePredictsTimer& Timer : Timers)
		{
			CancelTimer(Timer);
		}

#if WITH_ENGINE
		PendingTickThunks.LockRW([](FPendingTickThunks& Thunks)
		{
			if (Thunks.Timer.IsValid())
			{
				FTSTicker::GetCoreTicker().RemoveTicker(Thunks.Timer);
			}
		});
#endif

		for (const auto& [CellID, Cell] : Cells.OfKind(EPredictsKind::String))
		{
			delete Cell.String;
		}
		for (const auto& [CellID, Cell] : Cells.OfKind(EPredictsKind::ObjectHeader))
		{
			delete Cell.ObjectHeader.ManagedID;
		}
	}

	FNodeState(const FNodeState&) = delete;
	FNodeState(FNodeState&&) = delete;
	FNodeState& operator=(const FNodeState&) = delete;
	FNodeState& operator=(FNodeState&&) = delete;

	FVersePredictsNode NodeID;
	IVersePredictsModule& Module;

	VersePredictsNet::TCellTable<FPredictsCell> Cells;
	TWeakObjMap<UObject, FVersePredictsID> IDFromObject;
	TMap<FAnsiString, FVersePredictsID> StringIDFromValue;

	TSet<FVersePredictsTimer> PendingTimers;
#if !WITH_ENGINE
	int32 NextTestTimerHandle = 0;
#endif

	struct FPendingTickThunks
	{
		TArray<TFunction<void()>> Thunks;
#if WITH_ENGINE
		FTSTicker::FDelegateHandle Timer;
#endif
	};
	TMutexedValue<FPendingTickThunks> PendingTickThunks;
#if WITH_ENGINE
	/** The frame in which the core ticker last ran the thunks. Game thread only. */
	uint64 LastTickThunksFrame = MAX_uint64;
#endif

	FVersePredictsID AllocateID(EPredictsKind Kind)
	{
		return Cells.AllocateID(Kind);
	}

	struct FInternedString
	{
		FVersePredictsID ID;
		bool bNewlyCreated{false};
	};

	FInternedString InternString(const FAnsiString& Value)
	{
		if (FVersePredictsID* Existing = StringIDFromValue.Find(Value))
		{
			return {*Existing, false};
		}
		FVersePredictsID StringID = AllocateID(EPredictsKind::String);
		FPredictsCell Cell{new FAnsiString{Value}};
		Cells.Add(StringID, Cell);
		StringIDFromValue.Add(Value, StringID);
		return {StringID, true};
	}

	struct FInternedClass
	{
		FVersePredictsID ClassID;
		FVersePredictsID PathStringID;
		bool bNewClass{false};
		bool bNewClassPath{false};
	};

	FInternedClass InternClass(UClass* InClass)
	{
		if (FVersePredictsID* Existing = IDFromObject.Find(InClass))
		{
			FPredictsCell* Cell = Cells.Find(*Existing);
			check(Cell);
			return {*Existing, Cell->Class.PathStringID, false, false};
		}

		FInternedString Interned = InternString(StringCast<ANSICHAR>(*InClass->GetPathName()).Get());
		FVersePredictsID ClassID = AllocateID(EPredictsKind::Class);
		FPredictsCell Cell{FPredictsCell::FClass{InClass, Interned.ID}};
		Cells.Add(ClassID, Cell);
		IDFromObject.Add(InClass, ClassID);
		return {ClassID, Interned.ID, true, Interned.bNewlyCreated};
	}

	void RemoveCell(FVersePredictsID CellID)
	{
		FPredictsCell* Cell = Cells.Find(CellID);
		if (!Cell)
		{
			return;
		}
		switch (CellID.Kind())
		{
		case EPredictsKind::ObjectHeader:
			delete Cell->ObjectHeader.ManagedID;
			Cells.Remove(ObjectCellIDFrom(CellID));
			break;
		case EPredictsKind::Object:
			if (UObject* Obj = Cell->Object.Obj.Get())
			{
				IDFromObject.Remove(Obj);
				Module._NodeFromObject.Remove(Obj);
			}
			RemoveCell(HeaderCellIDFrom(CellID));
			break;
		case EPredictsKind::String:
			if (Cell->String)
			{
				StringIDFromValue.Remove(*Cell->String);
				delete Cell->String;
			}
			break;
		case EPredictsKind::Function:
			break;
		case EPredictsKind::Class:
			IDFromObject.Remove(Cell->Class.Ptr);
			break;

		default:
			check(false);
			break;
		}
		Cells.Remove(CellID);
	}

	void AssociateObjectWithID(UObject* Obj, FVersePredictsID ObjectCellID, const FVersePredictsManagedObjectHandler* ManagedHandler = nullptr)
	{
		PREDICTS_LOG(VeryVerbose, NodeID, "assoc %ls with %ls", *DebugStr(ObjectCellID), *DebugStr(Obj));

		check(Obj);
		check(ObjectCellID.Kind() == EPredictsKind::Object || ObjectCellID.Kind() == EPredictsKind::VObjectStub);
		checkf(!IDFromObject.Contains(Obj), TEXT("can't map %s to %s in IDFromObject; duplicate key"),
			   *DebugStr(Obj), *DebugStr(ObjectCellID));
		check(!Cells.Contains(ObjectCellID));

		Cells.Add(ObjectCellID, FPredictsCell{FPredictsCell::FObject{Obj, ManagedHandler}});
		IDFromObject.Add(Obj, ObjectCellID);
		Module._NodeFromObject.Add(Obj, NodeID);
	}

	UObject* FindObjectWithID(FVersePredictsID SelfID)
	{
		FPredictsCell* Cell = Cells.Find(SelfID);
		if (!Cell)
		{
			return nullptr;
		}

		if (SelfID.Kind() == EPredictsKind::Class)
		{
			return Cell->Class.Ptr.Get();
		}

		return SelfID.Kind() == EPredictsKind::Object ? Cell->Object.Obj.Get() : nullptr;
	}

	void CancelTimer(FVersePredictsTimer& Timer)
	{
		PendingTimers.Remove(Timer);
#if WITH_ENGINE
		if (UWorld* TimerWorld = Timer.World.Get())
		{
			TimerWorld->GetTimerManager().ClearTimer(Timer.Handle);
		}
#endif
	}

	bool RunPendingTickThunks() // true = "ran something"
	{
		TArray<TFunction<void()>> LocalThunks;
		PendingTickThunks.LockRW([&](FPendingTickThunks& Thunks) { LocalThunks = ::MoveTemp(Thunks.Thunks); });
		for (TFunction<void()>& Func : LocalThunks)
		{
			Func();
		}
		return !LocalThunks.IsEmpty();
	}

	void CallAfterDelay(float Delay, AUTORTFM_IMPLICIT_ENABLE TFunction<void()> Func)
	{
		PendingTickThunks.LockRW([&](FPendingTickThunks& Thunks)
		{
			Thunks.Thunks.Add(::MoveTemp(Func));

#if WITH_ENGINE
			if (Thunks.Timer.IsValid())
			{
				return;
			}

			Thunks.Timer = FTSTicker::GetCoreTicker().AddTicker(
				FTickerDelegate::CreateLambda([NodeID = NodeID](float DeltaTime)
				{
					if (!GVersePredictsModule)
					{
						return false;
					}
					FNodeState* Node = GVersePredictsModule->FindNodeState(NodeID);
					if (!Node)
					{
						return false;
					}
					// A node's thunks run at most once per frame. The core ticker also runs delegates added during its tick,
					// so without this a replication pass that queues the next pass would have it run in the same tick.
					if (Node->LastTickThunksFrame == GFrameCounter)
					{
						return true;
					}
					Node->LastTickThunksFrame = GFrameCounter;

					Node->PendingTickThunks.LockRW([&](FPendingTickThunks& Thunks)
					{
						Thunks.Timer.Reset(); // nb: reset before RunPendingTickThunks in case
											  //	 CallAfterDelay is reentered
					});
					Node->RunPendingTickThunks();
					return false; // one-shot
				}),
				Delay);
#endif
		});
	}

	FVersePredictsID ObjectIdOf(const UObject* Obj)
	{
		FVersePredictsID* Result = IDFromObject.Find(Obj);
		checkf(Result || NodeID.IsClient(), TEXT("attempt to look up predicts-unknown object %s"), *DebugStr(Obj));
		return Result ? *Result : FVersePredictsID{};
	}
};

class FPredictsReachabilityCollector final
{
public:
	using FNodeSet = VersePredictsNet::FNodeSet;

	explicit FPredictsReachabilityCollector(IVersePredictsModule::FServerState& InServer)
		: Server(InServer)
	{
	}

	void Reset(const FNodeSet& InAllClients)
	{
		AllClients = InAllClients;
		Roots.Reset();
		RefusedObjects.Reset();
		Worklist.Reset();
		ReachablePerObject.Reset();
		AllClients.ForEach([this](FVersePredictsNode ClientNode)
		{
			ReachablePerClient[ClientNode.Value].ClearAllBits();
		});
	}

	void AddRoot(UObject* Object, FNodeSet Clients)
	{
		Roots.Add(Object, Clients);
	}

	void ComputeReachability();

private:
	UE::Net::FNetBitArray ReachablePerClient[VersePredictsNet::Config::MaxClients];
	friend struct IVersePredictsModule::FServerState;

	struct FWorkItem
	{
		UObject* Object;
		FNodeSet Clients;
	};

	FNodeSet AllClients;
	TMap<FVersePredictsID, FNodeSet> ReachablePerObject;
	TMap<UObject*, FNodeSet> Roots;
	// The UObjects that RegisterObject refused a cell in this pass.
	TSet<UObject*> RefusedObjects;
	TArray<FWorkItem> Worklist;

	void Visit(UObject* Object, FNodeSet IncomingClients);
	void HandleField(FProperty* Prop, void* ValuePtr);

	IVersePredictsModule::FServerState& Server;
	FNodeSet CurrentClients;
};

#if WITH_VERSE_VM
static bool GPredictsSendVObjectStubs = false;
static FAutoConsoleVariableRef CVarPredictsSendVObjectStubs(
	TEXT("Verse.Predicts.SendVObjectStubs"),
	GPredictsSendVObjectStubs,
	TEXT("Server on the new Verse VM: send a <predicts> reference to a plain Verse object (one whose class has no <predicts> vars) to clients as a VObjectStub. ")
	TEXT("Default off: the server sends no object in its place, so clients read the reference as unset (null, or false in an option). ")
	TEXT("Clients without the client-side stub fixes (FORT-1214467) crash on a stub. Changing it mid-session doesn't resend references already sent."));

/// Owned by the process-lifetime census root, so the GC thread never touches an FServerState.
struct FVObjectStubs
{
	TMap<Verse::VObject*, FVersePredictsID> ObjectIDFromVObjectStub;
	TArray<FVersePredictsID> DeadIDs;
};
#endif

static FIrisRelevancyInfo QueryIrisRelevancyInfo(const FVersePredictsManagedObjectHandler& Handler, UObject* Obj)
{
	const FIrisRelevancyInfo Info = Handler.ServerGetIrisRelevancyInfo(Obj);
	checkf(Info.Status == FIrisRelevancyInfo::EStatus::Tracked || Info.RelevancySource == nullptr,
		TEXT("RelevancySource is only valid for Tracked status"));
	return Info;
}

struct IVersePredictsModule::FServerState final : public FGCObject
{
	explicit FServerState(IVersePredictsModule& Module);

	FServerState(const FServerState&) = delete;
	FServerState(FServerState&&) = delete;
	FServerState& operator=(const FServerState&) = delete;
	FServerState& operator=(FServerState&&) = delete;

	FNodeState Node;
	FVersePredictsServerStats Stats;
#if WITH_VERSE_VM
	TMutexedValue<FVObjectStubs>& VObjectStubs;
#endif

	TUniquePtr<FVersePredictsReplication> _CachedRep;

	VersePredictsNet::FDirtyCells DirtyCells;
	TSet<FVersePredictsID> DeadCells;
	VersePredictsNet::FNetRelevancyState NetRelevancy;

#if WITH_ENGINE
	using FIrisHandle = UE::Net::FNetRefHandle;
#else
	using FIrisHandle = uint64;
#endif

	// Lazily allocated paged array mapping UObject::GetUniqueID() (InternalIndex) -> IrisSources slot.
	// OnIrisScopeChanged runs for every replicated object's scope edge; untracked objects miss with a
	// shift and two loads, without touching GUObjectArray or probing a hash map. Hits are validated
	// against IrisSources[Slot].Source.Get() == Obj to prevent InternalIndex reuse across GC.
	struct FSourceSlotTable
	{
		static constexpr uint32 PageShift = 12;
		static constexpr uint32 PageSize = 1u << PageShift;
		static constexpr uint32 PageMask = PageSize - 1u;

		TArray<TUniquePtr<int32[]>> Pages;

		int32 Find(uint32 UniqueID) const
		{
			const uint32 PageIndex = UniqueID >> PageShift;
			if (!Pages.IsValidIndex(static_cast<int32>(PageIndex)) || !Pages[PageIndex])
			{
				return INDEX_NONE;
			}
			return Pages[PageIndex][UniqueID & PageMask];
		}

		void Set(uint32 UniqueID, int32 Slot)
		{
			static_assert(INDEX_NONE == -1, "Memset 0xFF initialization expects INDEX_NONE == -1");
			const uint32 PageIndex = UniqueID >> PageShift;
			if (!Pages.IsValidIndex(static_cast<int32>(PageIndex)))
			{
				Pages.SetNum(static_cast<int32>(PageIndex) + 1);
			}
			if (!Pages[PageIndex])
			{
				Pages[PageIndex] = MakeUnique<int32[]>(PageSize);
				FMemory::Memset(Pages[PageIndex].Get(), 0xFF, PageSize * sizeof(int32));
			}
			Pages[PageIndex][UniqueID & PageMask] = Slot;
		}

		void ClearIfEquals(uint32 UniqueID, int32 ExpectedSlot)
		{
			const uint32 PageIndex = UniqueID >> PageShift;
			if (!Pages.IsValidIndex(static_cast<int32>(PageIndex)) || !Pages[PageIndex])
			{
				return;
			}
			int32& Entry = Pages[PageIndex][UniqueID & PageMask];
			if (Entry == ExpectedSlot)
			{
				Entry = INDEX_NONE;
			}
		}

		void Reset()
		{
			Pages.Reset();
		}
	};

	using FNodeSet = VersePredictsNet::FNodeSet;

	struct FIrisSource
	{
		TWeakObjectPtr<UObject> Source;
		uint32 SourceUniqueID{0};
		// The usable handle this source was last synced under; invalid when not replicating or COND_Never.
		FIrisHandle Handle{};
		// True when Source's own object cell is built from Handle; false when recorded only for followers.
		bool bOwnCellTracked{false};
		TArray<TWeakObjectPtr<UObject>, TInlineAllocator<4>> Followers;
		// Clients that observed a scope change on this source since the last SyncIrisSources pass.
		FNodeSet ClientsToCheck;
		// Subset of ClientsToCheck reported leaving scope since the last pass; in scope at sync means re-entry.
		FNodeSet ClientsScopedOut;
		bool bQueued{false};
	};

	TSparseArray<FIrisSource> IrisSources;
	FSourceSlotTable SourceSlotByUniqueID;
	// Valid recorded handles back to their IrisSources slot; read only on unresolved scope-outs.
	TMap<FIrisHandle, int32> HandleToSourceSlot;
	// Followers (e.g., input_events) to their source's IrisSources slot; never touched in OnIrisScopeChanged.
	TWeakObjMap<UObject, int32> FollowerToSourceSlot;
	TArray<int32> QueuedIrisSources;

	TWeakObjMap<UObject, TWeakObjSet<UObject>> EventTriggerRoots;

	struct FPredictsFuncSubscription
	{
		// The object the function is bound to, and the event object it is subscribed through.
		TWeakObjectPtr<UObject> Self;
		TWeakObjectPtr<UObject> Context;
		// False for a registration made without a context; Context is then null by construction, not by death.
		bool bHasContext{false};

		// String cells are never removed on the server, so this ID is valid for the record's life.
		FVersePredictsID FuncNameStringID;

		// The function cell currently standing for this subscription; invalid while Self or Context has no object cell.
		FVersePredictsID FuncCellID;
	};

	// Keyed by the function cell ID ServerRegisterPredictsFunc allocated and returned. That ID names the
	// subscription until ServerUnregisterPredictsFunc; FuncCellID differs from it once the function cell has
	// been re-created.
	TMap<FVersePredictsID, FPredictsFuncSubscription> PredictsFuncSubscriptions;

	/**
	 * Objects native code marked a registered field on (IVersePredictsModule::RegisterNativeReplicatedField):
	 * roots of the reachability walk, which otherwise reaches objects through <predicts> vars alone.
	 * Kept while a client is still owed one of the object's fields.
	 * By cell ID, since what is owed is that cell's dirty marks and ends with the cell.
	 */
	TSet<FVersePredictsID> NativeFieldRoots;

	/**
	 * Objects native code added as extra roots of the reachability walk (IVersePredictsModule::ServerAddExtraRoot):
	 * every relevant client receives their <predicts> vars, late joiners and range re-entry included,
	 * even when no handler or var references them. Kept by weak object pointer so a root outlives Iris handle recreation and drops when the object dies.
	 */
	TWeakObjSet<UObject> ExtraRoots;
	FPredictsReachabilityCollector ReachabilityCollector{*this};

	/** Classes ReportIncompatibleObject has already reported, so each incompatible class is reported once. */
	TSet<TObjectKey<UClass>> ReportedPredictsIncompatibleClasses;

	UE::Net::FNetBitArray SendableHeaders[VersePredictsNet::Config::MaxClients];
	UE::Net::FNetBitArray SendableObjects[VersePredictsNet::Config::MaxClients];

	bool bGCRan = false;

#if WITH_ENGINE
	FDelegateHandle IrisScopeChangedHandle;
	TWeakObjectPtr<UReplicationSystem> IrisRepSystem;
#endif

	static bool IsValidIrisHandle(FIrisHandle Handle)
	{
#if WITH_ENGINE
		return Handle.IsValid();
#else
		return Handle != 0;
#endif
	}

	// The usable Iris handle Source replicates under now; invalid when not replicating or COND_Never.
	FIrisHandle GetUsableIrisHandle(UObject* Source)
	{
		if (!Source)
		{
			return FIrisHandle{};
		}
#if WITH_ENGINE
		UReplicationSystem* RepSystem = IrisRepSystem.Get();
		UObjectReplicationBridge* Bridge = RepSystem ? RepSystem->GetReplicationBridgeAs<UObjectReplicationBridge>() : nullptr;
		if (!Bridge)
		{
			return FIrisHandle{};
		}
		const FIrisHandle Handle = Bridge->GetReplicatedRefHandle(Source);
		if (!Handle.IsValid() || Bridge->GetSubObjectNetCondition(Handle) == ELifetimeCondition::COND_Never)
		{
			return FIrisHandle{};
		}
		return Handle;
#else
		return Node.Module.DebugGetIrisHandle ? Node.Module.DebugGetIrisHandle(Source) : FIrisHandle{};
#endif
	}

	// The clients among Clients whose Iris scope holds Handle, the handle Source replicates under now.
	FNodeSet GetClientsWithIrisHandleInScope(UObject* Source, FIrisHandle Handle, const FNodeSet& Clients)
	{
		FNodeSet ClientsInScope;
#if WITH_ENGINE
		UReplicationSystem* RepSystem = IrisRepSystem.Get();
		check(RepSystem);

		FVersePredictsReplication* Replication = Rep();
		Clients.ForEach([&](FVersePredictsNode ClientNode)
		{
			const uint32 ConnectionId = Replication->GetClientConnectionId(ClientNode);
			if (ConnectionId != 0 && RepSystem->IsRelevantForConnection(
				Handle, ConnectionId, UE::Net::ERelevancyQueryFlags::Scope))
			{
				ClientsInScope.Add(ClientNode);
			}
		});
#else
		if (Node.Module.DebugIsObjectRelevantForClient)
		{
			Clients.ForEach([&](FVersePredictsNode ClientNode)
			{
				if (Node.Module.DebugIsObjectRelevantForClient(Source, ClientNode))
				{
					ClientsInScope.Add(ClientNode);
				}
			});
		}
#endif
		return ClientsInScope;
	}

	int32 FindIrisSourceSlot(const UObject* Source) const
	{
		if (!Source)
		{
			return INDEX_NONE;
		}
		const int32 Slot = SourceSlotByUniqueID.Find(Source->GetUniqueID());
		if (Slot != INDEX_NONE && IrisSources.IsValidIndex(Slot) && IrisSources[Slot].Source.Get() == Source)
		{
			return Slot;
		}
		return INDEX_NONE;
	}

	// Returns the IrisSources slot governing Obj (as a follower or as a directly tracked source), or INDEX_NONE.
	int32 FindTrackedSourceSlot(const UObject* Obj) const
	{
		if (!Obj)
		{
			return INDEX_NONE;
		}
		if (const int32* FollowerSlot = FollowerToSourceSlot.Find(Obj))
		{
			return IrisSources.IsValidIndex(*FollowerSlot) ? *FollowerSlot : INDEX_NONE;
		}
		const int32 OwnSlot = FindIrisSourceSlot(Obj);
		if (OwnSlot != INDEX_NONE && IrisSources[OwnSlot].bOwnCellTracked)
		{
			return OwnSlot;
		}
		return INDEX_NONE;
	}

	void QueueIrisSourceSlot(int32 Slot, const FNodeSet& Clients = {}, bool bScopedOut = false)
	{
		if (!IrisSources.IsValidIndex(Slot))
		{
			return;
		}
		FIrisSource& Record = IrisSources[Slot];
		Record.ClientsToCheck.Add(Clients);
		if (bScopedOut)
		{
			Record.ClientsScopedOut.Add(Clients);
		}
		if (!Record.bQueued)
		{
			Record.bQueued = true;
			QueuedIrisSources.Add(Slot);
		}
	}

	void MarkDependentFieldsDirty(const TWeakObjectPtr<UObject>& Referenced, const FNodeSet& Clients)
	{
		if (Clients.IsEmpty())
		{
			return;
		}

		const TWeakObjMap<UObject, TSet<FAnsiString>>* Referencers = NetRelevancy.Dependents.Find(Referenced);
		if (!Referencers)
		{
			return;
		}

		for (const auto& [Referencer, FieldNames] : *Referencers)
		{
			const FVersePredictsID* ReferencerCellID = Node.IDFromObject.Find(Referencer);
			if (!ReferencerCellID)
			{
				continue;
			}

			for (const FAnsiString& FieldName : FieldNames)
			{
				Clients.ForEach([&](FVersePredictsNode ClientNode)
				{
					DirtyCells.MarkFieldDirty(*ReferencerCellID, FieldName, ClientNode);
				});
			}
		}
	}

	// Emits OOB irrelevancy notices on !bRelevant so clients receiving a field-lane reference to an out-of-scope
	// cell apply null instead of holding the previous value waiting for a header that will never arrive.
	// Relevant first decisions leave Changes alone: clients treat unseen cells as relevant, and the cell's own
	// header and fields are already dirty since cell creation or client join.
	void WriteFirstRelevancyDecision(FVersePredictsID ObjectCellID, const FNodeSet& Clients, bool bRelevant)
	{
		if (Clients.IsEmpty())
		{
			return;
		}

		const uint32 Slot = ObjectCellID.Seq();
		NetRelevancy.MarkInitializedForClients(Slot, Clients);
		if (!bRelevant)
		{
			NetRelevancy.AddChangeForClients(ObjectCellID, Clients);
			return;
		}

		NetRelevancy.SetRelevantForClients(Slot, Clients);
		MarkDependentFieldsDirty(Node.Cells.FindChecked(ObjectCellID).Object.Obj, Clients);
	}

	int32 RegisterIrisTracking(UObject* Obj, UObject* RelevancySource)
	{
		UObject* Source = (RelevancySource && RelevancySource != Obj) ? RelevancySource : Obj;
		check(IsValid(Source));

		int32 Slot = FindIrisSourceSlot(Source);
		if (Slot == INDEX_NONE)
		{
			const uint32 UniqueID = Source->GetUniqueID();
			Slot = IrisSources.Emplace();
			FIrisSource& NewRecord = IrisSources[Slot];
			NewRecord.Source = Source;
			NewRecord.SourceUniqueID = UniqueID;
			SourceSlotByUniqueID.Set(UniqueID, Slot);

			const FIrisHandle CurrentHandle = GetUsableIrisHandle(Source);
			if (IsValidIrisHandle(CurrentHandle))
			{
				PREDICTS_LOG(Verbose, FVersePredictsNode::Server(), "%ls: iris handle recorded", *DebugStr(Source));
				NewRecord.Handle = CurrentHandle;
				HandleToSourceSlot.Add(CurrentHandle, Slot);
			}
		}

		FIrisSource& Record = IrisSources[Slot];
		if (Source != Obj)
		{
			if (const int32* ExistingSlot = FollowerToSourceSlot.Find(Obj))
			{
				check(*ExistingSlot == Slot);
			}
			else
			{
				Record.Followers.Add(Obj);
				FollowerToSourceSlot.Add(Obj, Slot);
			}
		}
		else
		{
			Record.bOwnCellTracked = true;
		}
		return Slot;
	}

	// Makes the first relevancy decision of the Undecided clients for a cell, or leaves them undecided.
	void MakeFirstRelevancyDecisions(FVersePredictsID ObjectCellID, const FNodeSet& Undecided)
	{
		const FPredictsCell::FObject& ObjectEntry = Node.Cells.FindChecked(ObjectCellID).Object;
		UObject* Obj = ObjectEntry.Obj.Get();
		if (!Obj)
		{
			return;
		}

		int32 TrackedSlot = FindTrackedSourceSlot(Obj);
		if (TrackedSlot == INDEX_NONE)
		{
			const FVersePredictsManagedObjectHandler* Handler = ObjectEntry.ManagedHandler;
			if (!Handler || !Handler->ServerGetIrisRelevancyInfo)
			{
				WriteFirstRelevancyDecision(ObjectCellID, Undecided, true);
				return;
			}

			const FIrisRelevancyInfo Info = QueryIrisRelevancyInfo(*Handler, Obj);

			static const TCHAR* StatusNames[] = {
				TEXT("AlwaysRelevant"), TEXT("NeverRelevant"), TEXT("Pending"), TEXT("Tracked")
			};
			PREDICTS_LOG(Verbose, FVersePredictsNode::Server(), "%ls: iris relevancy status = %ls",
				*DebugStr(ObjectCellID), StatusNames[static_cast<uint8>(Info.Status)]);

			switch (Info.Status)
			{
			case FIrisRelevancyInfo::EStatus::AlwaysRelevant:
				WriteFirstRelevancyDecision(ObjectCellID, Undecided, true);
				return;

			case FIrisRelevancyInfo::EStatus::NeverRelevant:
				WriteFirstRelevancyDecision(ObjectCellID, Undecided, false);
				return;

			case FIrisRelevancyInfo::EStatus::Pending:
				return;

			case FIrisRelevancyInfo::EStatus::Tracked:
				TrackedSlot = RegisterIrisTracking(Obj, Info.RelevancySource);
				break;
			}
		}

		FIrisSource& Record = IrisSources[TrackedSlot];
		UObject* Source = Record.Source.Get();
		if (!Source)
		{
			QueueIrisSourceSlot(TrackedSlot);
			ScheduleReplicationToClients();
			return;
		}

		const FIrisHandle CurrentHandle = GetUsableIrisHandle(Source);
		if (!IsValidIrisHandle(Record.Handle) || Record.Handle != CurrentHandle)
		{
			// Recorded handle ended, changed, or became COND_Never. SyncIrisSources tears down the cell
			// before the next walk; leave Undecided untouched so no header goes out for a dead identity.
			QueueIrisSourceSlot(TrackedSlot);
			ScheduleReplicationToClients();
			return;
		}

		const FNodeSet ClientsInScope = GetClientsWithIrisHandleInScope(Source, CurrentHandle, Undecided);
		FNodeSet ClientsOutOfScope = Undecided;
		ClientsOutOfScope.Remove(ClientsInScope);
		WriteFirstRelevancyDecision(ObjectCellID, ClientsInScope, true);
		WriteFirstRelevancyDecision(ObjectCellID, ClientsOutOfScope, false);
	}

	// Makes first relevancy decisions only; a decision that exists is never changed here.
	FNodeSet GetRelevantClients(FVersePredictsID ObjectCellID, const FNodeSet& ReadyClients)
	{
#if WITH_ENGINE
		static constexpr bool bUseReachability = true;
#else
		const bool bUseReachability = TestEnv::bUseReachabilityBasedReplication;
#endif
		if (!bUseReachability)
		{
			return ReadyClients;
		}

		const uint32 Slot = ObjectCellID.Seq();

		FNodeSet Undecided;
		ReadyClients.ForEach([&](FVersePredictsNode ClientNode)
		{
			if (!NetRelevancy.IsInitialized(ClientNode.Value, Slot))
			{
				Undecided.Add(ClientNode);
			}
		});

		if (!Undecided.IsEmpty())
		{
			MakeFirstRelevancyDecisions(ObjectCellID, Undecided);
		}

		return NetRelevancy.GetRelevantClients(Slot, ReadyClients);
	}

#if WITH_VERSE_VM
	FVersePredictsID RegisterVObjectStub(Verse::VObject* VObj)
	{
		FVersePredictsID SelfID;
		VObjectStubs.LockRW([&](FVObjectStubs& Stubs)
		{
			if (FVersePredictsID* MaybeSelfID = Stubs.ObjectIDFromVObjectStub.Find(VObj))
			{
				SelfID = *MaybeSelfID;
			}
			else
			{
				SelfID = Node.AllocateID(EPredictsKind::VObjectStub);
				Stubs.ObjectIDFromVObjectStub.Add(VObj, SelfID);
			}
		});
		return SelfID;
	}
#endif



	FVersePredictsReplication* Rep()
	{
		if (!_CachedRep)
		{
			_CachedRep = MakeUnique<FVersePredictsReplication>(Stats);
		}
		return _CachedRep.Get();
	}

	virtual void AddReferencedObjects(FReferenceCollector& Collector) override
	{
		PREDICTS_LOG_SCOPE(Verbose, Node.NodeID, "AddReferencedObjects");

#if !WITH_ENGINE
		if (_CachedRep)
		{
			_CachedRep->AddReferencedObjects(Collector);
		}
#endif
	}
	virtual FString GetReferencerName() const override { return TEXT("VersePredictsModule::Server"); }

	FVersePredictsID RegisterClass(UClass* Class, bool bMarkDirty)
	{
		const FNodeState::FInternedClass InternedClass{Node.InternClass(Class)};
		if (bMarkDirty && InternedClass.bNewClass)
		{
			MarkCellDirtyFor(FVersePredictsNode::Server(), InternedClass.ClassID);
			if (InternedClass.bNewClassPath)
			{
				MarkCellDirtyFor(FVersePredictsNode::Server(), InternedClass.PathStringID);
			}
		}

		return InternedClass.ClassID;
	}

	/**
	 * Native classes were written for the server, so a client shell of one is undefined behavior unless every native
	 * Verse class in its hierarchy opted in with @predicts_compatible. Returns the first one in Class's super chain,
	 * Class included, that did not, or null. Non-native Verse classes and plain C++ classes (such as `@import_as`
	 * bases) need no opt-in.
	 */
	static const UVerseClass* FindIncompatibleNativeClass(const UVerseClass& Class)
	{
		for (const UClass* ChainClass = &Class; ChainClass != nullptr; ChainClass = ChainClass->GetSuperClass())
		{
			const UVerseClass* VerseClass = Cast<UVerseClass>(ChainClass);
			if (VerseClass != nullptr && (VerseClass->IsNativeBound() || VerseClass->IsUHTNative()) && !VerseClass->IsPredictsCompatible())
			{
				return VerseClass;
			}
		}
		return nullptr;
	}

	/** Logs that Obj is not replicated, and raises a Verse runtime error in RuntimeErrorAndIgnoreObject, once per class. */
	void ReportIncompatibleObject(
		const UObject& Obj,
		const UVerseClass& Class,
		const UVerseClass& IncompatibleNativeClass,
		Verse::EPredictsNativeClassCompatibilityEnforcement Enforcement)
	{
		bool bAlreadyReported = false;
		ReportedPredictsIncompatibleClasses.Add(TObjectKey<UClass>(&Class), &bAlreadyReported);
		if (bAlreadyReported)
		{
			return;
		}

		PREDICTS_LOG(Warning, FVersePredictsNode::Server(), "%ls cannot be replicated: native class %ls lacks @predicts_compatible",
			*DebugStr(&Obj), *IncompatibleNativeClass.GetName());
		if (Enforcement != Verse::EPredictsNativeClassCompatibilityEnforcement::RuntimeErrorAndIgnoreObject)
		{
			return;
		}

		// Replication runs from a ticker with no active content scope, and RaiseVerseRuntimeError only reports to the
		// user while one is active. The transient scope is what gets terminated, so the session keeps running.
		TOptional<verse::FTransientContentScopeGuard> ContentScopeGuard;
		if (!verse::FContentScopeGuard::IsActive())
		{
#if WITH_ENGINE
			ContentScopeGuard.Emplace(Obj.GetWorld());
#else
			ContentScopeGuard.Emplace(nullptr);
#endif
		}
		RAISE_VERSE_RUNTIME_ERROR_FORMAT(
			Verse::ERuntimeDiagnostic::ErrRuntime_NativeInternal,
			TEXT("An object of class `%s` cannot be replicated by <predicts> because its native class `%s` does not support prediction."),
			*Class.GetName(),
			*IncompatibleNativeClass.GetName());
	}

	FVersePredictsID RegisterObject(UObject* Obj)
	{
		if (!QueuedIrisSources.IsEmpty() && SyncIrisSources())
		{
			ScheduleReplicationToClients();
		}
		return RegisterObjectForWalk(Obj);
	}

	FVersePredictsID RegisterObjectForWalk(UObject* Obj)
	{
		if (!IsValid(Obj))
		{
			return {};
		}

		if (const FVersePredictsID* ExistingID = Node.IDFromObject.Find(Obj))
		{
			PREDICTS_LOG(VeryVerbose, FVersePredictsNode::Server(), "%ls already registered", *DebugStr(Obj));
			return *ExistingID;
		}

		auto&& HasLiveUsableHandle = [this, Obj](int32 TrackedSlot) -> bool
		{
			const FIrisSource& Record = IrisSources[TrackedSlot];
			if (!IsValidIrisHandle(Record.Handle))
			{
				PREDICTS_LOG(VeryVerbose, FVersePredictsNode::Server(), "%ls not registered: no live iris handle", *DebugStr(Obj));
				return false;
			}
			UObject* Source = Record.Source.Get();
			if (!Source || GetUsableIrisHandle(Source) != Record.Handle)
			{
				QueueIrisSourceSlot(TrackedSlot);
				ScheduleReplicationToClients();
				PREDICTS_LOG(VeryVerbose, FVersePredictsNode::Server(), "%ls not registered: stale iris handle", *DebugStr(Obj));
				return false;
			}
			return true;
		};

		// Known tracked objects without a live usable handle short-circuit before scanning handlers.
		int32 TrackedSlot = FindTrackedSourceSlot(Obj);
		if (TrackedSlot != INDEX_NONE && !HasLiveUsableHandle(TrackedSlot))
		{
			return {};
		}

		uint32 ObjHandlerContext = 0;
		const FVersePredictsManagedObjectHandler* ObjHandler = nullptr;
		for (const auto& [Context, Handler] : Node.Module._ManagedObjectHandlers)
		{
			check(Handler && Handler->ServerClaimObject);
			if (Handler->ServerClaimObject(Obj))
			{
				ObjHandlerContext = Context;
				ObjHandler = Handler.Get();
				break;
			}
		}

		if (TrackedSlot == INDEX_NONE && ObjHandler && ObjHandler->ServerGetIrisRelevancyInfo)
		{
			const FIrisRelevancyInfo Info = QueryIrisRelevancyInfo(*ObjHandler, Obj);
			switch (Info.Status)
			{
			case FIrisRelevancyInfo::EStatus::NeverRelevant:
			case FIrisRelevancyInfo::EStatus::Pending:
				PREDICTS_LOG(VeryVerbose, FVersePredictsNode::Server(), "%ls not registered: iris status prevents cell", *DebugStr(Obj));
				return {};

			case FIrisRelevancyInfo::EStatus::Tracked:
				TrackedSlot = RegisterIrisTracking(Obj, Info.RelevancySource);
				if (!HasLiveUsableHandle(TrackedSlot))
				{
					return {};
				}
				break;

			case FIrisRelevancyInfo::EStatus::AlwaysRelevant:
				break;
			}
		}

		// A handler with ClientFindObjectWithID resolves the client's own object and never falls back to a shell, so
		// only objects the client builds as shells need @predicts_compatible.
		const bool bClientBuildsShell = !ObjHandler || !ObjHandler->ClientFindObjectWithID;
		UVerseClass* VerseClass = Cast<UVerseClass>(Obj->GetClass());
		const Verse::EPredictsNativeClassCompatibilityEnforcement Enforcement =
			static_cast<Verse::EPredictsNativeClassCompatibilityEnforcement>(Verse::CVarPredictsNativeClassCompatibilityEnforcement.GetValueOnAnyThread());
		if (bClientBuildsShell && VerseClass && Enforcement != Verse::EPredictsNativeClassCompatibilityEnforcement::None)
		{
			if (const UVerseClass* IncompatibleNativeClass = FindIncompatibleNativeClass(*VerseClass))
			{
				ReportIncompatibleObject(*Obj, *VerseClass, *IncompatibleNativeClass, Enforcement);
				PREDICTS_LOG(VeryVerbose, FVersePredictsNode::Server(), "%ls not registered: refused by native class compatibility", *DebugStr(Obj));
				return {};
			}
		}

		++Stats.NumObjectsRegistered;

		const FVersePredictsID HeaderCellID = Node.AllocateID(EPredictsKind::ObjectHeader);
		const FVersePredictsID ObjectCellID = ObjectCellIDFrom(HeaderCellID);

		FPredictsCell HeaderCell{FPredictsCell::FObjectHeader{ObjHandlerContext}};
		if (VerseClass)
		{
			HeaderCell.ObjectHeader.ClassCellID = RegisterClass(VerseClass, /* bMarkDirty = */ true);
		}
		Node.Cells.Add(HeaderCellID, HeaderCell);

		Node.AssociateObjectWithID(Obj, ObjectCellID, ObjHandler);

		MarkCellDirtyFor(FVersePredictsNode::Server(), HeaderCellID);
		MarkCellDirtyFor(FVersePredictsNode::Server(), ObjectCellID);
		ScheduleReplicationToClients();

		return ObjectCellID;
	}

	void OnPlayerJoined(APlayerController* Player)
	{
		PREDICTS_LOG(Verbose, FVersePredictsNode::Server(), "OnPlayerJoined: %ls", *DebugStr(Player));
		Rep()->OnPlayerJoined(Player);
	}

	void AddEventTriggers(UObject* Root, std::initializer_list<UObject*> Events)
	{
		RegisterObject(Root);
		for (UObject* Event : Events)
		{
			RegisterObject(Event);
			EventTriggerRoots.FindOrAdd(Event).Add(Root);
		}
		ScheduleReplicationToClients();
	}

	void ComputeReachability(const FNodeSet& Clients);

	void MarkCellDirtyFor(FVersePredictsNode DirtyForNode, FVersePredictsID CellID)
	{
		if (CellID.Kind() != EPredictsKind::Object)
		{
			DirtyCells.MarkDirty(CellID, DirtyForNode);
			return;
		}

		FPredictsCell* ObjectCell = Node.Cells.Find(CellID);
		check(ObjectCell);

		UObject* Obj = ObjectCell->Object.Obj.Get();
		check(IsValid(Obj));
		if (const UVerseClass* Class = Cast<UVerseClass>(Obj->GetClass()))
		{
			for (const FAnsiString& FieldName : VersePredictsNet::GetClassFieldLayout(*Class).FullStateFieldNames())
			{
				DirtyCells.MarkFieldDirty(CellID, FieldName, DirtyForNode);
			}
		}
	}

	FPredictsCell::FObjectHeader& GetObjectNetID(
		FVersePredictsNode ClientNode, FVersePredictsID ObjectCellID, UObject* Obj)
	{
		FPredictsCell* HeaderCell = Node.Cells.Find(HeaderCellIDFrom(ObjectCellID));
		check(HeaderCell);

		FPredictsCell::FObjectHeader& Header = HeaderCell->ObjectHeader;
		if (Header.ManagedContext && !Header.ManagedID)
		{
			UNetConnection* Connection = Rep()->GetClientConnection(ClientNode);
#if WITH_ENGINE
			check(Connection);
#endif

			Header.ManagedID = new TArray<uint8>();
			FVersePredictsManagedObjectServer Info{
				nullptr, Connection, ClientNode, FMemoryWriter{*Header.ManagedID}};

			const FVersePredictsManagedObjectHandler* Handler = Node.Cells.FindChecked(ObjectCellID).Object.ManagedHandler;
			check(Handler);
			if (Handler->ServerGetObjectID)
			{
				Handler->ServerGetObjectID(Obj, Info);
			}
		}

		return Header;
	}

	bool ApplyClientRelevancy(FVersePredictsID CellID, FVersePredictsNode ClientNode, bool bRelevant, bool bResendIfUnchanged)
	{
		const uint32 Slot = CellID.Seq();
		const bool bIsInitialized = NetRelevancy.IsInitialized(ClientNode.Value, Slot);
		const bool bWasRelevant = bIsInitialized && NetRelevancy.IsRelevant(ClientNode.Value, Slot);
		if (!bIsInitialized)
		{
			NetRelevancy.MarkInitialized(ClientNode.Value, Slot);
		}

		const bool bChanged = (bWasRelevant != bRelevant);
		if (!bChanged && !(bRelevant && bResendIfUnchanged))
		{
			return false;
		}

		if (bChanged)
		{
			PREDICTS_LOG(Verbose, FVersePredictsNode::Server(), "%ls: net relevancy of %ls changed to %d",
				*DebugStr(ClientNode), *DebugStr(CellID), bRelevant);
			NetRelevancy.SetRelevant(ClientNode.Value, Slot, bRelevant);
			NetRelevancy.ChangesByClient[ClientNode.Value].Add(CellID);
		}

		if (bRelevant)
		{
			MarkCellDirtyFor(ClientNode, HeaderCellIDFrom(CellID));
			MarkCellDirtyFor(ClientNode, CellID);
			FNodeSet Client;
			Client.Add(ClientNode);
			MarkDependentFieldsDirty(Node.Cells.FindChecked(CellID).Object.Obj, Client);
		}

		return true;
	}

	// A function cell that names the object cell is left to UpdateFuncCells in the next replication pass.
	void TearDownObjectCells(FVersePredictsID ObjectCellID)
	{
		FPredictsCell* ObjectCell = Node.Cells.Find(ObjectCellID);
		check(ObjectCell);
		const FVersePredictsID HeaderCellID = HeaderCellIDFrom(ObjectCellID);

		Node.IDFromObject.Remove(ObjectCell->Object.Obj);
		Node.Module._NodeFromObject.Remove(ObjectCell->Object.Obj);

		DirtyCells.ClearForAllClients(ObjectCellID);
		DirtyCells.ClearForAllClients(HeaderCellID);
		NetRelevancy.ClearSlot(ObjectCellID);
		NativeFieldRoots.Remove(ObjectCellID);

		DeadCells.Add(ObjectCellID);
		DeadCells.Add(HeaderCellID);

		Node.RemoveCell(ObjectCellID);
	}

	void UnlinkIrisHandle(int32 Slot)
	{
		FIrisHandle& Handle = IrisSources[Slot].Handle;
		if (!IsValidIrisHandle(Handle))
		{
			return;
		}
		if (const int32* MappedSlot = HandleToSourceSlot.Find(Handle); MappedSlot && *MappedSlot == Slot)
		{
			HandleToSourceSlot.Remove(Handle);
		}
		Handle = FIrisHandle{};
	}

	void TearDownIrisSourceCells(FIrisSource& Record)
	{
		if (Record.bOwnCellTracked)
		{
			if (const FVersePredictsID* ObjectCellID = Node.IDFromObject.Find(Record.Source))
			{
				TearDownObjectCells(*ObjectCellID);
			}
		}

		for (const TWeakObjectPtr<UObject>& Follower : Record.Followers)
		{
			if (const FVersePredictsID* FollowerCellID = Node.IDFromObject.Find(Follower))
			{
				TearDownObjectCells(*FollowerCellID);
			}
		}
	}

	void RemoveIrisSourceSlot(int32 Slot)
	{
		FIrisSource& Record = IrisSources[Slot];
		SourceSlotByUniqueID.ClearIfEquals(Record.SourceUniqueID, Slot);
		UnlinkIrisHandle(Slot);
		TearDownIrisSourceCells(Record);
		for (const TWeakObjectPtr<UObject>& Follower : Record.Followers)
		{
			FollowerToSourceSlot.Remove(Follower);
		}
		IrisSources.RemoveAt(Slot);
	}

	// Ends the identity clients were given for Obj: its object cells are torn down, and the next walk that
	// reaches Obj gives it new ones, whose identity its handler is asked for then. Its handle record stays,
	// so an object already followed by its Iris handle is not asked for its relevancy again. A follower is
	// left alone: its identity is built from its source's handle, and SyncIrisSources ends it with that handle.
	void UnregisterObject(UObject* Obj)
	{
		if (FollowerToSourceSlot.Contains(Obj))
		{
			return;
		}

		const FVersePredictsID* ObjectCellID = Node.IDFromObject.Find(Obj);
		if (!ObjectCellID)
		{
			return;
		}

		PREDICTS_LOG(Verbose, FVersePredictsNode::Server(), "%ls: unregistered", *DebugStr(Obj));

		TearDownObjectCells(*ObjectCellID);
		ScheduleReplicationToClients();
	}

	// Single writer for Iris-derived handle and scope state. Reconciles every queued source against live Iris
	// ground truth before a walk or outside-walk registration. Returns true if any state changed.
	bool SyncIrisSources()
	{
		if (QueuedIrisSources.IsEmpty())
		{
			return false;
		}

		const TArray<int32> SlotsToSync = MoveTemp(QueuedIrisSources);
		QueuedIrisSources.Reset();

		bool bAnyChange = false;
		for (const int32 Slot : SlotsToSync)
		{
			if (!IrisSources.IsValidIndex(Slot))
			{
				continue;
			}
			FIrisSource& Record = IrisSources[Slot];
			if (!Record.bQueued)
			{
				continue;
			}
			Record.bQueued = false;

			const FNodeSet ClientsToCheck = Record.ClientsToCheck;
			const FNodeSet ClientsScopedOut = Record.ClientsScopedOut;
			Record.ClientsToCheck = {};
			Record.ClientsScopedOut = {};

			UObject* Source = Record.Source.Get();
			if (!Source)
			{
				RemoveIrisSourceSlot(Slot);
				bAnyChange = true;
				continue;
			}

			const FIrisHandle CurrentHandle = GetUsableIrisHandle(Source);
			const bool bHasRecorded = IsValidIrisHandle(Record.Handle);
			const bool bHasCurrent = IsValidIrisHandle(CurrentHandle);
			if (bHasRecorded != bHasCurrent || (bHasCurrent && Record.Handle != CurrentHandle))
			{
				if (bHasRecorded)
				{
					PREDICTS_LOG(Verbose, FVersePredictsNode::Server(), "%ls: iris handle retired", *DebugStr(Source));
					UnlinkIrisHandle(Slot);
					TearDownIrisSourceCells(Record);
					bAnyChange = true;
				}
				if (bHasCurrent)
				{
					PREDICTS_LOG(Verbose, FVersePredictsNode::Server(), "%ls: iris handle recorded", *DebugStr(Source));
					Record.Handle = CurrentHandle;
					HandleToSourceSlot.Add(CurrentHandle, Slot);
					bAnyChange = true;
				}
				continue;
			}

			if (!bHasCurrent || ClientsToCheck.IsEmpty())
			{
				continue;
			}

			TArray<FVersePredictsID, TInlineAllocator<8>> LiveCells;
			if (Record.bOwnCellTracked)
			{
				if (const FVersePredictsID* OwnCellID = Node.IDFromObject.Find(Source))
				{
					LiveCells.Add(*OwnCellID);
				}
			}
			for (const TWeakObjectPtr<UObject>& Follower : Record.Followers)
			{
				if (const FVersePredictsID* FollowerCellID = Follower.IsValid() ? Node.IDFromObject.Find(Follower) : nullptr)
				{
					LiveCells.Add(*FollowerCellID);
				}
			}
			if (LiveCells.IsEmpty())
			{
				continue;
			}

			FNodeSet DecidedCandidates;
			ClientsToCheck.ForEach([&](FVersePredictsNode ClientNode)
			{
				for (FVersePredictsID CellID : LiveCells)
				{
					if (NetRelevancy.IsInitialized(ClientNode.Value, CellID.Seq()))
					{
						DecidedCandidates.Add(ClientNode);
						break;
					}
				}
			});
			if (DecidedCandidates.IsEmpty())
			{
				continue;
			}

			const FNodeSet ClientsInScope = GetClientsWithIrisHandleInScope(Source, CurrentHandle, DecidedCandidates);
			DecidedCandidates.ForEach([&](FVersePredictsNode ClientNode)
			{
				const bool bInScope = ClientsInScope.Contains(ClientNode);
				const bool bResendOnReentry = ClientsScopedOut.Contains(ClientNode);
				for (FVersePredictsID CellID : LiveCells)
				{
					if (NetRelevancy.IsInitialized(ClientNode.Value, CellID.Seq()))
					{
						bAnyChange |= ApplyClientRelevancy(CellID, ClientNode, bInScope, bResendOnReentry);
					}
				}
			});
		}

		return bAnyChange;
	}

	void TombstoneFuncCell(FPredictsFuncSubscription& Subscription)
	{
		if (!Subscription.FuncCellID.IsValid())
		{
			return;
		}

		Node.RemoveCell(Subscription.FuncCellID);
		DirtyCells.ClearForAllClients(Subscription.FuncCellID);
		DeadCells.Add(Subscription.FuncCellID);
		Subscription.FuncCellID = FVersePredictsID{};
	}

	// Runs after a GC, once the cells of collected UObjects are removed: drops what the UObject-keyed state
	// and the subscription records hold about collected UObjects.
	void RemoveDeadRelevancySources()
	{
		TArray<int32, TInlineAllocator<16>> SlotsToRemove;
		for (TSparseArray<FIrisSource>::TIterator It{IrisSources.CreateIterator()}; It; ++It)
		{
			const int32 Slot = It.GetIndex();
			FIrisSource& Record = *It;
			if (!Record.Source.IsValid())
			{
				SlotsToRemove.Add(Slot);
				continue;
			}

			for (int32 FollowerIndex = Record.Followers.Num() - 1; FollowerIndex >= 0; --FollowerIndex)
			{
				if (!Record.Followers[FollowerIndex].IsValid())
				{
					FollowerToSourceSlot.Remove(Record.Followers[FollowerIndex]);
					Record.Followers.RemoveAtSwap(FollowerIndex);
				}
			}

			if (!Record.bOwnCellTracked && Record.Followers.IsEmpty())
			{
				SlotsToRemove.Add(Slot);
			}
		}

		for (const int32 Slot : SlotsToRemove)
		{
			RemoveIrisSourceSlot(Slot);
		}

		for (TWeakObjMap<UObject, TWeakObjSet<UObject>>::TIterator It{EventTriggerRoots.CreateIterator()}; It; ++It)
		{
			if (!It.Key().IsValid())
			{
				It.RemoveCurrent();
				continue;
			}

			for (TWeakObjSet<UObject>::TIterator RootIt{It.Value().CreateIterator()}; RootIt; ++RootIt)
			{
				if (!RootIt->IsValid())
				{
					RootIt.RemoveCurrent();
				}
			}
			if (It.Value().IsEmpty())
			{
				It.RemoveCurrent();
			}
		}

		NetRelevancy.RemoveDependentsOfCollectedObjects();

		for (TMap<FVersePredictsID, FPredictsFuncSubscription>::TIterator It{PredictsFuncSubscriptions.CreateIterator()}; It; ++It)
		{
			FPredictsFuncSubscription& Subscription = It.Value();
			if (Subscription.Self.IsValid() && (!Subscription.bHasContext || Subscription.Context.IsValid()))
			{
				continue;
			}

			TombstoneFuncCell(Subscription);
			It.RemoveCurrent();
		}
	}

	void UnlinkAndGatherDeadObjects()
	{
		TArray<FVersePredictsID> DeadObjectCellIDs;
		for (const auto& [CellID, Cell] : Node.Cells.OfKind(EPredictsKind::Object))
		{
			if (Cell.Object.Obj.IsValid())
			{
				continue;
			}
			DeadObjectCellIDs.Add(CellID);
		}

		for (FVersePredictsID ObjectCellID : DeadObjectCellIDs)
		{
			TearDownObjectCells(ObjectCellID);
		}

		RemoveDeadRelevancySources();
	}

	void UnlinkDeadClients(VersePredictsNet::FNodeSet DeadNodes)
	{
		DirtyCells.ClearNodes(DeadNodes);

		DeadNodes.ForEach([this](FVersePredictsNode DeadNode)
		{
			NetRelevancy.ClearClient(DeadNode);
		});
	}

	void Reset()
	{
		IrisSources.Reset();
		SourceSlotByUniqueID.Reset();
		HandleToSourceSlot.Reset();
		FollowerToSourceSlot.Reset();
		QueuedIrisSources.Reset();
#if WITH_ENGINE
		if (IrisScopeChangedHandle.IsValid())
		{
			if (UReplicationSystem* RepSystem = IrisRepSystem.Get())
			{
				RepSystem->GetDelegates().OnConnectionObjectScopeChanged().Remove(IrisScopeChangedHandle);
			}
			IrisScopeChangedHandle.Reset();
		}
		IrisRepSystem.Reset();
#endif

		if (_CachedRep)
		{
			PREDICTS_LOG(Verbose, Node.NodeID, "\t... reset replication %p", _CachedRep.Get());
			_CachedRep.Reset();
		}

#if WITH_VERSE_VM
		VObjectStubs.LockRW([](FVObjectStubs& Stubs)
		{
			Stubs = {};
		});
#endif
	}

#if !WITH_ENGINE
	void DebugReplicateToClients()
	{
		PREDICTS_LOG(Verbose, FVersePredictsNode::Server(), "DEBUG replicate to clients");

		// FrankenTest clients consume one payload per call, so replicate even when nothing is dirty.
		ScheduleReplicationToClients();
		while (Node.RunPendingTickThunks())
		{
			// nothing here
		}

		if (TestEnv::IsFrankenClient())
		{
			DirtyCells.Empty();
		}

		if (!TestEnv::bUseReachabilityBasedReplication && Rep()->HasClients())
		{
			if (!DirtyCells.IsEmpty())
			{
				for (int32 NodeIdx = 0; NodeIdx < VersePredictsNet::Config::MaxClients; ++NodeIdx)
				{
					for (int32 KindIdx = 0; KindIdx < FVersePredictsID::NumKinds; ++KindIdx)
					{
						DirtyCells.DirtyBits[NodeIdx][KindIdx].ForAllSetBits([&](uint32 Slot)
						{
							PREDICTS_LOG(Warning, FVersePredictsNode{NodeIdx},
								"  lingering dirty bit: kind=%d slot=%u", KindIdx, Slot);
						});
					}
				}
				for (const auto& [CellID, Vars] : DirtyCells.DirtyFields)
				{
					for (const auto& [VarName, Nodes] : Vars)
					{
						PREDICTS_LOG(Warning, FVersePredictsNode::Server(),
							"  lingering DirtyField: %ls.%s", *DebugStr(CellID), *VarName);
					}
				}
				check(false);
			}
		}
	}
#endif

	void ScheduleReplicationToClients()
	{
		Rep()->MarkDirty();
	}

	void OnClientConnectionReady(AVersePredictsClientConnection* Connection)
	{
		PREDICTS_LOG(Verbose, Node.NodeID, "connection ready: %ls", *DebugStr(Connection->NodeID()));

		FVersePredictsNode ClientNode = Connection->NodeID();
		// Marked cells would stay dirty for good: nothing is replicated to a cut-off client.
		if (Rep()->IsClientCutOff(ClientNode))
		{
			return;
		}
		for (int32 KindIdx = 0; KindIdx < FVersePredictsID::NumKinds; ++KindIdx)
		{
			EPredictsKind Kind = static_cast<EPredictsKind>(KindIdx);
			for (const auto& [CellID, Cell] : Node.Cells.OfKind(Kind))
			{
				if (Kind == EPredictsKind::Object && !Cell.Object.Obj.IsValid())
				{
					continue;
				}
				MarkCellDirtyFor(ClientNode, CellID);
			}
		}

		Rep()->OnClientConnectionReady(Connection);

#if WITH_ENGINE
		if (UReplicationSystem* CurrentRepSystem = UE::Net::FReplicationSystemUtil::GetReplicationSystem(Connection->GetWorld()))
		{
			UReplicationSystem* CachedRepSystem = IrisRepSystem.Get();
			if (CachedRepSystem != CurrentRepSystem)
			{
				if (CachedRepSystem && IrisScopeChangedHandle.IsValid())
				{
					CachedRepSystem->GetDelegates().OnConnectionObjectScopeChanged().Remove(IrisScopeChangedHandle);
				}
				IrisScopeChangedHandle.Reset();

				HandleToSourceSlot.Reset();
				for (TSparseArray<FIrisSource>::TIterator It{IrisSources.CreateIterator()}; It; ++It)
				{
					FIrisSource& Record = *It;
					Record.Handle = FIrisHandle{};
					Record.ClientsToCheck = {};
					Record.ClientsScopedOut = {};
					TearDownIrisSourceCells(Record);
					QueueIrisSourceSlot(It.GetIndex());
				}

				IrisRepSystem = CurrentRepSystem;
				IrisScopeChangedHandle = CurrentRepSystem->GetDelegates().OnConnectionObjectScopeChanged().Add(
					UE::Net::FReplicationSystemDelegates::FConnectionObjectScopeChangedDelegate::FDelegate::CreateRaw(
						this, &FServerState::OnIrisScopeChanged));
			}
		}
#endif

		ScheduleReplicationToClients();
	}

#if WITH_ENGINE
	void OnIrisScopeChanged(
		UE::Net::FConnectionHandle ConnectionHandle,
		const UE::Net::FNetBitArrayView& NewlyInScope,
		const UE::Net::FNetBitArrayView& NewlyOutOfScope,
		UE::Net::FReplicationSystemDelegates::FResolveObjectFromIndex ResolveObject)
	{
		const uint32 ConnectionId = ConnectionHandle.GetParentConnectionId();
		FNodeSet Nodes;
		if (const FVersePredictsReplication::FConnectionNodes* ClientNodes = Rep()->GetNodesByConnectionID().Find(ConnectionId))
		{
			// Iris scopes the parent connection, so splitscreen players on it gain and lose relevancy together.
			for (FVersePredictsNode ClientNode : *ClientNodes)
			{
				Nodes.Add(ClientNode);
			}
		}

		bool bTouchedAny = false;
		NewlyOutOfScope.ForAllSetBits([&](uint32 Index)
		{
			const UE::Net::FReplicationSystemDelegates::FResolvedObject Resolved = ResolveObject(Index);
			int32 Slot = INDEX_NONE;
			if (Resolved.Object)
			{
				Slot = FindIrisSourceSlot(Resolved.Object);
			}
			else if (IsValidIrisHandle(Resolved.Handle))
			{
				if (const int32* FoundSlot = HandleToSourceSlot.Find(Resolved.Handle))
				{
					Slot = *FoundSlot;
				}
			}
			if (Slot != INDEX_NONE)
			{
				QueueIrisSourceSlot(Slot, Nodes, /* bScopedOut = */ true);
				bTouchedAny = true;
			}
		});

		NewlyInScope.ForAllSetBits([&](uint32 Index)
		{
			const UE::Net::FReplicationSystemDelegates::FResolvedObject Resolved = ResolveObject(Index);
			const int32 Slot = FindIrisSourceSlot(Resolved.Object);
			if (Slot != INDEX_NONE)
			{
				QueueIrisSourceSlot(Slot, Nodes, /* bScopedOut = */ false);
				bTouchedAny = true;
			}
		});

		if (bTouchedAny)
		{
			ScheduleReplicationToClients();
		}
	}
#endif

	/** Forgets FieldName marked dirty on Obj before the pass sent it. */
	void ClearObjectFieldDirty(UObject* Obj, const FAnsiString& FieldName)
	{
		if (const FVersePredictsID* ObjectCellID = Node.IDFromObject.Find(Obj))
		{
			DirtyCells.ClearFieldDirty(*ObjectCellID, FieldName);
		}
	}

	void MarkObjectFieldDirty(UObject* Obj, const FAnsiString& FieldName)
	{
		UVerseClass* VerseClass = Cast<UVerseClass>(Obj->GetClass());
		if (!VerseClass)
		{
			// TODO: for prefabs, if `entity` gains mutable `<predicts>` fields of its own this Cast<>
			//		 needs to be expanded to search up the SuperStruct hierarchy to detect `UVerseClass`
			//		 supers so that the prefab can be properly marked dirty. (VerseVM does something
			//		 similar.)
			return;
		}

		FVersePredictsID* ObjectCellID = Node.IDFromObject.Find(Obj);
		if (!ObjectCellID)
		{
			// object not yet registered — first replication will send all fields.
			return;
		}

		const FPredictsVarInfo* VarInfo = VerseClass->FindPredictsVar(FieldName);
		if (VarInfo && VarInfo->bExtern)
		{
			return;
		}
		if (VarInfo == nullptr)
		{
			/**
			 * Not a <predicts> var: a field native code registered to travel with the payload,
			 * whose object no var leads the reachability walk to.
			 */
			if (Node.Module.FindNativeReplicatedField(VerseClass, FieldName) == nullptr)
			{
				PREDICTS_LOG(Warning, FVersePredictsNode::Server(), "field `%s` of %ls is neither a <predicts> var nor a registered native field; not replicated", *FieldName, *DebugStr(Obj));
				return;
			}
			if (!ExtraRoots.Contains(Obj))
			{
				NativeFieldRoots.Add(*ObjectCellID);
			}
		}

		PREDICTS_LOG(VeryVerbose, FVersePredictsNode::Server(), "dirty %ls[%s]",
			*DebugStr(*ObjectCellID), *FieldName);

		++Stats.NumFieldDirtyMarks;
		DirtyCells.MarkFieldDirty(*ObjectCellID, FieldName, FVersePredictsNode::Server());

		ScheduleReplicationToClients();
	}

	void AddExtraRoot(UObject* Obj)
	{
		RegisterObject(Obj);
		bool bAlreadyRooted = false;
		ExtraRoots.Add(Obj, &bAlreadyRooted);
		if (!bAlreadyRooted)
		{
			ScheduleReplicationToClients();
		}
	}

	void RemoveExtraRoot(UObject* Obj)
	{
		if (!ExtraRoots.IsEmpty())
		{
			ExtraRoots.Remove(Obj);
		}
	}

	void UnregisterPredictsFunc(FVersePredictsID SubscriptionID)
	{
		FPredictsFuncSubscription Subscription;
		RETURN_UNLESS(PredictsFuncSubscriptions.RemoveAndCopyValue(SubscriptionID, Subscription));

		PREDICTS_LOG(VeryVerbose, FVersePredictsNode::Server(), "ServerUnregisterPredictsFunc %ls",
			*DebugStr(SubscriptionID));

		if (Subscription.FuncCellID.IsValid())
		{
			TombstoneFuncCell(Subscription);
			ScheduleReplicationToClients();
		}
	}

	// The value of the function cell that stands for a subscription now. Unset while Self, or Context for a
	// subscription that has one, has no object cell.
	TOptional<FPredictsCell::FFunc> MakeFuncValue(const FPredictsFuncSubscription& Subscription)
	{
		const FVersePredictsID* SelfID = Node.IDFromObject.Find(Subscription.Self);
		if (!SelfID)
		{
			return NullOpt;
		}

		FVersePredictsID ContextID;
		if (Subscription.bHasContext)
		{
			const FVersePredictsID* FoundContextID = Node.IDFromObject.Find(Subscription.Context);
			if (!FoundContextID)
			{
				return NullOpt;
			}
			ContextID = *FoundContextID;
		}

		return FPredictsCell::FFunc{ContextID, *SelfID, Subscription.FuncNameStringID};
	}

	void AddFuncCell(FPredictsFuncSubscription& Subscription, FVersePredictsID FuncCellID, const FPredictsCell::FFunc& FuncValue)
	{
		FPredictsCell Cell{FuncValue};
		Node.Cells.Add(FuncCellID, Cell);
		Subscription.FuncCellID = FuncCellID;

		MarkCellDirtyFor(FVersePredictsNode::Server(), FuncCellID);
		++Stats.NumFuncCellsRegistered;
	}

	// Brings every subscription's function cell in line with the object cells its Self and Context have now.
	void UpdateFuncCells()
	{
		for (auto& [SubscriptionID, Subscription] : PredictsFuncSubscriptions)
		{
			const TOptional<FPredictsCell::FFunc> FuncValue = MakeFuncValue(Subscription);
			if (Subscription.FuncCellID.IsValid())
			{
				const FPredictsCell::FFunc& CurrentValue = Node.Cells.FindChecked(Subscription.FuncCellID).Func;
				if (FuncValue && FuncValue->SelfID == CurrentValue.SelfID && FuncValue->Context == CurrentValue.Context)
				{
					continue;
				}

				TombstoneFuncCell(Subscription);
			}

			if (FuncValue)
			{
				AddFuncCell(Subscription, Node.AllocateID(EPredictsKind::Function), *FuncValue);
			}
		}
	}

	FVersePredictsID RegisterPredictsFunc(UObject* Context, FVerseFunction Function)
	{
		if (!Function.IsValid())
		{
			PREDICTS_LOG(Warning, FVersePredictsNode::Server(), "function !IsValid(); ignoring");
			return {};
		}
		if (!Function.CanBeCalledFromPredicts())
		{
			PREDICTS_LOG(Warning, FVersePredictsNode::Server(), "function isn't a <predicts> function; ignoring");
			return {};
		}

		UObject* Self = Function.GetUObject();
		UVerseClass* Class = Cast<UVerseClass>(Self->GetClass());
		ENSURE_OR_RETURN(Class, {});

		RegisterObject(Self);

#if WITH_VERSE_BPVM
		// bpvm call sites pass argument-coercion functions; replicate the user-written function's name
		const FName FuncName = Function.CoercedOriginalFunctionName();
#else
		const FName FuncName = Function.GetUFunctionName();
#endif
		FAnsiString FuncNameStr = StringCast<ANSICHAR>(*FuncName.ToString()).Get();
		FNodeState::FInternedString InternedName = Node.InternString(FuncNameStr);

		if (InternedName.bNewlyCreated)
		{
			MarkCellDirtyFor(FVersePredictsNode::Server(), InternedName.ID);
		}

		const FVersePredictsID SubscriptionID = Node.AllocateID(EPredictsKind::Function);
		FPredictsFuncSubscription& Subscription = PredictsFuncSubscriptions.Add(
			SubscriptionID, FPredictsFuncSubscription{Self, Context, Context != nullptr, InternedName.ID});

		PREDICTS_LOG_SCOPE(VeryVerbose, FVersePredictsNode::Server(), "ServerRegisterPredictsFunc %ls",
			*DebugStr(SubscriptionID));

		if (const TOptional<FPredictsCell::FFunc> FuncValue = MakeFuncValue(Subscription))
		{
			AddFuncCell(Subscription, SubscriptionID, *FuncValue);
		}
		else
		{
			// The subscription has no function cell yet, so the slot is released. SubscriptionID still names
			// this subscription alone: a slot's generation grows with every allocation.
			Node.Cells.Remove(SubscriptionID);
		}

		ScheduleReplicationToClients();
		return SubscriptionID;
	}

	void SetupReplicationContext(VersePredictsNet::FReplicationContext& RepContext)
	{
		RepContext.ServerFindObjectID = [this](UObject* Obj) -> FVersePredictsID
		{
			check(Obj);
			if (!IsValid(Obj))
			{
				return {};
			}

			FVersePredictsID SelfID;
			if (FVersePredictsID* MaybeSelfID = Node.IDFromObject.Find(Obj))
			{
				SelfID = *MaybeSelfID;
			}

			// The walk visits every UObject that a saved field references, so a UObject without an object cell
			// is one that RegisterObject refused in this pass.
			checkf(SelfID.IsValid() || ReachabilityCollector.RefusedObjects.Contains(Obj),
				TEXT("%s has no object cell and RegisterObject did not refuse it in this pass"), *DebugStr(Obj));

			PREDICTS_LOG(VeryVerbose, FVersePredictsNode::Server(), "ServerFindObjectID of %ls = %ls",
				*DebugStr(Obj), *DebugStr(SelfID));
			return SelfID;
		};

#if WITH_VERSE_VM
		RepContext.ServerFindVObjectStubID = [this](Verse::VObject* VObj) -> FVersePredictsID
		{
			FVersePredictsID SelfID;
			if (!GPredictsSendVObjectStubs)
			{
				return SelfID;
			}
			VObjectStubs.LockRW([&](FVObjectStubs& Stubs)
			{
				FVersePredictsID* MaybeSelfID = Stubs.ObjectIDFromVObjectStub.Find(VObj);
				checkf(MaybeSelfID, TEXT("VObject %s not registered by reachability walk"),
					*DebugStr(VObj));
				SelfID = *MaybeSelfID;
			});
			return SelfID;
		};
#endif

		RepContext.ServerGetObjectNetID = [this, &RepContext](FVersePredictsID ObjectCellID, UObject* Obj) -> FPredictsCell::FObjectHeader&
		{
			return GetObjectNetID(RepContext.ClientNode, ObjectCellID, Obj);
		};

		RepContext.DirtyCells = &DirtyCells;
		RepContext.DeadCells = &DeadCells;
		RepContext.Cells = &Node.Cells;
		RepContext.NetRelevancyState = &NetRelevancy;

		if (_CachedRep)
		{
			_CachedRep->ForEachReadyClient([&RepContext](FVersePredictsNode ClientNode)
			{
				RepContext.Clients.Add(ClientNode);
			});
		}

		if (bGCRan)
		{
			UnlinkAndGatherDeadObjects();
			bGCRan = false;
		}

		SyncIrisSources();

#if WITH_VERSE_VM
		VObjectStubs.LockRW([&](FVObjectStubs& Stubs)
		{
			DeadCells.Append(Stubs.DeadIDs);
			Stubs.DeadIDs.Reset();
		});
#endif

		ComputeReachability(RepContext.Clients);

		UpdateFuncCells();

		for (int32 KindIdx = 0; KindIdx < FVersePredictsID::NumKinds; ++KindIdx)
		{
			UE::Net::FNetBitArray& ServerBits =
				DirtyCells.DirtyBits[FVersePredictsNode::Server().Value][KindIdx];
			if (!ServerBits.IsAnyBitSet())
			{
				continue;
			}
			uint32 ServerNumBits = ServerBits.GetNumBits();
			RepContext.Clients.ForEach([&](FVersePredictsNode ClientNode)
			{
				UE::Net::FNetBitArray& ClientBits = DirtyCells.DirtyBits[ClientNode.Value][KindIdx];
				ClientBits.SetNumBits(ServerNumBits);
				ClientBits.Combine(ServerBits, UE::Net::FNetBitArrayBase::OrOp);
			});
			ServerBits.ClearAllBits();
		}

		for (auto& [CellID, VarMap] : DirtyCells.DirtyFields)
		{
			for (auto& [VarName, Nodes] : VarMap)
			{
				if (Nodes.Remove(FVersePredictsNode::Server()))
				{
					RepContext.Clients.ForEach([&](FVersePredictsNode ClientNode)
					{
						Nodes.Add(ClientNode);
					});
				}
			}
		}

		int32 HeaderKind = int32(EPredictsKind::ObjectHeader);
		int32 ObjectKind = int32(EPredictsKind::Object);
		uint32 NumObjectSlots = Node.Cells.NumBitsOfKind(EPredictsKind::Object);
		RepContext.Clients.ForEach([&](FVersePredictsNode ClientNode)
		{
			int32 ClientIdx = ClientNode.Value;

			for (int32 KindIdx = 0; KindIdx < FVersePredictsID::NumKinds; ++KindIdx)
			{
				RepContext.Sendable[ClientIdx][KindIdx] = &DirtyCells.DirtyBits[ClientIdx][KindIdx];
			}

			if (NumObjectSlots > 0)
			{
				DirtyCells.DirtyBits[ClientIdx][HeaderKind].SetNumBits(NumObjectSlots);
				DirtyCells.DirtyBits[ClientIdx][ObjectKind].SetNumBits(NumObjectSlots);
				ReachabilityCollector.ReachablePerClient[ClientIdx].SetNumBits(NumObjectSlots);
				SendableHeaders[ClientIdx].SetNumBits(NumObjectSlots);
				SendableObjects[ClientIdx].SetNumBits(NumObjectSlots);

				UE::Net::FNetBitArray& Reachable = ReachabilityCollector.ReachablePerClient[ClientIdx];
				SendableHeaders[ClientIdx].Set(
					DirtyCells.DirtyBits[ClientIdx][HeaderKind], UE::Net::FNetBitArrayBase::AndOp, Reachable);
				SendableObjects[ClientIdx].Set(
					DirtyCells.DirtyBits[ClientIdx][ObjectKind], UE::Net::FNetBitArrayBase::AndOp, Reachable);
			}

			RepContext.Sendable[ClientIdx][HeaderKind] = &SendableHeaders[ClientIdx];
			RepContext.Sendable[ClientIdx][ObjectKind] = &SendableObjects[ClientIdx];
		});
	}

	void PostReplication()
	{
		PREDICTS_LOG_SCOPE(Verbose, FVersePredictsNode::Server(), "PostReplicationHook");

		DeadCells.Empty();

		for (auto It = DirtyCells.DirtyFields.CreateIterator(); It; ++It)
		{
			auto& [CellID, Vars] = *It;
			for (auto VarIt = Vars.CreateIterator(); VarIt; ++VarIt)
			{
				auto& [VarName, Nodes] = *VarIt;
				if (Nodes.IsEmpty())
				{
					VarIt.RemoveCurrent();
				}
			}
			if (Vars.IsEmpty())
			{
				It.RemoveCurrent();
			}
		}

		/** A root leaves the walk once no client is still owed one of its fields, until its next mark. */
		for (auto It = NativeFieldRoots.CreateIterator(); It; ++It)
		{
			if (!DirtyCells.DirtyFields.Contains(*It))
			{
				It.RemoveCurrent();
			}
		}

		NetRelevancy.ResetChanges();
	}
};

void FPredictsReachabilityCollector::ComputeReachability()
{
	for (const auto& [Object, Clients] : Roots)
	{
		if (Clients.IsEmpty())
		{
			continue;
		}

		PREDICTS_LOG(VeryVerbose, FVersePredictsNode::Server(), "root %ls", *DebugStr(Object));
		Worklist.Push({Object, Clients});
	}

	while (!Worklist.IsEmpty())
	{
		FWorkItem Item = Worklist.Pop();
		Visit(Item.Object, Item.Clients);
	}

	PREDICTS_LOG(Verbose, FVersePredictsNode::Server(),
		"%d reachable", ReachablePerObject.Num());
}

void FPredictsReachabilityCollector::Visit(UObject* Object, FNodeSet IncomingClients)
{
	if (UClass* Class = Cast<UClass>(Object))
	{
		Server.RegisterClass(Class, /* bMarkDirty = */ true);
		return;
	}

	if (RefusedObjects.Contains(Object))
	{
		return;
	}

	const FVersePredictsID CellID = Server.RegisterObjectForWalk(Object);
	if (!CellID.IsValid())
	{
		RefusedObjects.Add(Object);
		return;
	}

	FNodeSet RelevantClients = Server.GetRelevantClients(CellID, IncomingClients);
	IncomingClients.Intersect(RelevantClients);

	FNodeSet& AlreadyReachable = ReachablePerObject.FindOrAdd(CellID);

	FNodeSet NewClients = IncomingClients;
	NewClients.Remove(AlreadyReachable);
	if (NewClients.IsEmpty())
	{
		return;
	}

	AlreadyReachable.Add(NewClients);

	uint32 Slot = CellID.Seq();
	NewClients.ForEach([&](FVersePredictsNode ClientNode)
	{
		VersePredictsNet::EnsureNumBits(ReachablePerClient[ClientNode.Value], Slot);
		ReachablePerClient[ClientNode.Value].SetBit(Slot);
	});

	PREDICTS_LOG_SCOPE(VeryVerbose, FVersePredictsNode::Server(), "visit %ls %ls (%ls)",
		*DebugStr(CellID), *DebugStr(Object), *Object->GetClass()->GetName());

	CurrentClients = AlreadyReachable;
	for (const UVerseClass* VerseClass = Cast<UVerseClass>(Object->GetClass());
		 VerseClass != nullptr;
		 VerseClass = Cast<UVerseClass>(VerseClass->GetSuperClass()))
	{
		for (const auto& [VarName, VarInfo] : VerseClass->PredictsVars)
		{
			if (FProperty* Prop = VerseClass->FindPropertyByName(VarInfo.PropertyName))
			{
				HandleField(Prop, Prop->ContainerPtrToValuePtr<void>(Object));
			}
		}
	}
}

void FPredictsReachabilityCollector::HandleField(FProperty* Prop, void* ValuePtr)
{
	if (FObjectProperty* ObjProp = CastField<FObjectProperty>(Prop))
	{
		if (UObject* Obj = ObjProp->GetObjectPropertyValue(ValuePtr))
		{
			Worklist.Push({Obj, CurrentClients});
		}
	}
	else if (FOptionalProperty* OptProp = CastField<FOptionalProperty>(Prop))
	{
		if (OptProp->IsSet(ValuePtr))
		{
			const void* InnerPtr = OptProp->GetValuePointerForRead(ValuePtr);
			HandleField(OptProp->GetValueProperty(), const_cast<void*>(InnerPtr));
		}
	}
	else if (FArrayProperty* ArrayProp = CastField<FArrayProperty>(Prop))
	{
		FScriptArrayHelper ArrayHelper{ArrayProp, ValuePtr};
		for (int32 Index = 0; Index < ArrayHelper.Num(); ++Index)
		{
			HandleField(ArrayProp->Inner, ArrayHelper.GetRawPtr(Index));
		}
	}
	else if (FMapProperty* MapProp = CastField<FMapProperty>(Prop))
	{
		FScriptMapHelper MapHelper{MapProp, ValuePtr};
		for (FScriptMapHelper::FIterator It = MapHelper.CreateIterator(); It; ++It)
		{
			HandleField(MapProp->KeyProp, MapHelper.GetKeyPtr(It.GetInternalIndex()));
			HandleField(MapProp->ValueProp, MapHelper.GetValuePtr(It.GetInternalIndex()));
		}
	}
	else if (FStructProperty* StructProp = CastField<FStructProperty>(Prop))
	{
		UVerseStruct* VerseStruct = CastChecked<UVerseStruct>(StructProp->Struct);
		for (const auto& [VarName, PropertyName] : VerseStruct->PredictsVars)
		{
			if (FProperty* FieldProp = VerseStruct->FindPropertyByName(PropertyName))
			{
				HandleField(FieldProp, FieldProp->ContainerPtrToValuePtr<void>(ValuePtr));
			}
		}
	}
#if WITH_VERSE_VM
	else if (CastField<FVRestValueProperty>(Prop))
	{
		Verse::VValue ActualValue = AutoRTFM::Open([ValuePtr] {
			Verse::FRunningContext Context = Verse::FRunningContextPromise{};
			Verse::VRestValue* RestValue = static_cast<Verse::VRestValue*>(ValuePtr);
			Verse::VValue ActualValue = RestValue->Get(Context);
			if (Verse::VRef* AsRef = ActualValue.DynamicCast<Verse::VRef>())
			{
				ActualValue = AsRef->Get(Context);
			}
			if (Verse::VClass* Class = ActualValue.DynamicCast<Verse::VClass>())
			{
				ActualValue = Verse::VValue{Class->GetUETypeChecked<UClass>()};
			}
			return ActualValue;
		});
		if (UObject* Obj = ActualValue.ExtractUObject())
		{
			Worklist.Push({Obj, CurrentClients});
		}
		else if (Verse::VObject* VObj = ActualValue.DynamicCast<Verse::VObject>(); VObj && GPredictsSendVObjectStubs)
		{
			Server.RegisterVObjectStub(VObj);
		}
	}
#endif
}

#if WITH_VERSE_VM
struct AUTORTFM_DISABLE FGlobalHeapCensus : Verse::FGlobalHeapCensusRoot
{
	TMutexedValue<FVObjectStubs> VObjectStubs;

	void ConductCensus() override
	{
		PREDICTS_LOG_SCOPE(Verbose, FVersePredictsNode::Server(), "vvm gc: run census");

		int32 NumNewlyDead = 0;
		VObjectStubs.LockRW([&](FVObjectStubs& Stubs)
		{
			for (auto It = Stubs.ObjectIDFromVObjectStub.CreateIterator(); It; ++It)
			{
				auto& [VObj, SelfID] = *It;
				if (!Verse::FHeap::IsMarked(VObj))
				{
					PREDICTS_LOG(VeryVerbose, FVersePredictsNode::Server(),
								 "found dead VObjectStub %ls = %p", *DebugStr(SelfID), *DebugStr(VObj));
					Stubs.DeadIDs.Add(SelfID);
					It.RemoveCurrent();
					++NumNewlyDead;
				}
			}
		});

		PREDICTS_LOG(VeryVerbose, FVersePredictsNode::Server(), "found %d dead `VObjectStub`(s)", NumNewlyDead);

		// The dead VObject stub IDs wait for the next replication pass; this thread must not schedule one.
	}
};
static Verse::TLazyInitialized<FGlobalHeapCensus> GHeapCensus;

static TMutexedValue<FVObjectStubs>& GlobalVObjectStubs()
{
	TMutexedValue<FVObjectStubs>* Stubs = nullptr;
	UE_AUTORTFM_OPEN {
		Stubs = &GHeapCensus->VObjectStubs;
	};
	return *Stubs;
}
#endif

IVersePredictsModule::FServerState::FServerState(IVersePredictsModule& Module)
	: Node{FVersePredictsNode::Server(), Module}
#if WITH_VERSE_VM
	, VObjectStubs{GlobalVObjectStubs()}
#endif
{
}

void IVersePredictsModule::FServerState::ComputeReachability(const FNodeSet& AllClients)
{
	/*
		nb: objects/fields that become dirty while predicts-unreachable will stay dirty, and will
		  then be replicated as usual if they become reachable again.

		TODO: we need a more efficient representation of "is dirty?" for the newvm to optimize
			  cases where there's a relatively small overlap between predicts-reachable data vs
			  dirty data
	 */

	PREDICTS_LOG_SCOPE(Verbose, Node.NodeID, "%s", __FUNCTION__);

#if WITH_ENGINE
	static constexpr bool bUseReachability = true;
#else
	const bool bUseReachability = TestEnv::bUseReachabilityBasedReplication;
#endif

	ReachabilityCollector.Reset(AllClients);

	if (bUseReachability)
	{
		for (const auto& [SubscriptionID, Subscription] : PredictsFuncSubscriptions)
		{
			if (UObject* Self = Subscription.Self.Get())
			{
				ReachabilityCollector.AddRoot(Self, AllClients);
			}

			UObject* Context = Subscription.Context.Get();
			if (!Context)
			{
				continue;
			}
			ReachabilityCollector.AddRoot(Context, AllClients);

			if (const TWeakObjSet<UObject>* Roots = EventTriggerRoots.Find(Context))
			{
				for (const TWeakObjectPtr<UObject>& WeakRoot : *Roots)
				{
					if (UObject* Root = WeakRoot.Get())
					{
						ReachabilityCollector.AddRoot(Root, AllClients);
					}
				}
			}
		}
		/**
		 * Objects native code marked a registered field on: roots too, since no <predicts> var leads the walk to them.
		 * Relevancy still gates them in Visit.
		 * A cell gone since is dropped.
		 */
		for (auto It = NativeFieldRoots.CreateIterator(); It; ++It)
		{
			if (UObject* Obj = Node.FindObjectWithID(*It))
			{
				ReachabilityCollector.AddRoot(Obj, AllClients);
			}
			else
			{
				It.RemoveCurrent();
			}
		}
		/** Extra roots reach only the clients they are relevant to, like the others. Dead objects are dropped here. */
		for (auto It = ExtraRoots.CreateIterator(); It; ++It)
		{
			if (UObject* Obj = It->Get())
			{
				ReachabilityCollector.AddRoot(Obj, AllClients);
			}
			else
			{
				It.RemoveCurrent();
			}
		}
	}
	else
	{
		auto&& AddRootCell = [&](FVersePredictsID ObjectCellID)
		{
			if (UObject* Obj = Node.FindObjectWithID(ObjectCellID))
			{
				ReachabilityCollector.AddRoot(Obj, AllClients);
			}
		};

		auto AddDirtyRoots = [&](FVersePredictsNode ForNode)
		{
			// Walk both Header and Object dirty bits so that both newly registered
			// objects (Header dirty) and field-updated objects (Object dirty) are roots.
			DirtyCells.DirtyBits[ForNode.Value][int32(EPredictsKind::ObjectHeader)].ForAllSetBits(
				[&](uint32 Slot)
			{
				FVersePredictsID HeaderID = Node.Cells.IDAt(EPredictsKind::ObjectHeader, Slot);
				AddRootCell(ObjectCellIDFrom(HeaderID));
			});
			DirtyCells.DirtyBits[ForNode.Value][int32(EPredictsKind::Object)].ForAllSetBits(
				[&](uint32 Slot)
			{
				AddRootCell(Node.Cells.IDAt(EPredictsKind::Object, Slot));
			});
		};
		AddDirtyRoots(FVersePredictsNode::Server());
		AllClients.ForEach(AddDirtyRoots);
	}

	ReachabilityCollector.ComputeReachability();
}

static bool HasGarbageOuter(const UObject* Obj)
{
	for (const UObject* Outer = Obj->GetOuter(); Outer; Outer = Outer->GetOuter())
	{
		if (Outer->HasAnyFlags(RF_MirroredGarbage))
		{
			return true;
		}
	}
	return false;
}

static bool IsInMountPoints(const UObject* Obj, const TSet<FName>& MountPoints)
{
	const FName MountPoint(FPathViews::GetMountPointNameFromPath(FNameBuilder(Obj->GetPackage()->GetFName()).ToView()), FNAME_Find);
	return MountPoints.Contains(MountPoint);
}

static UClass* FindLoadedClass(const FSoftObjectPath& ClassObjectPath)
{
	constexpr EObjectFlags PendingLoadFlags{RF_NeedLoad | RF_NeedPostLoad | RF_NeedPostLoadSubobjects | RF_WillBeLoaded};

	UObject* ResolvedObject = FindObject<UObject>(nullptr, *ClassObjectPath.ToString());
	if (UObjectRedirector* Redirector = Cast<UObjectRedirector>(ResolvedObject))
	{
		if (!Redirector->HasAnyFlags(PendingLoadFlags) && !Redirector->HasAnyInternalFlags(EInternalObjectFlags_AsyncLoading))
		{
			ResolvedObject = Redirector->DestinationObject;
		}
	}

	UClass* Class = Cast<UClass>(ResolvedObject);
	if (Class && !Class->HasAnyFlags(PendingLoadFlags) && !Class->HasAnyInternalFlags(EInternalObjectFlags_AsyncLoading))
	{
		return Class;
	}
	return nullptr;
}

struct FClassLoadState
{
	TMap<FName, TSet<FSoftObjectPath>> PendingPackageClassPaths;
	// The completed async request does not keep its classes alive.
	TSet<TObjectPtr<UClass>> PinnedClasses;
};

static FLoadPackageAsyncDelegate MakeClassPackageLoadDelegate(const TSharedRef<FClassLoadState>& ClassLoadState, FName PackageName)
{
	return FLoadPackageAsyncDelegate::CreateLambda(
		[ClassLoadState, PackageName](const FName&, UPackage*, EAsyncLoadingResult::Type Result)
		{
			check(IsInGameThread());

			TSet<FSoftObjectPath> ClassPaths;
			ClassLoadState->PendingPackageClassPaths.RemoveAndCopyValue(PackageName, ClassPaths);
			if (Result != EAsyncLoadingResult::Succeeded)
			{
				return;
			}

			for (const FSoftObjectPath& ClassPath : ClassPaths)
			{
				if (UClass* Class = FindLoadedClass(ClassPath))
				{
					ClassLoadState->PinnedClasses.Add(Class);
				}
			}
		});
}

#if WITH_ENGINE && WITH_EDITOR && WITH_AUTOMATION_WORKER
/** Test-only: the class paths whose client loads stall, and the package loads held for them. */
namespace ClassLoadStall
{
	static TSet<FSoftObjectPath> StalledClassPaths;
	static TArray<TPair<TWeakPtr<FClassLoadState>, FName>> HeldPackageLoads;
}
#endif

static UObject* ClientNewObjectShell(FVersePredictsNode Node, UClass* Class, UObject* Outer)
{
	check(Class);

	UObject* Obj = StaticAllocateObject(Class, Outer, NAME_None, RF_NoFlags);

	// Do not initialize object properties.
	EObjectInitializerOptions Options = EObjectInitializerOptions::None;

	// Do not instance subobjects (though there should be none) or run class body blocks.
	FObjectInstancingGraph InstanceGraph(Obj, EObjectInstancingGraphOptions::DisableInstancing);

	(*Class->ClassConstructor)(FObjectInitializer(Obj, nullptr, Options, &InstanceGraph));

	PREDICTS_LOG(VeryVerbose, Node, "new shell: %ls", *DebugStr(Obj));

	return Obj;
}

/** What a vkedit client logs and shows on its screen when execution failures trip its breaker. */
static const TCHAR* const GWarnOnlyTripMessage = TEXT("<predicts> code on this client repeatedly exceeded the time, loop, or recursion limit and was stopped. Client-side <predicts> execution remains enabled in this edit session. On a published island, when a client reaches this threshold, <predicts> execution is turned off for that client for the rest of the game session, and its player actions wait for the server before taking effect.");

struct FClientCircuitBreaker
{
	bool IsTripped() const { return bTripped; }
	void Reset() { *this = {}; }
	double GetExecutionTimeThisFrame() const { return ExecutionTimeThisFrame; }
	/** The bucket leaked to this moment. */
	double GetLevel() const
	{
		const double Elapsed = FPlatformTime::Seconds() - LastUpdateTime;
		return (LastUpdateTime > 0.0 && Elapsed > 0.0) ? FMath::Max(0.0, Level - Elapsed * Verse::CVarPredictsCircuitBreakerLeakRate.GetValueOnAnyThread()) : Level;
	}

	/** The breaker as it stands now, the bucket leaked to this moment; reads only. */
	void GetState(verse::FClientCircuitBreakerState& Out) const
	{
		Out.BudgetSeconds = static_cast<double>(Verse::CVarPredictsClientPerTickBudgetSeconds.GetValueOnAnyThread());
		Out.SpentSeconds = ExecutionTimeThisFrame;
		Out.RemainingSeconds = FMath::Max(RemainingExecutionTime(), 0.0);
		Out.Capacity = Verse::CVarPredictsCircuitBreakerCapacity.GetValueOnAnyThread();
		Out.LeakRate = Verse::CVarPredictsCircuitBreakerLeakRate.GetValueOnAnyThread();
		Out.Level = GetLevel();
		Out.bAbortedThisFrame = bAbortedThisFrame;
		Out.bTripped = bTripped;
	}

	void ResetExecutionBudget()
	{
		ExecutionTimeThisFrame = 0.0;
		bAbortedThisFrame = false;
	}

	double RemainingExecutionTime() const
	{
		if (bTripped)
		{
			return 0.0;
		}

		return static_cast<double>(Verse::CVarPredictsClientPerTickBudgetSeconds.GetValueOnAnyThread()) - ExecutionTimeThisFrame;
	}

	void EndExecution(double ElapsedExecutionSeconds)
	{
		ExecutionTimeThisFrame += ElapsedExecutionSeconds;
	}

	bool Trip()
	{
		if (bTripped)
		{
			return false;
		}

		bAbortedThisFrame = true;
		bTripped = true;
		return true;
	}

	bool RecordAbort()
	{
		if (bTripped)
		{
			return false;
		}

		bAbortedThisFrame = true;
		return AddToBucket(1.0);
	}

private:
	bool AddToBucket(double Charge)
	{
		if (bTripped)
		{
			return false;
		}

		const double Capacity = Verse::CVarPredictsCircuitBreakerCapacity.GetValueOnAnyThread();
		const double LeakRate = Verse::CVarPredictsCircuitBreakerLeakRate.GetValueOnAnyThread();
		const double Now = FPlatformTime::Seconds();
		const double Elapsed = Now - LastUpdateTime;
		if (Elapsed > 0.0)
		{
			Level = FMath::Max(0.0, Level - Elapsed * LeakRate);
		}
		LastUpdateTime = Now;
		Level += Charge;

		if (Level < Capacity)
		{
			return false;
		}

		bTripped = true;
		return true;
	}

	double Level{0.0};
	double LastUpdateTime{0.0};
	bool bTripped{false};
	double ExecutionTimeThisFrame{0.0};
	bool bAbortedThisFrame{false};
};

#if WITH_VERSE_BPVM
namespace UE::VersePredicts::Private
{
	static bool IsEmptyTupleType(const UE::Verse::FRuntimeType& Type)
	{
		// Tuple types are interned, so kind and element count identify the empty tuple.
		return Type.Kind == UE::Verse::FRuntimeType::EKind::Tuple
			&& static_cast<const UE::Verse::FRuntimeTypeTuple&>(Type).NumElements() == 0;
	}

	static bool IsEmptyTupleStructProperty(const FProperty* Prop)
	{
		const FStructProperty* StructProp = CastField<FStructProperty>(Prop);
		const UVerseStruct* VerseStruct = StructProp ? Cast<UVerseStruct>(StructProp->Struct) : nullptr;
		if (!VerseStruct || !VerseStruct->IsTuple())
		{
			return false;
		}
		const FField* FirstField = VerseStruct->ChildProperties;
		return !FirstField
			|| (FirstField->GetFName() == UVerseClass::StructPaddingDummyName && FirstField->Next == nullptr);
	}
}
#endif

struct FPredictsCall
{
	struct FResolvedCall
	{
		UFunction* Function{nullptr};
		FProperty* ArgProperty{nullptr};
		bool bArgIsDynamic{false};
		bool bArgIsEmptyTupleStruct{false};
	};

	FVersePredictsID FuncID;
	FVersePredictsID SelfID;
	TWeakObjectPtr<UObject> Self;
	FResolvedCall Resolved;
};

struct IVersePredictsModule::FClientState final : public FGCObject
{
	explicit FClientState(FVersePredictsNode NodeID, IVersePredictsModule& Module)
		: Node{NodeID, Module}
	{
		_OnScriptExceptionHandle = FBlueprintCoreDelegates::OnScriptException.AddRaw(
			this, &FClientState::OnScriptException);
	}

	FClientState(const FClientState&) = delete;
	FClientState(FClientState&&) = delete;
	FClientState& operator=(const FClientState&) = delete;
	FClientState& operator=(FClientState&&) = delete;

	~FClientState()
	{
		FBlueprintCoreDelegates::OnScriptException.Remove(_OnScriptExceptionHandle);

		DropPendingUpdate();

		if (_CachedVerseScope)
		{
			_CachedVerseScope->Terminate();
		}

		if (AVersePredictsClientConnection* Conn = Connection.Get())
		{
			Conn->MarkStale();
		}

		for (auto It = Node.Module._NodeFromObject.CreateIterator(); It; ++It)
		{
			if (It->Value == Node.NodeID)
			{
				It.RemoveCurrent();
			}
		}
	}

	FNodeState Node;

	TSharedPtr<verse::FContentScope> _CachedVerseScope;

	VersePredictsNet::FClientObjectRelevancy ObjectRelevancy;
	/** Unbinding a valid object must not make it indistinguishable from an object this client never bound. */
	TSet<TWeakObjectPtr<const UObject>> ReleasedObjects;
	VersePredictsNet::FPendingClientUpdate PendingUpdate;
	TSharedRef<FClassLoadState> ClassLoadState{MakeShared<FClassLoadState>()};
	/** The function cells of each context, in arrival order. Invoking a context calls them in this order. */
	TMap<FVersePredictsID, TArray<FPredictsCall>> CallsByContext;
	/** UClass::FunctionMapGeneration when ForgetCallsIfFunctionMapsChanged last cleared CallsByContext. */
	uint32 CallsFunctionMapGeneration{0};

	TWeakObjectPtr<UObject> WorldContext;
	TWeakObjectPtr<AVersePredictsClientConnection> Connection;

	FClientCircuitBreaker CircuitBreaker;
	FVersePredictsClientStats Stats;
	uint64 BytesReceivedAtFrameStart = 0;
	uint64 InvokesAtFrameStart = 0;
	uint64 TripsAtFrameStart = 0;
	/**
	 * This frame's breaker values that a breaker reset during the frame would otherwise lose: an execution-limit abort,
	 * the execution time spent before the reset, and the fullest the bucket was when it was reset.
	 */
	bool bBreakerAbortThisFrame = false;
	double ExecutionSecondsBeforeResetThisFrame = 0.0;
	double PeakLevelBeforeResetThisFrame = 0.0;

	/** Records an abort that counts toward the breaker; returns true when it trips the breaker. */
	bool RecordBreakerAbort()
	{
		bBreakerAbortThisFrame = true;
		return CircuitBreaker.RecordAbort();
	}

	/** Resets the breaker, keeping what it recorded this frame for the frame's stats. */
	void ResetCircuitBreaker()
	{
		ExecutionSecondsBeforeResetThisFrame += CircuitBreaker.GetExecutionTimeThisFrame();
		PeakLevelBeforeResetThisFrame = FMath::Max(PeakLevelBeforeResetThisFrame, CircuitBreaker.GetLevel());
		CircuitBreaker.Reset();
	}

	/** Starts the per-frame counts from the counters as they are now. */
	void RebaseFrameStats()
	{
		BytesReceivedAtFrameStart = Stats.BytesReceived;
		InvokesAtFrameStart = Stats.NumInvokes;
		TripsAtFrameStart = Stats.NumCircuitBreakerTrips;
	}

	/** Adds this client's values since the last frame start to Out, then starts the next frame. */
	void TakeFrameStats(FClientFrameStats& Out)
	{
		const double ExecutionSeconds = ExecutionSecondsBeforeResetThisFrame + CircuitBreaker.GetExecutionTimeThisFrame();
		const bool bOverBudget = bBreakerAbortThisFrame || ExecutionSeconds > static_cast<double>(Verse::CVarPredictsClientPerTickBudgetSeconds.GetValueOnAnyThread());
		Out.ExecutionMs += ExecutionSeconds * 1000.0;
		Out.BytesReceived += Stats.BytesReceived - BytesReceivedAtFrameStart;
		Out.Invokes += Stats.NumInvokes - InvokesAtFrameStart;
		Out.OverBudgetClients += bOverBudget ? 1 : 0;
		Out.Trips += Stats.NumCircuitBreakerTrips - TripsAtFrameStart;
		Out.BreakerLevel = FMath::Max3(Out.BreakerLevel, PeakLevelBeforeResetThisFrame, CircuitBreaker.GetLevel());
		bBreakerAbortThisFrame = false;
		ExecutionSecondsBeforeResetThisFrame = 0.0;
		PeakLevelBeforeResetThisFrame = 0.0;
		RebaseFrameStats();
	}
	FDelegateHandle _OnScriptExceptionHandle;

	/**
	 * Set once the connection stops reading the server's data, after a desync or once the server cut the client off; the breaker then stays tripped.
	 * Only a server re-arm or a replacement connection resumes it, with a new client state and a full resync.
	 */
	bool bLostServerDataStream{false};
	/** A trip went to the server, which answers a reset of it: with a re-arm if it cut the client off, or with Client_ResetCircuitBreaker. */
	bool bTripReportedToServer{false};

	bool IsCircuitBreakerTrippedOrAwaitingResync() const
	{
		const AVersePredictsClientConnection* Conn = Connection.Get();
		return CircuitBreaker.IsTripped() || (Conn && Conn->IsAwaitingRearmResync());
	}

	/** A reset the client makes on its own: not cut off, or the server didn't act on its trip. A lost data stream stays lost. */
	void ResetOwnCircuitBreaker()
	{
		bTripReportedToServer = false;
		if (bLostServerDataStream)
		{
			return;
		}
		[[maybe_unused]] const bool bWasTripped = CircuitBreaker.IsTripped();
		ResetCircuitBreaker();
#if WITH_ENGINE
		if (const UObject* Context = WorldContext.Get(); Context && bWasTripped)
		{
			verse::FPredictsContextDelegates::OnClientCircuitBreakerChanged.Broadcast(Context->GetWorld());
		}
#endif
	}

	bool IsVkEdit() const
	{
#if WITH_ENGINE
		const UObject* Context = WorldContext.Get();
		const TFunction<bool(UWorld*)>& IsVkEditHook = Node.Module._IsVkEditHook;
		return Context && IsVkEditHook && IsVkEditHook(Context->GetWorld());
#else
		return false;
#endif
	}

#if WITH_ENGINE
	void ShowWarnOnlyTripOnScreen() const
	{
		const UObject* Context = WorldContext.Get();
		UWorld* World = Context ? Context->GetWorld() : nullptr;
		if (!World)
		{
			return;
		}
		// The trip can come from a script exception while the call unwinds; the screen message must not run script inside it.
		World->GetTimerManager().SetTimerForNextTick(FTimerDelegate::CreateWeakLambda(World, [World]()
		{
			if (GVersePredictsModule && GVersePredictsModule->_ShowClientScreenMessageHook)
			{
				GVersePredictsModule->_ShowClientScreenMessageHook(World, GWarnOnlyTripMessage);
			}
		}));
	}
#endif

	void CountCircuitBreakerTrip(EClientCircuitBreakerTripReason Reason)
	{
		switch (Reason)
		{
		case EClientCircuitBreakerTripReason::ExecutionFailures:
			++Stats.NumExecutionFailureTrips;
			break;
		case EClientCircuitBreakerTripReason::DataStreamDesync:
			++Stats.NumDataStreamDesyncTrips;
			break;
		case EClientCircuitBreakerTripReason::ConnectionOverload:
			++Stats.NumConnectionOverloadTrips;
			break;
		case EClientCircuitBreakerTripReason::InitialSyncOverflow:
			++Stats.NumInitialSyncOverflowTrips;
			break;
		case EClientCircuitBreakerTripReason::SplitScreen:
			++Stats.NumSplitScreenCutOffs;
			return;
		}
		++Stats.NumCircuitBreakerTrips;
	}

	enum class ETripSource : uint8
	{
		Client,
		Server,
	};

	void ReportCircuitBreakerTrip(const FFrame* Frame, EClientCircuitBreakerTripReason Reason, ETripSource Source)
	{
		if (Source == ETripSource::Client)
		{
			CountCircuitBreakerTrip(Reason);
		}
		const bool bReportToServer = Source == ETripSource::Client && !IsServerTripReason(Reason);

		bool bWarnOnly = false;
		switch (Reason)
		{
		case EClientCircuitBreakerTripReason::ExecutionFailures:
			// Iterating on island code in vkedit doesn't turn client <predicts> off.
#if WITH_ENGINE
			bWarnOnly = Source == ETripSource::Client && IsVkEdit();
#else
			bWarnOnly = Source == ETripSource::Client && TestEnv::bCircuitBreakerWarnOnly;
#endif
			break;
		case EClientCircuitBreakerTripReason::DataStreamDesync:
			// The stream can't be resumed, so client <predicts> goes off in vkedit too.
			break;
		case EClientCircuitBreakerTripReason::ConnectionOverload:
		case EClientCircuitBreakerTripReason::InitialSyncOverflow:
		case EClientCircuitBreakerTripReason::SplitScreen:
			break;
		}

		if (bWarnOnly)
		{
			PREDICTS_LOG(Warning, Node.NodeID, "%ls", GWarnOnlyTripMessage);
#if WITH_ENGINE
			ShowWarnOnlyTripOnScreen();
#endif
			ResetCircuitBreaker();
			return;
		}

		if (_CachedVerseScope)
		{
#if WITH_ENGINE
			Verse::Stm::StmRollbackAll();
#endif
			_CachedVerseScope->Terminate();
		}

#if WITH_ENGINE
		if (const UObject* Context = WorldContext.Get())
		{
			verse::FPredictsContextDelegates::OnClientCircuitBreakerChanged.Broadcast(Context->GetWorld());
		}

		// The server decides whether to cut the client off; the client stops applying its data once told so.
		AVersePredictsClientConnection* Conn = Connection.Get();
		if (Conn && bReportToServer)
		{
			Conn->Server_OnCircuitBreakerTripped(static_cast<uint8>(Reason));
			bTripReportedToServer = true;
		}
#endif

		if (bReportToServer)
		{
			SendErrorReport(Frame, Reason);
		}
	}


	void SendErrorReport(const FFrame* Frame, EClientCircuitBreakerTripReason Reason)
	{
		if (AVersePredictsClientConnection* Conn = Connection.Get())
		{
			VersePredictsNet::FClientErrorReport Report;
			switch (Reason)
			{
			case EClientCircuitBreakerTripReason::ExecutionFailures:
				// TODO: carry the real diagnostic
				Report.Diagnostic = Verse::ERuntimeDiagnostic::ErrRuntime_InfiniteLoop;
				Report.Message = "Client <predicts> call repeatedly timed out";
				break;
			case EClientCircuitBreakerTripReason::DataStreamDesync:
				Report.Diagnostic = Verse::ERuntimeDiagnostic::ErrRuntime_Internal;
				Report.Message = "Client lost part of the server's <predicts> data stream and stopped applying it";
				break;
			case EClientCircuitBreakerTripReason::ConnectionOverload:
			case EClientCircuitBreakerTripReason::InitialSyncOverflow:
				Report.Diagnostic = Verse::ERuntimeDiagnostic::ErrRuntime_Internal;
				Report.Message = "Client connection can't carry the server's <predicts> data streams";
				break;
			case EClientCircuitBreakerTripReason::SplitScreen:
				Report.Diagnostic = Verse::ERuntimeDiagnostic::ErrRuntime_Internal;
				Report.Message = "Client connection carries splitscreen players, who run without <predicts>";
				break;
			}
#if WITH_VERSE_BPVM
			if (Frame)
			{
				constexpr Verse::ECallstackOptions Options = Verse::ECallstackOptions::TruncateStack
					| Verse::ECallstackOptions::UseRelativeSourcePaths;
				TStringBuilder<256> Callstack;
				Verse::FormatCallstack(Callstack, Options, {}, Frame);
				Report.Callstack = FUtf8String{Callstack};
			}
#endif
			Conn->Client_SendRuntimeErrorReport(::MoveTemp(Report));
		}
	}

	void OnScriptException(
		const UObject* Object, const FFrame& Frame, const FBlueprintExceptionInfo& ExceptionInfo)
	{
		// InfiniteLoop is a timed-out call; AbortExecution is the unwind of a Verse runtime error.
		if (ExceptionInfo.GetType() != EBlueprintExceptionType::InfiniteLoop
			&& ExceptionInfo.GetType() != EBlueprintExceptionType::AbortExecution
			&& ExceptionInfo.GetType() != EBlueprintExceptionType::AccessViolation)
		{
			return;
		}
		if (verse::GetTLSPredictsClientContextNodeID() != Node.NodeID)
		{
			return;
		}
#if !WITH_ENGINE
		TestEnv::bClientAborted = true;
#endif
		++Stats.NumAborts;
		// A runtime error or access violation aborts only the call that raised it; only execution-limit aborts count toward the breaker.
		if (ExceptionInfo.GetType() == EBlueprintExceptionType::InfiniteLoop && RecordBreakerAbort())
		{
			ReportCircuitBreakerTrip(&Frame, EClientCircuitBreakerTripReason::ExecutionFailures, ETripSource::Client);
		}
	}

	bool OnExecutionStall()
	{
#if !WITH_ENGINE
		TestEnv::bClientAborted = true;
#endif
		++Stats.NumAborts;
		if (RecordBreakerAbort())
		{
			ReportCircuitBreakerTrip(nullptr, EClientCircuitBreakerTripReason::ExecutionFailures, ETripSource::Client);
		}
		return !CircuitBreaker.IsTripped();
	}

	void DispatchFuncRegistrations(const TArray<TPair<FVersePredictsID, FPredictsCell::FFunc>>& FuncCells)
	{
		TMap<FVersePredictsID, IVersePredictsModule::FFuncRegListenerDelegate>* Listeners = Node.Module._FuncRegListeners.Find(Node.NodeID.Value);
		if (!Listeners || Listeners->IsEmpty())
		{
			return;
		}
		for (const auto& [FuncID, FuncVal] : FuncCells)
		{
			IVersePredictsModule::FFuncRegListenerDelegate* Delegate = Listeners->Find(FuncVal.Context);
			if (!Delegate)
			{
				continue;
			}
			FPredictsCell* SelfCell = Node.Cells.Find(FuncVal.SelfID);
			UObject* SelfObj = SelfCell ? SelfCell->Object.Obj.Get() : nullptr;
			if (!SelfObj)
			{
				continue;
			}
			Delegate->Broadcast(FPredictsFuncRegistration{FuncID, SelfObj});
		}
	}

	TSharedPtr<verse::FContentScope>& VerseScope()
	{
		if (!CachedVerseScopeIsValid())
		{
			_CachedVerseScope = verse::MakeContentScope(WorldContext.Get());
		}

		return _CachedVerseScope;
	}
	bool CachedVerseScopeIsValid()
	{
		return _CachedVerseScope
			&& _CachedVerseScope->ShouldExecuteCodeWithThisScope()
			&& _CachedVerseScope->GetWorldContext()
			&& _CachedVerseScope->GetWorldContext() == WorldContext.Get();
	}

	void BindObject(FVersePredictsID ObjectCellID, UObject* Obj, const FVersePredictsManagedObjectHandler* ManagedHandler = nullptr)
	{
		check(IsValid(Obj));

		Node.AssociateObjectWithID(Obj, ObjectCellID, ManagedHandler);
		ReleasedObjects.Remove(TWeakObjectPtr<const UObject>{Obj});
	}

	/** Keep the header for a later rebind or tombstone. */
	void UnbindObject(FVersePredictsID ObjectCellID)
	{
		if (const FPredictsCell* Cell = Node.Cells.Find(ObjectCellID))
		{
			const TWeakObjectPtr<UObject>& Object = Cell->Object.Obj;
			if (Object.IsValid())
			{
				ReleasedObjects.Add(Object);
			}
			Node.IDFromObject.Remove(Object);
			Node.Module._NodeFromObject.Remove(Object);
		}

		if (TMap<FVersePredictsID, IVersePredictsModule::FFuncRegListenerDelegate>* Listeners = Node.Module._FuncRegListeners.Find(Node.NodeID.Value))
		{
			Listeners->Remove(ObjectCellID);
		}
		Node.Cells.Remove(ObjectCellID);
	}

	void RemoveObjectCells(FVersePredictsID ObjectCellID)
	{
		PREDICTS_LOG(VeryVerbose, Node.NodeID, "remove object cells of %ls", *DebugStr(ObjectCellID));

		UnbindObject(ObjectCellID);
		if (ObjectCellID.Kind() == EPredictsKind::Object)
		{
			Node.RemoveCell(HeaderCellIDFrom(ObjectCellID));
		}
	}

	/** Discard the pending update without touching live state. */
	void DropPendingUpdate()
	{
		for (const auto& [StringID, String] : PendingUpdate.Strings)
		{
			delete String;
		}
		for (const FPendingHeader& Pending : PendingUpdate.Headers)
		{
			delete Pending.Header.ManagedID;
		}
		for (auto& [ObjectCellID, FieldValues] : PendingUpdate.Fields)
		{
			for (auto& [FieldName, VarRef] : FieldValues)
			{
				if (VarRef.Data)
				{
					VarRef.Prop->DestroyValue(VarRef.Data);
					FMemory::Free(VarRef.Data);
				}
			}
		}
		PendingUpdate = {};
	}

	bool IsValidObject(const UObject* Obj)
	{
		PREDICTS_LOG_SCOPE(VeryVerbose, Node.NodeID, "IsValidObject (%ls)", *DebugStr(Obj));

		if (!::IsValid(Obj))
		{
			PREDICTS_LOG(VeryVerbose, Node.NodeID, "-> invalid (::IsValid returned `false`)");
			return false;
		}

		const FVersePredictsID* ObjSelfID = Node.IDFromObject.Find(Obj);
		if (!ObjSelfID)
		{
			if (ReleasedObjects.Contains(TWeakObjectPtr<const UObject>{Obj}))
			{
				PREDICTS_LOG(VeryVerbose, Node.NodeID, "-> invalid (released object)");
				return false;
			}

			PREDICTS_LOG(VeryVerbose, Node.NodeID, "-> valid (never bound)");
			return true;
		}

		return IsBoundObjectUsable(Obj, *ObjSelfID);
	}

	bool IsManagedObjectAccepted(
		const UObject* Obj,
		const FVersePredictsManagedObjectHandler* Handler,
		const TArray<uint8>* ManagedID,
		UObject* Context,
		UNetConnection* NetConnection) const
	{
		if (!Handler)
		{
			return true;
		}
		if (Handler->ClientIsObjectValidWithoutID)
		{
			return Handler->ClientIsObjectValidWithoutID(Obj);
		}
		if (!Handler->ClientIsObjectValid)
		{
			return true;
		}

		TArray<uint8> EmptyManagedID;
		FVersePredictsManagedObjectClient ClientContext{
			Context, NetConnection, Node.NodeID,
			FMemoryReader{ManagedID ? *ManagedID : EmptyManagedID}};
		return Handler->ClientIsObjectValid(Obj, ClientContext);
	}

	bool IsBoundObjectUsable(const UObject* Obj, FVersePredictsID ObjectCellID)
	{
		if (ObjectCellID.Kind() == EPredictsKind::VObjectStub)
		{
			return ::IsValid(Obj);
		}

		UObject* Context = nullptr;
		AVersePredictsClientConnection* Conn = nullptr;
		if (!::IsValid(Obj) || !ObjectRelevancy.IsRelevant(ObjectCellID) || !IsConnectionContextValid(Context, Conn))
		{
			return false;
		}

		const FPredictsCell* ObjectCell = Node.Cells.Find(ObjectCellID);
		return ObjectCell && IsBoundObjectAccepted(Obj, ObjectCellID, ObjectCell->Object.ManagedHandler, Context, Conn->GetNetConnection());
	}

	/**
	 * Whether Handler, the managed-object handler of the Object cell Obj is bound to, accepts Obj; true without one.
	 * Context and NetConnection are of a valid connection context.
	 */
	bool IsBoundObjectAccepted(
		const UObject* Obj,
		FVersePredictsID ObjectCellID,
		const FVersePredictsManagedObjectHandler* Handler,
		UObject* Context,
		UNetConnection* NetConnection)
	{
		const FPredictsCell* HeaderCell = nullptr;
		if (Handler && Handler->ClientIsObjectValid)
		{
			HeaderCell = Node.Cells.Find(HeaderCellIDFrom(ObjectCellID));
			if (!HeaderCell)
			{
				return false;
			}
		}

		return IsManagedObjectAccepted(
			Obj,
			Handler,
			HeaderCell ? HeaderCell->ObjectHeader.ManagedID : nullptr,
			Context,
			NetConnection);
	}

	/** Includes world and handler validity. Never call during GC reference collection. */
	bool IsObjectDestroyed(const UObject* Obj, const FPredictsCell::FObjectHeader* Header)
	{
		if (!::IsValid(Obj) || HasGarbageOuter(Obj))
		{
			return true;
		}

		UObject* Context = nullptr;
		AVersePredictsClientConnection* Conn = nullptr;
		if (!IsConnectionContextValid(Context, Conn))
		{
			return true;
		}

		if (!Header || !Header->ManagedContext)
		{
			return false;
		}

		const FVersePredictsManagedObjectHandler* Handler = Node.Module.FindManagedObjectHandler(Header->ManagedContext);
		check(Handler);
		return !IsManagedObjectAccepted(Obj, Handler, Header->ManagedID, Context, Conn->GetNetConnection());
	}

	/** Applies one of the server's tombstones. */
	void UnlinkCell(FVersePredictsID DeadID)
	{
		PREDICTS_LOG(VeryVerbose, Node.NodeID, "dead cell %ls", *DebugStr(DeadID));
		switch (DeadID.Kind())
		{
		case EPredictsKind::Object:
			// The header goes too, bound or not: the header of an irrelevant object has no Object cell.
			RemoveObjectCells(DeadID);
			// Only the server's tombstone ends relevance; a queued payload can still carry the header of an
			// object the client unlinked on its own.
			ObjectRelevancy.Forget(DeadID);
			break;
		case EPredictsKind::ObjectHeader:
			// The server sends an object's two cells as dead together, and the Object cell's tombstone removes both.
			break;
		case EPredictsKind::Function:
			RemoveFuncCell(DeadID);
			break;
		case EPredictsKind::String:
		case EPredictsKind::Class:
			Node.RemoveCell(DeadID);
			break;
		}
	}

	/** Installs a function cell the server delivered. */
	void AddFuncCell(FVersePredictsID FuncID, const FPredictsCell::FFunc& Func)
	{
		check(!Node.Cells.Contains(FuncID));
		Node.Cells.Add(FuncID, FPredictsCell{Func});
		if (Func.Context.IsValid())
		{
			CallsByContext.FindOrAdd(Func.Context).Add(FPredictsCall{FuncID, Func.SelfID});
		}
	}

	void RemoveFuncCell(FVersePredictsID FuncID)
	{
		if (const FPredictsCell* Cell = Node.Cells.Find(FuncID))
		{
			const FVersePredictsID Context = Cell->Func.Context;
			if (TArray<FPredictsCall>* Calls = CallsByContext.Find(Context))
			{
				const int32 Index = Calls->IndexOfByPredicate([FuncID](const FPredictsCall& Call) { return Call.FuncID == FuncID; });
				if (Index != INDEX_NONE)
				{
					Calls->RemoveAt(Index);
				}
				if (Calls->IsEmpty())
				{
					CallsByContext.Remove(Context);
				}
			}
		}
		Node.RemoveCell(FuncID);
	}

	UClass* TryLoadClass(const FString& ClassPath)
	{
		FSoftObjectPath ClassObjectPath{ClassPath};
		ClassObjectPath.FixupCoreRedirects();

#if WITH_ENGINE && WITH_EDITOR && WITH_AUTOMATION_WORKER
		const bool bStalled = ClassLoadStall::StalledClassPaths.Contains(ClassObjectPath);
#else
		constexpr bool bStalled = false;
#endif
		if (UClass* Class = bStalled ? nullptr : FindLoadedClass(ClassObjectPath))
		{
			ClassLoadState->PinnedClasses.Add(Class);
			return Class;
		}

		const FName PackageName{ClassObjectPath.GetLongPackageFName()};
		if (TSet<FSoftObjectPath>* PendingClassPaths = ClassLoadState->PendingPackageClassPaths.Find(PackageName))
		{
			PendingClassPaths->Add(ClassObjectPath);
			return nullptr;
		}

		ClassLoadState->PendingPackageClassPaths.Add(PackageName, TSet<FSoftObjectPath>{ClassObjectPath});
#if WITH_ENGINE && WITH_EDITOR && WITH_AUTOMATION_WORKER
		if (bStalled)
		{
			ClassLoadStall::HeldPackageLoads.Emplace(ClassLoadState, PackageName);
			return nullptr;
		}
#endif
		LoadPackageAsync(PackageName.ToString(), MakeClassPackageLoadDelegate(ClassLoadState, PackageName));

		return nullptr;
	}

	/** A pending class cell comes before a live one. */
	FPredictsCell::FClass& FindPendingOrLiveClass(FVersePredictsID ClassCellID)
	{
		PREDICTS_DIE_UNLESS(ClassCellID.Kind() == EPredictsKind::Class,
			"Expected predicts class cell, got kind %u", static_cast<uint32>(ClassCellID.Kind()));

		FPredictsCell::FClass* PendingClass = PendingUpdate.Classes.Find(ClassCellID);
		return PendingClass ? *PendingClass : Node.Cells.FindChecked(ClassCellID).Class;
	}

	const FAnsiString& ClassPathOf(const FPredictsCell::FClass& ClassCell)
	{
		FAnsiString* const* PendingPath = PendingUpdate.Strings.Find(ClassCell.PathStringID);
		return PendingPath ? **PendingPath : StringCellValue(Node.Cells, ClassCell.PathStringID);
	}

	UClass* ResolveClass(FVersePredictsID ClassCellID)
	{
		FPredictsCell::FClass& ClassCell = FindPendingOrLiveClass(ClassCellID);
		if (UClass* Class = ClassCell.Ptr.Get())
		{
			ClassLoadState->PinnedClasses.Add(Class);
			return Class;
		}

		UClass* LoadedClass = TryLoadClass(StringCast<TCHAR>(*ClassPathOf(ClassCell)).Get());
		ClassCell.Ptr = LoadedClass;
		return LoadedClass;
	}

	/** The class and handler of a pending header, for the log. */
	FString DescribePendingHeader(const FPredictsCell::FObjectHeader& Header)
	{
		FString ClassPath{TEXT("<none>")};
		if (Header.ClassCellID.IsValid())
		{
			const FPredictsCell::FClass& ClassCell = FindPendingOrLiveClass(Header.ClassCellID);
			ClassPath = StringCast<TCHAR>(*ClassPathOf(ClassCell)).Get();
			if (!ClassCell.Ptr.Get())
			{
				ClassPath += TEXT(" (missing class; was it unloaded?)");
			}
		}
		return FString::Printf(TEXT("class=%s, nativectx=0x%08x"), *ClassPath, Header.ManagedContext);
	}

	UObject* NewVObjectStub(FVersePredictsID StubCellID)
	{
		check(StubCellID.Kind() == EPredictsKind::VObjectStub);

		UObject* Outer = WorldContext.Get();
		check(Outer);

		UObject* Stub = ClientNewObjectShell(Node.NodeID, UVerseClass::StaticClass(), Outer);
		BindObject(StubCellID, Stub);
		return Stub;
	}

	using EPendingHeader = VersePredictsNet::EPendingHeader;
	using FPendingHeader = VersePredictsNet::FPendingHeader;

	/** Whether commit gives the cell a new live binding. */
	static bool GetsNewBinding(EPendingHeader Need)
	{
		return Need == EPendingHeader::Found || Need == EPendingHeader::Shell;
	}

	/** Leaves Pending.Object set only when it returns Found. */
	EPendingHeader ResolvePendingHeaderObject(FPendingHeader& Pending)
	{
		const FVersePredictsID ObjectCellID = ObjectCellIDFrom(Pending.HeaderCellID);
		PREDICTS_LOG_SCOPE(VeryVerbose, Node.NodeID, "ResolvePendingHeader %ls", *DebugStr(ObjectCellID));

		const FPredictsCell::FObjectHeader& Header = Pending.Header;

		if (!ObjectRelevancy.IsRelevant(ObjectCellID))
		{
			PREDICTS_LOG(Verbose, Node.NodeID, "%ls: irrelevant, no object needed", *DebugStr(ObjectCellID));
			Pending.Object = nullptr;
			return EPendingHeader::Irrelevant;
		}

		const FVersePredictsManagedObjectHandler* Handler = Node.Module.FindManagedObjectHandler(Header.ManagedContext);
		check(!Header.ManagedContext || Handler);
		UObject* ExistingObj = Node.FindObjectWithID(ObjectCellID);

		if (!Handler || !Handler->ClientFindObjectWithID)
		{
			check(!Handler || Handler->ClientSetObjectID);
			Pending.Object = nullptr;
			if (!IsObjectDestroyed(ExistingObj, &Header))
			{
				return EPendingHeader::Kept;
			}

			UObject* Outer = nullptr;
			AVersePredictsClientConnection* Conn = nullptr;
			if (!IsConnectionContextValid(Outer, Conn))
			{
				return EPendingHeader::Missing;
			}

			return ResolveClass(Header.ClassCellID) ? EPendingHeader::Shell : EPendingHeader::Missing;
		}

		UObject* Outer = nullptr;
		AVersePredictsClientConnection* Conn = nullptr;
		if (!IsConnectionContextValid(Outer, Conn))
		{
			Pending.Object = nullptr;
			return EPendingHeader::Missing;
		}

		TArray<uint8> EmptyManagedID;
		FVersePredictsManagedObjectClient Info{
			Outer, Conn->GetNetConnection(), Node.NodeID,
			FMemoryReader{Header.ManagedID ? *Header.ManagedID : EmptyManagedID}};
		UObject* Obj = Handler->ClientFindObjectWithID(Info);
		if (!Obj && ExistingObj && ExistingObj->IsFullNameStableForNetworking() && !IsObjectDestroyed(ExistingObj, &Header))
		{
			Pending.Object = nullptr;
			return EPendingHeader::Kept;
		}
		if (IsObjectDestroyed(Obj, &Header))
		{
			Pending.Object = nullptr;
			return EPendingHeader::Missing;
		}
		if (Obj == ExistingObj)
		{
			Pending.Object = nullptr;
			return EPendingHeader::Kept;
		}

		Pending.Object = Obj;
		return EPendingHeader::Found;
	}

	/** Resolves a header that MissingHeaders does not list, and lists it there when its object is missing. */
	EPendingHeader ResolvePendingHeader(int32 HeaderIndex)
	{
		FPendingHeader& Pending = PendingUpdate.Headers[HeaderIndex];
		Pending.Need = ResolvePendingHeaderObject(Pending);
		Pending.ResolvedPass = PendingUpdate.ResolvePass;
		if (Pending.Need == EPendingHeader::Missing)
		{
			PendingUpdate.MissingHeaders.Add(HeaderIndex);
		}
		return Pending.Need;
	}

	void RetryPendingHeaders()
	{
		++PendingUpdate.ResolvePass;
		const TArray<int32> HeadersToResolve = MoveTemp(PendingUpdate.MissingHeaders);
		for (int32 HeaderIndex : HeadersToResolve)
		{
			ResolvePendingHeader(HeaderIndex);
		}
	}

	/** Resolves every pending header against current state. False while any is missing. Changes nothing live. */
	bool ResolveAllPendingHeaders()
	{
		if (!PendingUpdate.MissingHeaders.IsEmpty())
		{
			return false;
		}

		for (int32 HeaderIndex = 0; HeaderIndex < PendingUpdate.Headers.Num(); ++HeaderIndex)
		{
			if (PendingUpdate.Headers[HeaderIndex].ResolvedPass == PendingUpdate.ResolvePass)
			{
				continue;
			}
			ResolvePendingHeader(HeaderIndex);
		}
		return PendingUpdate.MissingHeaders.IsEmpty();
	}

	/** Makes the pending definitions live once every pending header is ready. No callbacks run during the binding changes. */
	bool CommitDefinitions()
	{
		if (!ResolveAllPendingHeaders())
		{
			return false;
		}

		// Retire old generations before reusing their slots or objects.
		for (FVersePredictsID DeadCellID : PendingUpdate.DeadCells)
		{
			UnlinkCell(DeadCellID);
		}

		// Release replaced bindings first. On resync a cell with no live binding can still have listeners from before cut-off.
		for (const FPendingHeader& Pending : PendingUpdate.Headers)
		{
			const FVersePredictsID ObjectCellID = ObjectCellIDFrom(Pending.HeaderCellID);
			if (GetsNewBinding(Pending.Need) && Node.Cells.Contains(ObjectCellID))
			{
				UnbindObject(ObjectCellID);
			}
		}

		for (const auto& [StringID, String] : PendingUpdate.Strings)
		{
			FPredictsCell Cell{String};
			Node.Cells.Add(StringID, Cell);
		}
		PendingUpdate.Strings.Reset();

		for (const auto& [ClassCellID, Class] : PendingUpdate.Classes)
		{
			FPredictsCell Cell{Class};
			Node.Cells.Add(ClassCellID, Cell);
		}
		PendingUpdate.Classes.Reset();

		for (const FPendingHeader& Pending : PendingUpdate.Headers)
		{
			const FPredictsCell::FObjectHeader& Header = Pending.Header;
			const FVersePredictsID ObjectCellID = ObjectCellIDFrom(Pending.HeaderCellID);
			const FVersePredictsManagedObjectHandler* Handler = Node.Module.FindManagedObjectHandler(Header.ManagedContext);

			if (FPredictsCell* Existing = Node.Cells.Find(Pending.HeaderCellID))
			{
				delete Existing->ObjectHeader.ManagedID;
				Existing->ObjectHeader = Header;
				if (FPredictsCell* ExistingObj = Node.Cells.Find(ObjectCellID))
				{
					ExistingObj->Object.ManagedHandler = Handler;
				}
			}
			else
			{
				FPredictsCell Cell{Header};
				Node.Cells.Add(Pending.HeaderCellID, Cell);
			}

			if (!GetsNewBinding(Pending.Need))
			{
				continue;
			}

			UObject* Obj = nullptr;
			if (Pending.Need == EPendingHeader::Found)
			{
				Obj = Pending.Object;

				// A handler gives each server object a client object of its own, and the cells this payload ends are
				// unbound by now. A handler that breaks the rule leaves this cell without an object.
				if (!ensureMsgf(!Node.IDFromObject.Contains(Obj), TEXT("a <predicts> handler returned %s for %s, which is the client object of another server object"),
					*DebugStr(Obj), *DebugStr(ObjectCellID)))
				{
					continue;
				}
			}
			else
			{
				UObject* Outer = WorldContext.Get();
				check(Outer);
				UClass* Class = ResolveClass(Header.ClassCellID);
				check(Class);
				Obj = ClientNewObjectShell(Node.NodeID, Class, Outer);
			}
			BindObject(ObjectCellID, Obj, Handler);

			if (Handler && Handler->ClientSetObjectID)
			{
				DeferSetManagedObjectID(ObjectCellID, Obj);
			}
		}
		PendingUpdate.Headers.Reset();

		return true;
	}

	bool IsConnectionContextValid() const
	{
		UObject* Context = nullptr;
		AVersePredictsClientConnection* Conn = nullptr;
		return IsConnectionContextValid(Context, Conn);
	}

	/** Also returns the resolved world context and connection, so a caller does not resolve the weak pointers again. */
	bool IsConnectionContextValid(UObject*& OutContext, AVersePredictsClientConnection*& OutConn) const
	{
		UObject* const Context = WorldContext.Get();
		AVersePredictsClientConnection* const Conn = Connection.Get();
		OutContext = Context;
		OutConn = Conn;
		// Check the world before the connection's owner: teardown can collect after the controller is destroyed.
#if WITH_ENGINE
		const UWorld* const World = Context ? Context->GetWorld() : nullptr;
		return World && !World->bIsTearingDown && Conn && ::IsValid(Conn->GetOwner());
#else
		return Context && Conn;
#endif
	}

	template <typename VisitorType>
	void ForEachBoundObject(VisitorType&& Visit)
	{
		for (const EPredictsKind Kind : {EPredictsKind::Object, EPredictsKind::VObjectStub})
		{
			for (auto&& [CellID, Cell] : Node.Cells.OfKind(Kind))
			{
				Visit(CellID, Cell.Object.Obj);
			}
		}
	}

	virtual void AddReferencedObjects(FReferenceCollector& Collector) override
	{
		PREDICTS_LOG_SCOPE(Verbose, Node.NodeID, "AddReferencedObjects");

		// An object marked garbage after the pre-GC sweep is still bound for this collection.
		Collector.AllowEliminatingReferences(false);
		ON_SCOPE_EXIT { Collector.AllowEliminatingReferences(true); };

		for (TObjectPtr<UClass>& PinnedClass : ClassLoadState->PinnedClasses)
		{
			Collector.AddReferencedObject(PinnedClass);
		}
		ForEachBoundObject([&Collector](FVersePredictsID, const TWeakObjectPtr<UObject>& Bound)
		{
			TObjectPtr<UObject> Object = Bound.GetEvenIfUnreachable();
			Collector.AddReferencedObject(Object);
		});
		for (FPendingHeader& Pending : PendingUpdate.Headers)
		{
			if (Pending.Object)
			{
				Collector.AddReferencedObject(Pending.Object);
			}
		}
	}

	/** Pre-GC sweep. Dismounted content counts as destroyed before its server notices arrive. */
	void RemoveDestroyedBindings(const TSet<FName>& DismountedMountPoints)
	{
		for (TSet<TWeakObjectPtr<const UObject>>::TIterator Released = ReleasedObjects.CreateIterator(); Released; ++Released)
		{
			if (!Released->IsValid())
			{
				Released.RemoveCurrent();
			}
		}

		auto&& IsDismounted = [&DismountedMountPoints](const UObject* Obj)
		{
			return !DismountedMountPoints.IsEmpty() && ::IsValid(Obj)
				&& (IsInMountPoints(Obj, DismountedMountPoints) || IsInMountPoints(Obj->GetClass(), DismountedMountPoints));
		};

		TArray<FVersePredictsID> DestroyedCellIDs;
		ForEachBoundObject([&](FVersePredictsID ObjectCellID, const TWeakObjectPtr<UObject>& Bound)
		{
			const UObject* Obj = Bound.Get();
			const FPredictsCell* HeaderCell =
				ObjectCellID.Kind() == EPredictsKind::Object ? Node.Cells.Find(HeaderCellIDFrom(ObjectCellID)) : nullptr;
			if (IsObjectDestroyed(Obj, HeaderCell ? &HeaderCell->ObjectHeader : nullptr) || IsDismounted(Obj))
			{
				DestroyedCellIDs.Add(ObjectCellID);
			}
		});
		for (FVersePredictsID ObjectCellID : DestroyedCellIDs)
		{
			RemoveObjectCells(ObjectCellID);
		}

		if (!Connection.IsValid())
		{
			DropPendingUpdate();
		}
		else
		{
			for (int32 HeaderIndex = 0; HeaderIndex < PendingUpdate.Headers.Num(); ++HeaderIndex)
			{
				FPendingHeader& Pending = PendingUpdate.Headers[HeaderIndex];
				if (Pending.Object && (IsObjectDestroyed(Pending.Object, &Pending.Header) || IsDismounted(Pending.Object)))
				{
					Pending.Object = nullptr;
					Pending.Need = EPendingHeader::Missing;
					Pending.ResolvedPass = 0;
					PendingUpdate.MissingHeaders.Add(HeaderIndex);
				}
			}
		}

		if (!IsConnectionContextValid())
		{
			ClassLoadState->PinnedClasses.Empty();
		}
		else if (!DismountedMountPoints.IsEmpty())
		{
			for (TSet<TObjectPtr<UClass>>::TIterator It = ClassLoadState->PinnedClasses.CreateIterator(); It; ++It)
			{
				if (IsInMountPoints(It->Get(), DismountedMountPoints))
				{
					It.RemoveCurrent();
				}
			}
		}

		if (!DestroyedCellIDs.IsEmpty())
		{
			PREDICTS_LOG(Verbose, Node.NodeID, "removed %d destroyed object(s)", DestroyedCellIDs.Num());
		}
	}

	void OnObjectsReenteringScope(TConstArrayView<FVersePredictsID> ObjectCellIDs)
	{
		for (FVersePredictsID ObjectCellID : ObjectCellIDs)
		{
			const FPredictsCell* ObjectCell = Node.Cells.Find(ObjectCellID);
			if (!ObjectCell)
			{
				continue;
			}
			const FPredictsCell* HeaderCell =
				ObjectCellID.Kind() == EPredictsKind::Object ? Node.Cells.Find(HeaderCellIDFrom(ObjectCellID)) : nullptr;
			if (IsObjectDestroyed(ObjectCell->Object.Obj.Get(), HeaderCell ? &HeaderCell->ObjectHeader : nullptr))
			{
				UnbindObject(ObjectCellID);
			}
		}
	}

#if WITH_VERSE_BPVM
	/**
	 * Clears Self and Function in every entry of CallsByContext once a class's function map changed, so each entry looks its
	 * function up again on next use.
	 */
	void ForgetCallsIfFunctionMapsChanged()
	{
		uint32 Generation = 0;
		UE_AUTORTFM_OPEN
		{
			Generation = UClass::FunctionMapGeneration.load(std::memory_order_relaxed);
		};
		if (LIKELY(Generation == CallsFunctionMapGeneration))
		{
			return;
		}

		CallsFunctionMapGeneration = Generation;
		for (auto& [Context, Calls] : CallsByContext)
		{
			for (FPredictsCall& Call : Calls)
			{
				Call.Self.Reset();
				Call.Resolved = {};
			}
		}
	}

	/** Points Call at Bound, the object bound to the Object cell with ID Call.SelfID, and looks up the function to call on it. */
	FORCENOINLINE void ResolveCall(FPredictsCall& Call, const TWeakObjectPtr<UObject>& Bound)
	{
		Call.Self = Bound;
		Call.Resolved = {};

		UObject* Self = Bound.Get();
		if (!Self || Call.SelfID.Kind() != EPredictsKind::Object)
		{
			return;
		}

		UClass* SelfClass = Self->GetClass();
		const FVersePredictsID FuncNameStringID = Node.Cells.FindChecked(Call.FuncID).Func.FuncNameStringID;
		const FName FuncName{StringCast<TCHAR>(*StringCellValue(Node.Cells, FuncNameStringID)).Get()};
		UFunction* Function = Verse::FLegacyFunction::FindFunction(SelfClass, FuncName);
		if (!Function)
		{
			return;
		}
		UVerseClass* SelfVerseClass = Cast<UVerseClass>(SelfClass);
		PREDICTS_DIE_UNLESS(SelfVerseClass, "Predicts call receiver %s has non-Verse class %s",
			*Self->GetName(), *SelfClass->GetName());
		if (!SelfVerseClass->CanMemberFunctionBeCalledFromPredicts(FuncName))
		{
			return;
		}

		// CallWithFloat writes the parameter at offset 0.
		if (FProperty* FirstProp = CastField<FProperty>(Function->ChildProperties))
		{
			check(FirstProp->GetOffset_ForUFunction() == 0);
			if (FirstProp->HasAnyPropertyFlags(CPF_Parm) && !FirstProp->HasAnyPropertyFlags(CPF_ReturnParm))
			{
				Call.Resolved.ArgProperty = FirstProp;
				Call.Resolved.bArgIsDynamic = CastField<FVerseDynamicProperty>(FirstProp) != nullptr;
				Call.Resolved.bArgIsEmptyTupleStruct = !Call.Resolved.bArgIsDynamic
					&& UE::VersePredicts::Private::IsEmptyTupleStructProperty(FirstProp);
			}
		}
		Call.Resolved.Function = Function;
	}

	/**
	 * Returns the object to call Call.Resolved.Function on, or null when the function can't be called now.
	 * Looks the function up again only when the Object cell with ID Call.SelfID is bound to an object other than Call.Self.
	 * The caller has checked the connection context that Context and NetConnection come from.
	 */
	UObject* FindUsableSelf(FPredictsCall& Call, UObject* Context, UNetConnection* NetConnection)
	{
		if (!ObjectRelevancy.IsRelevant(Call.SelfID))
		{
			return nullptr;
		}

		const FPredictsCell* SelfCell = Node.Cells.Find(Call.SelfID);
		if (!SelfCell)
		{
			return nullptr;
		}
		if (!SelfCell->Object.Obj.HasSameIndexAndSerialNumber(Call.Self))
		{
			ResolveCall(Call, SelfCell->Object.Obj);
		}

		if (!Call.Resolved.Function)
		{
			return nullptr;
		}
		UObject* Self = Call.Self.Get();
		if (!Self || !IsBoundObjectAccepted(Self, Call.SelfID, SelfCell->Object.ManagedHandler, Context, NetConnection))
		{
			return nullptr;
		}
		return Self;
	}

	// CallWithFloat and CallWithValue are not inlined: the parameters are on the stack, and the stack must be released
	// after each call, not when the caller's loop ends.

	/** Calls Function, whose parameter is a float and which has no return value, on Self. */
	FORCENOINLINE static void CallWithFloat(UObject* Self, UFunction* Function, double Argument, const verse::FExecutionContext& ExecContext)
	{
		char* const Parms = static_cast<char*>(FMemory_Alloca_Aligned(Function->ParmsSize, Function->GetMinAlignment()));
		check(Parms != nullptr);
		if (Function->ParmsSize != sizeof(double))
		{
			FMemory::Memzero(Parms, Function->ParmsSize);
		}
		*reinterpret_cast<double*>(Parms) = Argument;

		_Verse_Private___::InvokeInternal(ExecContext, Self, Function, Parms);
	}

	/** Calls Resolved.Function on Self with Argument converted to the type of its parameter. Returns false if the argument does not fit. */
	FORCENOINLINE static bool CallWithValue(
		UObject* Self,
		FPredictsCall::FResolvedCall Resolved,
		const FVerseValue& Argument,
		const verse::FExecutionContext& ExecContext)
	{
		UFunction* Function = Resolved.Function;
		FProperty* ArgProperty = Resolved.ArgProperty;
		const int32 ParmsSize = FMath::Max<int32>(Function->ParmsSize, 1);
		const SIZE_T ParmsAlign = FMath::Max<SIZE_T>(Function->GetMinAlignment(), alignof(void*));
		char* const Parms = static_cast<char*>(FMemory_Alloca_Aligned(ParmsSize, ParmsAlign));
		check(Parms != nullptr);
		FMemory::Memzero(Parms, ParmsSize);

		TOptional<_Verse_Private___::FPropertyInContainerGuard> ArgGuard;
		if (ArgProperty)
		{
			ArgGuard.Emplace(ArgProperty, Parms);
		}
		TOptional<_Verse_Private___::FPropertyInContainerGuard> ReturnGuard;
		if (Function->ReturnValueOffset != MAX_uint16)
		{
			if (FProperty* ReturnProperty = Function->GetReturnProperty())
			{
				ReturnGuard.Emplace(ReturnProperty, Parms);
			}
		}

		if (Argument.IsInitialized())
		{
			if (ArgProperty)
			{
				if (Resolved.bArgIsDynamic)
				{
					void* ArgDest = Parms + ArgProperty->GetOffset_ForUFunction();
					*static_cast<UE::FDynamicallyTypedValue*>(ArgDest) = Argument.GetDynamicallyTypedValue();
				}
				else if (!Resolved.bArgIsEmptyTupleStruct || !UE::VersePredicts::Private::IsEmptyTupleType(Argument.GetType()))
				{
					void* ArgDest = Parms + ArgProperty->GetOffset_ForUFunction();
					UE::Verse::FRuntimeType& ArgType = UE::Verse::GetRuntimeTypeFromProperty(ArgProperty);
					ArgType.DestroyValue(ArgDest);
					if (!ArgType.TryInitializeValueFrom(
						ArgDest, &Argument.GetDynamicallyTypedValue(), UE::Verse::FRuntimeTypeDynamic::Get(), ArgProperty))
					{
						return false;
					}
				}
			}
			else if (!UE::VersePredicts::Private::IsEmptyTupleType(Argument.GetType()))
			{
				return false;
			}
		}
		else if (ArgProperty && !Resolved.bArgIsEmptyTupleStruct)
		{
			return false;
		}

		_Verse_Private___::InvokeInternal(ExecContext, Self, Function, Parms);
		return true;
	}

	/**
	 * Calls each function of Calls that can be called now with Argument, in order, inside one client execution scope.
	 * ArgumentType is double or FVerseValue.
	 * ShouldInvoke is asked with each function's Self, and a function is skipped when it returns false.
	 * A tripped circuit breaker stops the loop; an abort or runtime error stops only the function that raised it.
	 */
	template <typename ArgumentType, typename ShouldInvokeType>
	void InvokeCalls(TArrayView<FPredictsCall> Calls, const ArgumentType& Argument, ShouldInvokeType&& ShouldInvoke)
	{
		UObject* Context = nullptr;
		AVersePredictsClientConnection* Conn = nullptr;
		if (Calls.IsEmpty() || !IsConnectionContextValid(Context, Conn))
		{
			return;
		}
		if (CircuitBreaker.IsTripped())
		{
			return;
		}

		ForgetCallsIfFunctionMapsChanged();
		UNetConnection* const NetConnection = Conn->GetNetConnection();
		TOptional<verse::FContentScopeGuard> ContentScopeGuard;
		TOptional<verse::FScopedClientPredictsContext> PredictsContext;
		TOptional<verse::FExecutionContext> ExecContext;

		for (FPredictsCall& Call : Calls)
		{
			if (CircuitBreaker.IsTripped())
			{
				break;
			}

			UObject* const Self = FindUsableSelf(Call, Context, NetConnection);
			if (!Self || !ShouldInvoke(Self))
			{
				continue;
			}

			if (!PredictsContext.IsSet())
			{
				TSharedRef<verse::FContentScope> Scope = VerseScope().ToSharedRef();
				if (!Scope->ShouldExecuteCodeWithThisScope())
				{
					break;
				}
				ContentScopeGuard.Emplace(Scope);
				PredictsContext.Emplace(Node.NodeID, *ContentScopeGuard);
				if (!PredictsContext->CanExecute())
				{
					break;
				}
				ExecContext.Emplace(verse::FExecutionContext::GetActiveContext());
			}
			else
			{
				if (!PredictsContext->PrepareNextCallInBatch())
				{
					break;
				}
				if (!ContentScopeGuard->GetActiveScope()->ShouldExecuteCodeWithThisScope())
				{
					// A runtime error in an earlier function terminated the scope. The remaining functions run in a new one.
					ContentScopeGuard.Reset();
					if (CircuitBreaker.IsTripped())
					{
						break;
					}
					TSharedRef<verse::FContentScope> Scope = VerseScope().ToSharedRef();
					ContentScopeGuard.Emplace(Scope);
				}
			}

			// The function can invoke this context again, and that can rewrite Call. Nothing reads Call once the call starts.
			if constexpr (std::is_same_v<ArgumentType, double>)
			{
				if (Call.Resolved.Function->ReturnValueOffset == MAX_uint16 && CastField<FDoubleProperty>(Call.Resolved.ArgProperty))
				{
					++Stats.NumInvokes;
					CallWithFloat(Self, Call.Resolved.Function, Argument, *ExecContext);
				}
				else if (CallWithValue(Self, Call.Resolved, FVerseValue{Argument}, *ExecContext))
				{
					++Stats.NumInvokes;
				}
			}
			else
			{
				if (CallWithValue(Self, Call.Resolved, Argument, *ExecContext))
				{
					++Stats.NumInvokes;
				}
			}
		}
	}

	bool DebugTryInvokeFunc(FVersePredictsID FuncID)
	{
		const FPredictsCell* Cell = FuncID.Kind() == EPredictsKind::Function ? Node.Cells.Find(FuncID) : nullptr;
		UObject* Context = nullptr;
		AVersePredictsClientConnection* Conn = nullptr;
		if (!Cell || !IsConnectionContextValid(Context, Conn))
		{
			return false;
		}

		ForgetCallsIfFunctionMapsChanged();
		FPredictsCall Call{FuncID, Cell->Func.SelfID};
		if (!FindUsableSelf(Call, Context, Conn->GetNetConnection()))
		{
			return false;
		}

		InvokeCalls(MakeArrayView(&Call, 1), FVerseValue{FVerseValue::EConstruct::UninitializedValue}, [](UObject*) { return true; });
		return true;
	}
#endif

	virtual FString GetReferencerName() const override { return TEXT("VersePredictsModule::Client"); }

	void ForEachPredictsFuncInContext(
		FVersePredictsID Context, TFunctionRef<void(UObject* SelfObject)> LoopBody)
	{
		TArray<FPredictsCall>* Calls = CallsByContext.Find(Context);
		if (!Calls)
		{
			return;
		}

#if WITH_VERSE_BPVM
		UObject* ContextOuter = nullptr;
		AVersePredictsClientConnection* Conn = nullptr;
		if (!IsConnectionContextValid(ContextOuter, Conn))
		{
			return;
		}

		ForgetCallsIfFunctionMapsChanged();
		UNetConnection* const NetConnection = Conn->GetNetConnection();
		for (FPredictsCall& Call : *Calls)
		{
			UObject* const Self = FindUsableSelf(Call, ContextOuter, NetConnection);
			if (!Self)
			{
				PREDICTS_LOG(VeryVerbose, Node.NodeID, "skip %ls; wrong context or invalid Self", *DebugStr(Call.FuncID));
				continue;
			}

			LoopBody(Self);
		}
#else
		unimplemented();
#endif
	}

	void OnConnectionReady(UWorld* World, AVersePredictsClientConnection* InConnection)
	{
#if WITH_ENGINE
		WorldContext = World;
#else
		WorldContext = GetTransientPackage();
#endif
		Connection = InConnection;
		Connection->ClientObjectRelevancy = &ObjectRelevancy;
		Connection->ClientStats = &Stats;
		Connection->ClientPendingUpdate = &PendingUpdate;
	}

	int32 NumPredictsFuncsInContext(FVersePredictsID Context)
	{
		const TArray<FPredictsCall>* Calls = CallsByContext.Find(Context);
		return Calls ? Calls->Num() : 0;
	}

	void AbortCurrentContext()
	{
		PREDICTS_LOG(Verbose, Node.NodeID, "ClientAbortCurrentPredictsContext() called");

#if WITH_ENGINE
		if (FFrame* Frame = FFrame::GetThreadLocalTopStackFrame())
		{
			Frame->bAbortingExecution = true;
		}

		// Roll back open VerseSTM transactions before terminating the content scope, matching VVMRuntimeError.
		Verse::Stm::StmRollbackAll();

		if (_CachedVerseScope && _CachedVerseScope->ShouldExecuteCodeWithThisScope())
		{
			_CachedVerseScope->Terminate();
		}
#else
		check(!TestEnv::bClientAborted);
		TestEnv::bClientAborted = true;
#endif
	}

	bool ShouldAbortOnAccessOf(const UObject* Obj)
	{
		return !IsValidObject(Obj);
	}

	FVersePredictsTimer SetTimer(float SecondsBeforeFire, TFunction<void()> Func)
	{
		FVersePredictsTimer Timer;

		Timer.Node = Node.NodeID;
		IVersePredictsModule* ModulePtr = &Node.Module;

#if WITH_ENGINE
		UObject* WorldContextObject = WorldContext.Get();
		ENSURE_OR_RETURN(WorldContextObject, FVersePredictsTimer{});
		UWorld* World = WorldContextObject->GetWorld();
		ENSURE_OR_RETURN(World, FVersePredictsTimer{});
		Timer.World = World;
		World->GetTimerManager().SetTimer(
			Timer.Handle,
			FTimerDelegate::CreateLambda([ModulePtr, Timer, Func = ::MoveTemp(Func)]()
			{
				FClientState* ClientState = ModulePtr->_Clients.Get(Timer.Node);
				RETURN_UNLESS(ClientState);
				ClientState->Node.PendingTimers.Remove(Timer);
				Func();
			}),
			SecondsBeforeFire,
			false /* not repeating */);
#else
		// in non-engine (test) builds there is no FTimerManager; enqueue a thunk that
		// fires on the next RunPendingTickThunks pass and self-cancels by checking
		// whether its PendingTimers entry is still present.
		Timer.Handle.Handle = ++Node.NextTestTimerHandle;
		Node.CallAfterDelay(SecondsBeforeFire, [ModulePtr, Timer, Func = ::MoveTemp(Func)]()
		{
			FClientState* ClientState = ModulePtr->_Clients.Get(Timer.Node);
			if (ClientState && ClientState->Node.PendingTimers.Remove(Timer) > 0)
			{
				Func();
			}
		});
#endif

		Node.PendingTimers.Add(Timer);
		return Timer;
	}

	FVersePredictsTimer StartConfirmationTimer(TWeakObjectPtr<UObject> Scope, TFunction<void()> Func)
	{
		const float Timeout = 2;
		return SetTimer(Timeout, [Scope = ::MoveTemp(Scope), Func = ::MoveTemp(Func)]()
		{
			if (Scope.IsValid())
			{
				Func();
			}
		});
	}

	void SetupReplicationContext(VersePredictsNet::FReplicationContext& RepContext)
	{
		RepContext.ClientTryLoadClass = [this](const FString& ClassPath)
		{
			return TryLoadClass(ClassPath);
		};
		RepContext.ClientReleaseClassPins = [this]
		{
			ClassLoadState->PinnedClasses.Empty();
		};
		RepContext.ClientNewVObjectStub = [this](FVersePredictsID StubCellID)
		{
			return NewVObjectStub(StubCellID);
		};
		RepContext.ClientResolvePendingHeader = [this](int32 HeaderIndex)
		{
			if (ResolvePendingHeader(HeaderIndex) == EPendingHeader::Missing)
			{
				const FPendingHeader& Pending = PendingUpdate.Headers[HeaderIndex];
				PREDICTS_LOG(Log, Node.NodeID, "%ls: not available, waiting (%ls)", *DebugStr(ObjectCellIDFrom(Pending.HeaderCellID)),
					*DescribePendingHeader(Pending.Header));
			}
		};
		RepContext.ClientRetryPendingHeaders = [this]
		{
			RetryPendingHeaders();
		};
		RepContext.ClientCommitDefinitions = [this]
		{
			return CommitDefinitions();
		};

		RepContext.Cells = &Node.Cells;
		RepContext.ClientObjectRelevancy = &ObjectRelevancy;
		RepContext.ClientAddFuncCell = [this](FVersePredictsID FuncID, const FPredictsCell::FFunc& Func)
		{
			AddFuncCell(FuncID, Func);
		};

		RepContext.ClientOnFuncCellsApplied = [this](const TArray<TPair<FVersePredictsID, FPredictsCell::FFunc>>& FuncCells)
		{
			DispatchFuncRegistrations(FuncCells);
		};
	}

	void DeferSetManagedObjectID(FVersePredictsID ObjectCellID, UObject* Obj)
	{
		FVersePredictsID HeaderCellID = HeaderCellIDFrom(ObjectCellID);
		PendingUpdate.PostReplicationThunks.Add(
			[HeaderCellID, WeakObj = MakeWeakObjectPtr(Obj), this]
			{
				UObject* Obj = WeakObj.Get();
				if (Obj == nullptr)
				{
					PREDICTS_LOG(Verbose, Node.NodeID,
						"ClientSetObjectID skipped: target was freed before deferred thunk ran");
					return;
				}

				FPredictsCell* HeaderCell = Node.Cells.Find(HeaderCellID);
				if (!HeaderCell)
				{
					return;
				}

				UObject* Outer = WorldContext.Get();
				UNetConnection* NetConn = Connection->GetNetConnection();
#if WITH_ENGINE
				if (!Outer || !NetConn)
#else
				if (!Outer)
#endif
				{
					return;
				}

				const FPredictsCell::FObjectHeader& Header = HeaderCell->ObjectHeader;
				PREDICTS_LOG(VeryVerbose, Node.NodeID, "calling ClientSetObjectID on %ls",
							 *DebugStr(Obj));
				TArray<uint8> EmptyManagedID;
				FVersePredictsManagedObjectClient Info{
					Outer, NetConn, Node.NodeID,
					FMemoryReader{Header.ManagedID ? *Header.ManagedID : EmptyManagedID}};
				const FVersePredictsManagedObjectHandler* Handler = Node.Module.FindManagedObjectHandler(Header.ManagedContext);
				check(Handler);
				Handler->ClientSetObjectID(Obj, Info);
			});
	}
};

static bool IsClientWorld(UWorld* World)
{
#if WITH_ENGINE
	check(World);
	check(World->IsGameWorld());
	return World->IsNetMode(NM_Client);
#else
	return FVersePredictsNode{TestEnv::NodeID}.IsClient();
#endif
}

static bool IsServerWorld(const UObject* WorldContext)
{
#if WITH_ENGINE
	check(WorldContext);
	return !IsClientWorld(WorldContext->GetWorld());
#else
	return !IsClientWorld(nullptr);
#endif
}

static FProperty* VerseClassFPropertyFromFieldName(FVersePredictsNode Node, UVerseClass* Class, const FAnsiString& FieldName)
{
	check(Class);
	const FPredictsVarInfo* VarInfo = Class->FindPredictsVar(FieldName);
	if (VarInfo == nullptr)
	{
		/** A field native code registered to travel with the payload (IVersePredictsModule::RegisterNativeReplicatedField). */
		FProperty* NativeProp = GVersePredictsModule ? GVersePredictsModule->FindNativeReplicatedField(Class, FieldName) : nullptr;
		PREDICTS_DIE_UNLESS(NativeProp, "%s can't find FProperty for field `%hs` of class %s", *DebugStr(Node), *FieldName, *DebugStr(Class));
		return NativeProp;
	}
	FProperty* Prop = Class->FindPropertyByName(VarInfo->PropertyName);
	PREDICTS_DIE_UNLESS(Prop, "%s can't find FProperty for field `%hs` of class %s", *DebugStr(Node), *FieldName, *DebugStr(Class));
	return Prop;
}

void IVersePredictsModule::ServerOnPlayerJoined(APlayerController* PC)
{
	RETURN_UNLESS(IsRunnable(PC));
	Server()->OnPlayerJoined(PC);
}

bool IVersePredictsModule::ServerSentPayloadWithin(const APlayerController& Player, double Seconds) const
{
#if WITH_ENGINE
	return _Server != nullptr && _Server->_CachedRep.IsValid() && _Server->_CachedRep->ServerSentPayloadWithin(Player, Seconds);
#else // WITH_ENGINE
	return false;
#endif // WITH_ENGINE
}

void IVersePredictsModule::SetIsVkEditHook(TFunction<bool(UWorld*)>&& Hook)
{
	_IsVkEditHook = MoveTemp(Hook);
}

void IVersePredictsModule::SetShowClientScreenMessageHook(TFunction<void(UWorld*, const FString&)>&& Hook)
{
	_ShowClientScreenMessageHook = MoveTemp(Hook);
}

#if WITH_ENGINE
AVersePredictsClientConnection* IVersePredictsModule::FindCutOffClientConnection(const UWorld* World) const
{
	for (const auto& [NodeID, CutOff] : _CutOffClients)
	{
		AVersePredictsClientConnection* Connection = CutOff.Connection.Get();
		if (Connection && Connection->GetWorld() == World)
		{
			return Connection;
		}
	}
	return nullptr;
}
#endif

bool IVersePredictsModule::IsRunnable(const UObject* WorldContext) const
{
	RETURN_UNLESS(Verse::CVarPredictsEnabled.GetValueOnAnyThread(), false);

#if WITH_ENGINE
	if (!WorldContext)
	{
		return false;
	}

	UWorld* World = WorldContext->GetWorld();
	return World && World->IsGameWorld() && !IsBlockedForWorld(World);
#else
	return true;
#endif
}

bool IVersePredictsModule::DebugIsRunnable(const UObject* WorldContext) const
{
	return IsRunnable(WorldContext);
}

bool IVersePredictsModule::DebugIsNativeFieldRoot(const UObject* Obj) const
{
	if (_Server == nullptr)
	{
		return false;
	}
	const FVersePredictsID* ObjectCellID = _Server->Node.IDFromObject.Find(const_cast<UObject*>(Obj));
	return ObjectCellID != nullptr && _Server->NativeFieldRoots.Contains(*ObjectCellID);
}

bool IVersePredictsModule::DebugIsExtraRoot(const UObject* Obj) const
{
	return _Server != nullptr
		&& !_Server->ExtraRoots.IsEmpty()
		&& _Server->ExtraRoots.Contains(const_cast<UObject*>(Obj));
}

bool IVersePredictsModule::ClientIsStateInFlight(const UObject& Obj) const
{
#if WITH_ENGINE
	const FVersePredictsNode* Node = _NodeFromObject.Find(const_cast<UObject*>(&Obj));
	if (Node == nullptr || Node->IsServer())
	{
		return false;
	}
	FClientState* const* ClientSlot = _Clients.Nodes.Find(Node->Value);
	const FClientState* Client = ClientSlot ? *ClientSlot : nullptr;
	const AVersePredictsClientConnection* Connection = Client ? Client->Connection.Get() : nullptr;
	const FVersePredictsID* ObjectCellID = Client ? Client->Node.IDFromObject.Find(const_cast<UObject*>(&Obj)) : nullptr;
	return Connection != nullptr && ObjectCellID != nullptr && Connection->ClientIsObjectStateInFlight(*ObjectCellID);
#else
	return false;
#endif
}

void IVersePredictsModule::SetBlockedForWorld(const UWorld* World, bool bBlocked)
{
	check(IsInGameThread());
	RETURN_UNLESS(World);
	if (!bBlocked)
	{
		_BlockedWorlds.Remove(TWeakObjectPtr<const UWorld>(World));
		return;
	}

	bool bAlreadyBlocked = false;
	_BlockedWorlds.Add(TWeakObjectPtr<const UWorld>(World), &bAlreadyBlocked);
	if (!bAlreadyBlocked)
	{
		PREDICTS_LOG(Log, FVersePredictsNode::Server(), "<predicts> blocked for world %ls", *GetNameSafe(World));
	}
}

bool IVersePredictsModule::IsBlockedForWorld(const UWorld* World) const
{
	return World != nullptr && !_BlockedWorlds.IsEmpty() && _BlockedWorlds.Contains(TWeakObjectPtr<const UWorld>(World));
}

void IVersePredictsModule::ResetAllDataAndCallbacks()
{
	VersePredictsNet::ResetFieldLayouts();
	if (_Server)
	{
		PREDICTS_LOG(Verbose, FVersePredictsNode::Server(), "!!! ResetAllDataAndCallbacks");
		_Server->Reset();
		delete _Server;
		_Server = nullptr;
	}

	for (auto& [NodeID, ClientPtr] : _Clients.Nodes)
	{
		if (!ClientPtr)
		{
			continue;
		}
		PREDICTS_LOG(Verbose, FVersePredictsNode{NodeID}, "!!! ResetAllDataAndCallbacks");
		delete ClientPtr;
	}
	_Clients = {};
	_FuncRegListeners.Empty();
	_CutOffClients.Empty();
#if WITH_ENGINE
	_CountedServerCutOffs.Empty();
	_ServerClosedConnectionPlayers.Empty();
#endif
	_EndedClientFrameStats = {};

#if !WITH_ENGINE
	TestEnv::NodeID = FVersePredictsNode::Server();
	TestEnv::bUseReachabilityBasedReplication = false;
	DebugIsObjectRelevantForClient = {};
	DebugGetIrisHandle = {};
	TestEnv::bClientAborted = false;
	TestEnv::ClientExecutionTimeOverrideSeconds = -1.0;
	TestEnv::bCircuitBreakerWarnOnly = false;
#endif
}

void IVersePredictsModule::ResetClientExecutionBudgets()
{
	FClientFrameStats Frame = _EndedClientFrameStats;
	_EndedClientFrameStats = {};
	for (auto&& [NodeID, Client] : _Clients.Nodes)
	{
		if (Client)
		{
			Client->TakeFrameStats(Frame);
			Client->CircuitBreaker.ResetExecutionBudget();
		}
	}

	if (!_Clients.Nodes.IsEmpty() || Frame.bHasEndedClients)
	{
		// Recorded at the start of the next frame, so each value belongs to the frame before the one it is logged in.
		CSV_CUSTOM_STAT(VersePredicts, ClientExecutionMs, static_cast<float>(Frame.ExecutionMs), ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT(VersePredicts, ClientBytesReceived, static_cast<int32>(Frame.BytesReceived), ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT(VersePredicts, ClientInvokes, static_cast<int32>(Frame.Invokes), ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT(VersePredicts, ClientOverBudgetFrames, Frame.OverBudgetClients, ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT(VersePredicts, ClientBreakerTrips, static_cast<int32>(Frame.Trips), ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT(VersePredicts, ClientBreakerLevel, static_cast<float>(Frame.BreakerLevel), ECsvCustomStatOp::Set);
		TRACE_COUNTER_SET(VersePredictsClientExecutionMs, Frame.ExecutionMs);
		TRACE_COUNTER_SET(VersePredictsClientBytesReceived, Frame.BytesReceived);
		TRACE_COUNTER_SET(VersePredictsClientInvokes, Frame.Invokes);
		TRACE_COUNTER_SET(VersePredictsClientOverBudgetFrames, Frame.OverBudgetClients);
		TRACE_COUNTER_SET(VersePredictsClientBreakerTrips, Frame.Trips);
		TRACE_COUNTER_SET(VersePredictsClientBreakerLevel, Frame.BreakerLevel);
	}
}

#if !WITH_ENGINE || (WITH_EDITOR && WITH_AUTOMATION_WORKER)
FScopedPredictsDebugFrame::FScopedPredictsDebugFrame()
{
	VersePredicts().ResetClientExecutionBudgets();
}
#endif

void IVersePredictsModule::StartupModule()
{
#if WITH_VERSE_VM
	Verse::FPredictsMutation::SetFieldChangedHandler([this](UObject* Object, const FAnsiString& FieldName)
	{
		if (Verse::CVarPredictsEnabled.GetValueOnAnyThread() && _Server)
		{
			_Server->MarkObjectFieldDirty(Object, FieldName);
		}
	});
#endif
	ResetAllDataAndCallbacks();
	verse::FPredictsContextDelegates::IsRunnable.BindLambda(
		[this](const UObject* WorldContext) { return IsRunnable(WorldContext); });
	verse::FPredictsContextDelegates::CanClientExecute.BindLambda([this](FVersePredictsNode Node)
	{
		const FClientState* Client = FindClient(Node);
		return Client && !Client->CircuitBreaker.IsTripped();
	});
	verse::FPredictsContextDelegates::EndClientExecution.BindLambda([this](FVersePredictsNode Node, double ElapsedExecutionSeconds)
	{
		if (FClientState* Client = FindClient(Node))
		{
#if !WITH_ENGINE
			if (TestEnv::ClientExecutionTimeOverrideSeconds >= 0.0)
			{
				ElapsedExecutionSeconds = TestEnv::ClientExecutionTimeOverrideSeconds;
			}
#endif
			Client->CircuitBreaker.EndExecution(ElapsedExecutionSeconds);
		}
	});
	verse::FPredictsContextDelegates::OnClientExecutionStalled.BindLambda([this](FVersePredictsNode Node)
	{
		FClientState* Client = FindClient(Node);
		return Client && Client->OnExecutionStall();
	});
	verse::FPredictsContextDelegates::IsClientCircuitBreakerTripped.BindLambda([this](const UWorld* World)
	{
#if WITH_ENGINE
		for (auto&& [NodeID, Client] : _Clients.Nodes)
		{
			const UObject* WorldContext = Client ? Client->WorldContext.Get() : nullptr;
			if (WorldContext && WorldContext->GetWorld() == World && Client->IsCircuitBreakerTrippedOrAwaitingResync())
			{
				return true;
			}
		}
		return FindCutOffClientConnection(World) != nullptr;
#else
		return false;
#endif
	});
	verse::FPredictsContextDelegates::GetClientCircuitBreakerState.BindLambda([this](const UWorld* World, verse::FClientCircuitBreakerState& OutState)
	{
#if WITH_ENGINE
		for (auto&& [NodeID, Client] : _Clients.Nodes)
		{
			const UObject* WorldContext = Client ? Client->WorldContext.Get() : nullptr;
			if (WorldContext && WorldContext->GetWorld() == World)
			{
				Client->CircuitBreaker.GetState(OutState);
				return true;
			}
		}
		if (FindCutOffClientConnection(World))
		{
			OutState = verse::FClientCircuitBreakerState{};
			OutState.bTripped = true;
			return true;
		}
#endif
		return false;
	});
	verse::FPredictsContextDelegates::ServerMarkObjectFieldDirty.BindLambda([this](const UWorld* World, UObject* Obj, const FAnsiString& FieldName)
	{
		ServerMarkObjectFieldDirty(World, Obj, FieldName);
	});
	verse::FPredictsContextDelegates::ClientShouldAbortOnAccessOf.BindRaw(this, &IVersePredictsModule::ClientShouldAbortOnAccessOf);
	verse::FPredictsContextDelegates::ClientAbortCurrentPredictsContext.BindRaw(this, &IVersePredictsModule::ClientAbortCurrentPredictsContext);
	_ClientExecutionOnBeginFrameCallbackHandle = FCoreDelegates::OnBeginFrame.AddRaw(this, &IVersePredictsModule::ResetClientExecutionBudgets);

#if !WITH_ENGINE
	TestEnv::TestingModule(); // to init various testing module state
#endif

	_PostGCDelegateHandle = FCoreUObjectDelegates::GetPostGarbageCollect().AddLambda([this]
	{
		check(IsInGameThread());
		VersePredictsNet::PruneFieldLayouts();
		RETURN_UNLESS(_Server);
		_Server->bGCRan = true;
		if (_Server->_CachedRep)
		{
			_Server->_CachedRep->MarkDirty();
		}
	});

	// Each client drops what was destroyed since the last collection here, before the collector asks it for references.
	// Dismounts are batched so thousands of them cost one pass over the bound objects.
	_PreGCDelegateHandle = FCoreUObjectDelegates::GetPreGarbageCollectDelegate().AddLambda([this]
	{
		check(IsInGameThread());
		RETURN_UNLESS(!IsEngineExitRequested());
		const TSet<FName> DismountedMountPoints = MoveTemp(_DismountedMountPoints);
		for (auto& [NodeID, ClientPtr] : _Clients.Nodes)
		{
			if (ClientPtr)
			{
				ClientPtr->RemoveDestroyedBindings(DismountedMountPoints);
			}
		}
	});

	_ContentPathDismountedHandle = FPackageName::OnContentPathDismounted().AddLambda([this](const FString& AssetPath, const FString&)
	{
		check(IsInGameThread());
		_DismountedMountPoints.Add(FName(FPathViews::GetMountPointNameFromPath(AssetPath)));
	});

	// A remount before the next GC brings back live objects under the same name
	_ContentPathMountedHandle = FPackageName::OnContentPathMounted().AddLambda([this](const FString& AssetPath, const FString&)
	{
		check(IsInGameThread());
		_DismountedMountPoints.Remove(FName(FPathViews::GetMountPointNameFromPath(AssetPath), FNAME_Find));
	});

#if WITH_ENGINE
	/** A block lasts for its world's life: the entry goes as the world is cleaned up. */
	_WorldPostActorTickHandle = FWorldDelegates::OnWorldPostActorTick.AddLambda([](UWorld* World, ELevelTick /*TickType*/, float /*DeltaSeconds*/)
	{
		if (World && World->GetNetMode() != NM_Client && World->GetNetMode() != NM_Standalone)
		{
			if (FVersePredictsReplication* Rep = PredictsHooks::GetServerReplication())
			{
				Rep->ServerTickConnections(World);
			}
		}
	});

	_WorldCleanupHandle = FWorldDelegates::OnWorldCleanup.AddLambda([this](UWorld* World, bool /*bSessionEnded*/, bool /*bCleanupResources*/)
	{
		check(IsInGameThread());
		_BlockedWorlds.Remove(TWeakObjectPtr<const UWorld>(World));
	});
#endif
}

void IVersePredictsModule::ShutdownModule()
{
#if WITH_VERSE_VM
	Verse::FPredictsMutation::SetFieldChangedHandler(nullptr);
#endif
	verse::FPredictsContextDelegates::IsRunnable.Unbind();
	verse::FPredictsContextDelegates::CanClientExecute.Unbind();
	verse::FPredictsContextDelegates::EndClientExecution.Unbind();
	verse::FPredictsContextDelegates::OnClientExecutionStalled.Unbind();
	verse::FPredictsContextDelegates::IsClientCircuitBreakerTripped.Unbind();
	verse::FPredictsContextDelegates::GetClientCircuitBreakerState.Unbind();
	verse::FPredictsContextDelegates::ServerMarkObjectFieldDirty.Unbind();
	verse::FPredictsContextDelegates::ClientShouldAbortOnAccessOf.Unbind();
	verse::FPredictsContextDelegates::ClientAbortCurrentPredictsContext.Unbind();
	FCoreDelegates::OnBeginFrame.Remove(_ClientExecutionOnBeginFrameCallbackHandle);
	GVersePredictsModule = nullptr;
	_IsVkEditHook = {};
	_ShowClientScreenMessageHook = {};
	ResetAllDataAndCallbacks();
	FCoreUObjectDelegates::GetPostGarbageCollect().Remove(_PostGCDelegateHandle);
	FCoreUObjectDelegates::GetPreGarbageCollectDelegate().Remove(_PreGCDelegateHandle);
	FPackageName::OnContentPathMounted().Remove(_ContentPathMountedHandle);
	FPackageName::OnContentPathDismounted().Remove(_ContentPathDismountedHandle);
	_DismountedMountPoints.Reset();
#if WITH_ENGINE
	FWorldDelegates::OnWorldCleanup.Remove(_WorldCleanupHandle);
	FWorldDelegates::OnWorldPostActorTick.Remove(_WorldPostActorTickHandle);
#endif
	_BlockedWorlds.Reset();
}

IVersePredictsModule& IVersePredictsModule::Get()
{
	if (GVersePredictsModule)
	{
		return *GVersePredictsModule;
	}
	UE_AUTORTFM_OPEN{
		GVersePredictsModule = &FModuleManager::LoadModuleChecked<IVersePredictsModule>(TEXT("VersePredicts"));
	};
	return *GVersePredictsModule;
}

FVersePredictsTimer IVersePredictsModule::ClientSetTimer(
	FVersePredictsNode Node, float SecondsBeforeFire, TFunction<void()> Func)
{
	ENSURE_OR_RETURN(Node.IsClient(), {});

	FClientState* ClientState = FindClient(Node);
	RETURN_UNLESS(ClientState, {});
	RETURN_UNLESS(IsRunnable(ClientState->WorldContext.Get()), {});

	return ClientState->SetTimer(SecondsBeforeFire, ::MoveTemp(Func));
}

FVersePredictsTimer IVersePredictsModule::ClientStartConfirmationTimer(
	TWeakObjectPtr<UObject> Scope, TFunction<void()> Func)
{
	FVersePredictsNode* Node = _NodeFromObject.Find(Scope);
	if (!Node)
	{
		return {};
	}

	return GetOrCreateClient(*Node)->StartConfirmationTimer(::MoveTemp(Scope), ::MoveTemp(Func));
}

void IVersePredictsModule::ClientCancelTimer(FVersePredictsTimer& Timer)
{
	if (!Timer.Node.IsValid())
	{
		return;
	}
	if (!Timer.Node.IsClient())
	{
		PREDICTS_LOG(Warning, Timer.Node, "ignoring attempt to cancel a timer with a non-client Node");
		return;
	}

	FClientState* Client = _Clients.Get(Timer.Node);

	if (!Client)
	{
		PREDICTS_LOG(Warning, Timer.Node, "ignoring attempt to cancel a timer without a valid client state");
		return;
	}

	Client->Node.CancelTimer(Timer);
}

bool IVersePredictsModule::ClientShouldAbortOnAccessOf(const UObject* Obj)
{
	if (!Verse::CVarPredictsEnabled.GetValueOnAnyThread())
	{
		return false;
	}
	const FVersePredictsNode Node = verse::GetTLSPredictsClientContextNodeID();
	if (!Node.IsClient())
	{
		return false;
	}

	FClientState* Client = _Clients.Get(Node);
	if (!Client)
	{
		return false;
	}

	return Client->ShouldAbortOnAccessOf(Obj);
}


void IVersePredictsModule::ClientResetCircuitBreaker()
{
	for (auto&& [NodeID, ClientPtr] : _Clients.Nodes)
	{
#if WITH_ENGINE
		// The server decides whether it replicates to the client again, also for a trip whose cut-off is still on its way: its re-arm restarts the
		// client's sync, and a trip it didn't act on comes back as Client_ResetCircuitBreaker.
		AVersePredictsClientConnection* Conn = ClientPtr ? ClientPtr->Connection.Get() : nullptr;
		if (Conn && (Conn->IsServerCutOff() || ClientPtr->bTripReportedToServer))
		{
			Conn->Server_RequestCircuitBreakerReset();
			continue;
		}
#endif
		if (ClientPtr)
		{
			ClientPtr->ResetOwnCircuitBreaker();
		}
	}
#if WITH_ENGINE
	for (const auto& [NodeID, CutOff] : _CutOffClients)
	{
		AVersePredictsClientConnection* Connection = CutOff.Connection.Get();
		if (Connection && Connection->IsServerCutOff())
		{
			Connection->Server_RequestCircuitBreakerReset();
		}
	}
#endif
}

FVersePredictsClientStats IVersePredictsModule::ConsumeLocalClientStats()
{
	FVersePredictsClientStats Result;
	for (TPair<int32, FClientState*>& Pair : _Clients.Nodes)
	{
		if (FClientState* Client = Pair.Value)
		{
			Result.Accumulate(Client->Stats);
			Client->Stats = FVersePredictsClientStats{};
			Client->RebaseFrameStats();
		}
	}
	for (auto& [NodeID, CutOff] : _CutOffClients)
	{
		Result.Accumulate(CutOff.Stats);
		CutOff.Stats = FVersePredictsClientStats{};
	}
	return Result;
}

FVersePredictsClientStats IVersePredictsModule::PeekLocalClientStats() const
{
	check(IsInGameThread());
	FVersePredictsClientStats Result;
	for (const TPair<int32, FClientState*>& Pair : _Clients.Nodes)
	{
		if (const FClientState* Client = Pair.Value)
		{
			Result.Accumulate(Client->Stats);
		}
	}
	for (const TPair<int32, FCutOffClient>& CutOff : _CutOffClients)
	{
		Result.Accumulate(CutOff.Value.Stats);
	}
	return Result;
}

FVersePredictsServerStats IVersePredictsModule::PeekServerStats() const
{
	check(IsInGameThread());
	return ReadServerStats();
}

FVersePredictsServerStats IVersePredictsModule::ReadServerStats() const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(IVersePredictsModule::ReadServerStats);
	if (_Server == nullptr)
	{
		return FVersePredictsServerStats{};
	}
	FVersePredictsServerStats Stats = _Server->Stats;
	/** Each class holds only the declarations it owns, and only the concrete classes of registered objects are in the table, so walk the hierarchy and count a shared base once. */
	TSet<const UVerseClass*> CountedClasses;
	for (const VersePredictsNet::TCellTable<FPredictsCell>::FKindEntry Entry : _Server->Node.Cells.OfKind(EPredictsKind::Class))
	{
		if (const UVerseClass* VerseClass = Cast<UVerseClass>(Entry.Value.Class.Ptr.Get()))
		{
			VerseClass->ForEachClassInHierarchy([&CountedClasses, &Stats](const UVerseClass* Class)
			{
				bool bAlreadyCounted = false;
				CountedClasses.Add(Class, &bAlreadyCounted);
				if (!bAlreadyCounted)
				{
					Stats.NumPredictsFunctionsLoaded += Class->PredictsFunctionNames.Num();
					/** An <override> is listed on the overriding class but resolves to the property its declaring superclass owns. */
					for (const TPair<FAnsiString, FPredictsVarInfo>& Var : Class->PredictsVars)
					{
						const FProperty* Property = Class->FindPropertyByName(Var.Value.PropertyName);
						Stats.NumPredictsVarsLoaded += (Property != nullptr && Property->GetOwnerStruct() == Class) ? 1 : 0;
					}
				}
				return true;
			});
		}
	}
	return Stats;
}

void IVersePredictsModule::ClientAbortCurrentPredictsContext()
{
	check(Verse::CVarPredictsEnabled.GetValueOnAnyThread());
	check(!AutoRTFM::IsTransactional());

	const FVersePredictsNode Node = verse::GetTLSPredictsClientContextNodeID();
	check(Node.IsClient());

	FClientState* Client = _Clients.Get(Node);
	check(Client);

	Client->AbortCurrentContext();
}

FVersePredictsID IVersePredictsModule::ServerRegisterPredictsFuncInternal(const UWorld* World, UObject* Context, FVerseFunction Function)
{
	RETURN_UNLESS(IsRunnable(World), {});
	if (!IsServerWorld(World))
	{
		if (UE_LOG_ACTIVE(LogVersePredicts, Verbose))
		{
			FName FuncName;
			if (Function.IsValid())
			{
#if WITH_VERSE_BPVM
				FuncName = Function.CoercedOriginalFunctionName();
#else
				FuncName = Function.GetUFunctionName();
#endif
			}
			UE_LOGF(LogVersePredicts, Verbose, "ServerRegisterPredictsFunc: %ls is not in a server world; function %ls is not registered", *DebugStr(Context), *FuncName.ToString());
		}
		return {};
	}
	return Server()->RegisterPredictsFunc(Context, ::MoveTemp(Function));
}

void IVersePredictsModule::ServerUnregisterPredictsFunc(FVersePredictsID FuncID)
{
	RETURN_UNLESS(Verse::CVarPredictsEnabled.GetValueOnAnyThread());
	ENSURE_OR_RETURN(!verse::GetTLSPredictsClientContextNodeID().IsClient());
	// Only the server allocates function IDs, so FuncID identifies its owner whatever GWorld is.
	RETURN_UNLESS(_Server);

	_Server->UnregisterPredictsFunc(FuncID);
}

void IVersePredictsModule::ClientForEachPredictsFuncInContext(
	FVersePredictsNode Node, FVersePredictsID Context, TFunctionRef<void(UObject* SelfObject)> LoopBody)
{
	if (Node.IsClient() && Context.IsValid())
	{
		FClientState* ClientState = FindClient(Node);
		RETURN_UNLESS(ClientState);
		RETURN_UNLESS(IsRunnable(ClientState->WorldContext.Get()));
		ClientState->ForEachPredictsFuncInContext(Context, LoopBody);
	}
}

template <typename ArgumentType, typename ShouldInvokeType>
bool IVersePredictsModule::ClientInvokePredictsFuncs(const UObject* ContextObject, const ArgumentType& Argument, ShouldInvokeType&& ShouldInvoke)
{
	RETURN_UNLESS(Verse::CVarPredictsEnabled.GetValueOnAnyThread(), false);
	const FVersePredictsNode* Node = ContextObject ? _NodeFromObject.Find(ContextObject) : nullptr;
	if (!Node || !Node->IsClient())
	{
		return false;
	}
	FClientState* ClientState = FindClient(*Node);
	const FVersePredictsID* Context = ClientState ? ClientState->Node.IDFromObject.Find(ContextObject) : nullptr;
	if (!Context || !Context->IsValid())
	{
		return false;
	}
#if WITH_VERSE_BPVM
	if (IsRunnable(ClientState->WorldContext.Get()))
	{
		if (TArray<FPredictsCall>* Calls = ClientState->CallsByContext.Find(*Context))
		{
			ClientState->InvokeCalls(*Calls, Argument, ShouldInvoke);
		}
	}
	return true;
#else
	PREDICTS_DIE("ClientInvokePredictsFuncsInContext is not implemented on VerseVM clients.");
	return false;
#endif
}

bool IVersePredictsModule::ClientInvokePredictsFuncsInContext(const UObject* ContextObject, const FVerseValue& Argument)
{
	return ClientInvokePredictsFuncs(ContextObject, Argument, [](UObject*) { return true; });
}

bool IVersePredictsModule::ClientInvokePredictsFuncsInContext(
	const UObject* ContextObject,
	double Argument,
	TFunctionRef<bool(UObject* SelfObject)> ShouldInvoke)
{
	return ClientInvokePredictsFuncs(ContextObject, Argument, ShouldInvoke);
}

int32 IVersePredictsModule::ClientNumPredictsFuncsInContext(FVersePredictsNode Node, FVersePredictsID Context)
{
	if (Node.IsClient() && Context.IsValid())
	{
		FClientState* ClientState = FindClient(Node);
		RETURN_UNLESS(ClientState, 0);
		RETURN_UNLESS(IsRunnable(ClientState->WorldContext.Get()), 0);
		return ClientState->NumPredictsFuncsInContext(Context);
	}
	return 0;
}

FDelegateHandle IVersePredictsModule::ClientAddPredictsFuncRegistrationListener(
	UObject* ContextObject, FClientOnPredictsFuncRegistered Delegate)
{
	RETURN_UNLESS(Verse::CVarPredictsEnabled.GetValueOnAnyThread(), {});
	FVersePredictsNode* Node = _NodeFromObject.Find(ContextObject);
	checkf(Node && Node->IsClient(),
		TEXT("ContextObject %s not registered on any client; must be called after (or from within) ClientSetObjectID"),
		*DebugStr(ContextObject));
	FClientState* ClientState = GetOrCreateClient(*Node);
	RETURN_UNLESS(IsRunnable(ClientState->WorldContext.Get()), {});
	FVersePredictsID ContextID = ClientState->Node.IDFromObject.FindChecked(ContextObject);
	FFuncRegListenerDelegate& Entry = _FuncRegListeners.FindOrAdd(Node->Value).FindOrAdd(ContextID);
	return Entry.Add(::MoveTemp(Delegate));
}

void IVersePredictsModule::ClientRemovePredictsFuncRegistrationListener(
	UObject* ContextObject, FDelegateHandle Handle)
{
	RETURN_UNLESS(Verse::CVarPredictsEnabled.GetValueOnAnyThread());
	FVersePredictsNode* Node = _NodeFromObject.Find(ContextObject);
	if (!Node)
	{
		// A cut-off node keeps its listeners, but knows ContextObject again only once the resync after its re-arm brings it back.
		for (auto& [NodeID, Listeners] : _FuncRegListeners)
		{
			for (auto It = Listeners.CreateIterator(); It; ++It)
			{
				if (It->Value.Remove(Handle))
				{
					if (!It->Value.IsBound())
					{
						It.RemoveCurrent();
					}
					return;
				}
			}
		}
		return;
	}
	checkf(Node->IsClient(), TEXT("ContextObject %s is the server's, not a client's"), *DebugStr(ContextObject));
	FClientState* ClientState = GetOrCreateClient(*Node);
	RETURN_UNLESS(IsRunnable(ClientState->WorldContext.Get()));
	FVersePredictsID ContextID = ClientState->Node.IDFromObject.FindChecked(ContextObject);
	TMap<FVersePredictsID, FFuncRegListenerDelegate>* Listeners = _FuncRegListeners.Find(Node->Value);
	FFuncRegListenerDelegate* Entry = Listeners ? Listeners->Find(ContextID) : nullptr;
	if (!Entry)
	{
		return;
	}
	Entry->Remove(Handle);
	if (!Entry->IsBound())
	{
		Listeners->Remove(ContextID);
	}
}

bool IVersePredictsModule::DebugClientTryInvokeFunc(FVersePredictsID FuncID)
{
#if WITH_ENGINE
	unimplemented();
	return false;
#elif WITH_VERSE_BPVM
	const FVersePredictsNode Node = FVersePredictsNode{TestEnv::NodeID};

	RETURN_UNLESS(IsRunnable(nullptr), false);
	ENSURE_OR_RETURN(Node.IsClient(), false);

	return GetOrCreateClient(Node)->DebugTryInvokeFunc(FuncID);
#else
	PREDICTS_DIE("DebugClientTryInvokeFunc is not implemented on VerseVM clients.");
	return false;
#endif
}

double PredictsHooks::ClientExecutionTimeRemaining(FVersePredictsNode ClientNode)
{
	const IVersePredictsModule::FClientState* Client = GVersePredictsModule ? GVersePredictsModule->FindClient(ClientNode) : nullptr;
	return Client ? Client->CircuitBreaker.RemainingExecutionTime() : 0.0;
}

FVersePredictsID IVersePredictsModule::ServerRegisterObject(const UWorld* World, UObject* Obj)
{
	RETURN_UNLESS(IsRunnable(World), {});
	RETURN_UNLESS(IsServerWorld(World), {});
	return Server()->RegisterObject(Obj);
}

void IVersePredictsModule::ServerUnregisterObject(UObject* Obj)
{
	// Only the server registers objects for clients, so finding Obj among its cells says Obj is the server's, in a world or out of one.
	RETURN_UNLESS(_Server);

	_Server->UnregisterObject(Obj);
}

bool IVersePredictsModule::IsObjectRegistered(const UObject* Obj)
{
	RETURN_UNLESS(Verse::CVarPredictsEnabled.GetValueOnAnyThread(), false);
	FVersePredictsNode* Node = _NodeFromObject.Find(Obj);
	if (!Node)
	{
		return false;
	}
	FNodeState* State = FindNodeState(*Node);
	return State && nullptr != State->IDFromObject.Find(Obj);
}

bool IVersePredictsModule::IsClientObject(const UObject* Obj)
{
	RETURN_UNLESS(Verse::CVarPredictsEnabled.GetValueOnAnyThread(), false);
	FVersePredictsNode* Node = _NodeFromObject.Find(Obj);
	if (!Node || !Node->IsClient())
	{
		return false;
	}
	FNodeState* State = FindNodeState(*Node);
	return State && nullptr != State->IDFromObject.Find(Obj);
}

bool IVersePredictsModule::IsBoundClientObjectUsable(const UObject* Obj)
{
	check(IsInGameThread());
	if (!Verse::CVarPredictsEnabled.GetValueOnAnyThread() || !Obj)
	{
		return false;
	}

	const FVersePredictsNode* Node = _NodeFromObject.Find(Obj);
	FClientState* Client = Node && Node->IsClient() ? FindClient(*Node) : nullptr;
	const FVersePredictsID* ObjectCellID = Client ? Client->Node.IDFromObject.Find(Obj) : nullptr;
	return ObjectCellID && Client->IsBoundObjectUsable(Obj, *ObjectCellID);
}

UObject* IVersePredictsModule::DebugFindObjectWithID(FVersePredictsID SelfID)
{
#if WITH_ENGINE
	unimplemented();
	return nullptr;
#else
	return NodeState(FVersePredictsNode{TestEnv::NodeID}).FindObjectWithID(SelfID);
#endif
}

UClass* IVersePredictsModule::DebugClientTryLoadClass(const FString& ClassPath, int32* OutPendingLoadCount)
{
#if WITH_ENGINE
	unimplemented();
	return nullptr;
#else
	FClientState* ClientState = GetOrCreateClient(FVersePredictsNode{TestEnv::NodeID});
	UClass* Class = ClientState->TryLoadClass(ClassPath);
	if (OutPendingLoadCount)
	{
		*OutPendingLoadCount = ClientState->ClassLoadState->PendingPackageClassPaths.Num();
	}
	return Class;
#endif
}

void IVersePredictsModule::DebugClientCompleteClassPackageLoad(const FString& ClassPath)
{
#if WITH_ENGINE
	unimplemented();
#else
	FClientState* ClientState = GetOrCreateClient(FVersePredictsNode{TestEnv::NodeID});
	const FSoftObjectPath ClassObjectPath{ClassPath};
	const FName PackageName{ClassObjectPath.GetLongPackageFName()};
	ClientState->ClassLoadState->PendingPackageClassPaths.FindOrAdd(PackageName).Add(ClassObjectPath);
	MakeClassPackageLoadDelegate(ClientState->ClassLoadState, PackageName).Execute(PackageName, nullptr, EAsyncLoadingResult::Succeeded);
#endif
}

#if WITH_ENGINE && WITH_EDITOR && WITH_AUTOMATION_WORKER
void IVersePredictsModule::DebugStallClientClassLoads(const FString& ClassPath)
{
	FSoftObjectPath ClassObjectPath{ClassPath};
	ClassObjectPath.FixupCoreRedirects();
	ClassLoadStall::StalledClassPaths.Add(ClassObjectPath);
}

int32 IVersePredictsModule::DebugNumStalledClientClassLoads() const
{
	return Algo::CountIf(ClassLoadStall::HeldPackageLoads, [](const TPair<TWeakPtr<FClassLoadState>, FName>& Held) { return Held.Key.IsValid(); });
}

void IVersePredictsModule::DebugReleaseStalledClientClassLoads()
{
	ClassLoadStall::StalledClassPaths.Empty();
	TArray<TPair<TWeakPtr<FClassLoadState>, FName>> HeldPackageLoads = MoveTemp(ClassLoadStall::HeldPackageLoads);
	for (const TPair<TWeakPtr<FClassLoadState>, FName>& Held : HeldPackageLoads)
	{
		if (TSharedPtr<FClassLoadState> ClassLoadState = Held.Key.Pin())
		{
			MakeClassPackageLoadDelegate(ClassLoadState.ToSharedRef(), Held.Value).Execute(Held.Value, nullptr, EAsyncLoadingResult::Succeeded);
		}
	}
}

AVersePredictsClientConnection* IVersePredictsModule::DebugFindClientConnection(const UWorld* ClientWorld) const
{
	for (const auto& [NodeID, Client] : _Clients.Nodes)
	{
		const UObject* WorldContext = Client ? Client->WorldContext.Get() : nullptr;
		AVersePredictsClientConnection* Connection = Client ? Client->Connection.Get() : nullptr;
		if (Connection && WorldContext && WorldContext->GetWorld() == ClientWorld)
		{
			return Connection;
		}
	}
	return FindCutOffClientConnection(ClientWorld);
}

int64 IVersePredictsModule::DebugGetClientServerCutOffCount(const UWorld* ClientWorld) const
{
	const AVersePredictsClientConnection* Connection = DebugFindClientConnection(ClientWorld);
	return Connection ? static_cast<int64>(Connection->GetServerCutOffCount()) : -1;
}

bool IVersePredictsModule::DebugClientReportCircuitBreakerTrip(const UWorld* ClientWorld, uint8 Reason)
{
	AVersePredictsClientConnection* Connection = DebugFindClientConnection(ClientWorld);
	if (Connection)
	{
		Connection->Server_OnCircuitBreakerTripped(Reason);
	}
	return Connection != nullptr;
}

bool IVersePredictsModule::DebugClientRequestCircuitBreakerReset(const UWorld* ClientWorld)
{
	AVersePredictsClientConnection* Connection = DebugFindClientConnection(ClientWorld);
	if (Connection)
	{
		Connection->Server_RequestCircuitBreakerReset();
	}
	return Connection != nullptr;
}

int32 IVersePredictsModule::DebugNumCutOffClients(const UWorld* ClientWorld) const
{
	return Algo::CountIf(_CutOffClients, [ClientWorld](const TPair<int32, FCutOffClient>& CutOff)
	{
		const AVersePredictsClientConnection* Connection = CutOff.Value.Connection.Get();
		return Connection && Connection->GetWorld() == ClientWorld;
	});
}

bool IVersePredictsModule::DebugClientReceiveServerPacket(const UWorld* ClientWorld, const TArray<uint8>& Packet)
{
	AVersePredictsClientConnection* Connection = DebugFindClientConnection(ClientWorld);
	if (Connection)
	{
		Connection->Client_ReceiveDataFromServer(Packet);
	}
	return Connection != nullptr;
}

bool IVersePredictsModule::DebugClientHasPendingMissingHeaderForObject(const UWorld* ClientWorld, FVersePredictsID ServerObjectCellID) const
{
	if (!ClientWorld || !ServerObjectCellID.IsValid() || ServerObjectCellID.Kind() != EPredictsKind::Object)
	{
		return false;
	}

	const FVersePredictsID ExpectedHeaderID = HeaderCellIDFrom(ServerObjectCellID);
	for (const auto& [NodeID, Client] : _Clients.Nodes)
	{
		const UObject* WorldContext = Client ? Client->WorldContext.Get() : nullptr;
		if (!WorldContext || WorldContext->GetWorld() != ClientWorld)
		{
			continue;
		}

		for (int32 HeaderIndex : Client->PendingUpdate.MissingHeaders)
		{
			if (Client->PendingUpdate.Headers.IsValidIndex(HeaderIndex)
				&& Client->PendingUpdate.Headers[HeaderIndex].HeaderCellID == ExpectedHeaderID)
			{
				return true;
			}
		}
	}
	return false;
}
#endif

UClass* IVersePredictsModule::DebugClientTryLoadClassInWorld(const UWorld* ClientWorld, const FString& ClassPath)
{
#if WITH_ENGINE
	for (auto& [NodeID, ClientState] : _Clients.Nodes)
	{
		const UObject* Context = ClientState ? ClientState->WorldContext.Get() : nullptr;
		if (Context && Context->GetWorld() == ClientWorld && ClientState->IsConnectionContextValid())
		{
			return ClientState->TryLoadClass(ClassPath);
		}
	}
	return nullptr;
#else
	unimplemented();
	return nullptr;
#endif
}

#if !WITH_ENGINE
static void FlushPendingPredictsWrites()
{
#if WITH_VERSE_VM
	AutoRTFM::Open([] { Verse::FPredictsMutation::FlushPendingWrites(); });
#endif
}
#endif

void IVersePredictsModule::DebugCallAfterDelay(FVersePredictsNode NodeID, float Delay, TFunction<void()> Func)
{
	NodeState(NodeID).CallAfterDelay(Delay, MoveTemp(Func));
}

bool IVersePredictsModule::DebugCallPendingTickFunctions()
{
#if WITH_ENGINE
	unimplemented();
	return false;
#else
	FlushPendingPredictsWrites();
	return NodeState(FVersePredictsNode{TestEnv::NodeID}).RunPendingTickThunks();
#endif
}

void IVersePredictsModule::DebugClientMarkConnectionStale()
{
#if WITH_ENGINE
	unimplemented();
#else
	FClientState* ClientState = GetOrCreateClient(FVersePredictsNode{TestEnv::NodeID});
	AVersePredictsClientConnection* Connection = ClientState->Connection.Get();
	check(Connection);
	Connection->MarkStale();
#endif
}

#if !WITH_ENGINE
void IVersePredictsModule::DebugClientReceiveInvalidPacket()
{
	FClientState* ClientState = GetOrCreateClient(FVersePredictsNode{TestEnv::NodeID});
	AVersePredictsClientConnection* Connection = ClientState->Connection.Get();
	check(Connection);
	Connection->Client_ReceiveDataFromServer_Implementation({});
}
#endif

void IVersePredictsModule::DebugClientAssertNoStagedFields(FVersePredictsNode ClientNode, bool bExpectPendingPayload)
{
#if WITH_ENGINE
	unimplemented();
#else
	FClientState* ClientState = FindClient(ClientNode);
	check(ClientState);
	AVersePredictsClientConnection* Connection = ClientState->Connection.Get();
	check(Connection);
	Connection->DebugAssertNoStagedFields(bExpectPendingPayload);
#endif
}

bool IVersePredictsModule::DebugServerIsKnownClient(int32 NodeID)
{
	return Server()->Rep()->IsKnownClientConnection(FVersePredictsNode{NodeID});
}

void IVersePredictsModule::DebugRemoveClientWithID(int32 NodeID)
{
	Server()->Rep()->GetClientPlayer(FVersePredictsNode{NodeID})->MarkAsGarbage();
}

bool IVersePredictsModule::DebugServerIsObjectFieldDirty(UObject* Obj, const FAnsiString& FieldName)
{
#if !WITH_ENGINE
	FlushPendingPredictsWrites();
#endif

	FServerState* ServerState = Server();
	const FVersePredictsID* ObjectCellID = ServerState->Node.IDFromObject.Find(Obj);
	const TMap<FAnsiString, VersePredictsNet::FNodeSet>* Fields = ObjectCellID ? ServerState->DirtyCells.DirtyFields.Find(*ObjectCellID) : nullptr;
	const VersePredictsNet::FNodeSet* Nodes = Fields ? Fields->Find(FieldName) : nullptr;
	return Nodes && !Nodes->IsEmpty();
}

FVersePredictsID IVersePredictsModule::ObjectIdOf(const UObject* Obj, FVersePredictsNode* OutNode)
{
	if (OutNode)
	{
		*OutNode = FVersePredictsNode{};
	}

	RETURN_UNLESS(Verse::CVarPredictsEnabled.GetValueOnAnyThread(), {});
	const FVersePredictsNode* Node{_NodeFromObject.Find(Obj)};
	if (!Node)
	{
		return {};
	}

	if (OutNode)
	{
		*OutNode = *Node;
	}
	const FNodeState* State{};
	if (Node->IsServer())
	{
		State = _Server ? &_Server->Node : nullptr;
	}
	else if (FClientState* const* ClientSlot{_Clients.Nodes.Find(Node->Value)}; ClientSlot && *ClientSlot)
	{
		State = &(*ClientSlot)->Node;
	}
	if (!State)
	{
		return {};
	}

	const FVersePredictsID* ObjectID{State->IDFromObject.Find(Obj)};
	return ObjectID ? *ObjectID : FVersePredictsID{};
}

void IVersePredictsModule::ServerAddEventTriggers(const UWorld* World, UObject* Root, std::initializer_list<UObject*> Events)
{
	RETURN_UNLESS(IsRunnable(World));
	RETURN_UNLESS(IsServerWorld(World));
	Server()->AddEventTriggers(Root, Events);
}

void IVersePredictsModule::ServerMarkObjectFieldDirty(const UWorld* World, UObject* Obj, const verse::string& FieldName)
{
#if WITH_ENGINE
	// A client game world never marks a field dirty: the checks below always end at IsServerWorld for it. Every <predicts>
	// var read on a client reaches this, so it returns here, before IsRunnable and before the field name is converted.
	if (World != nullptr && World->IsGameWorld() && World->IsNetMode(NM_Client))
	{
		return;
	}
#endif
	const FAnsiString FieldNameAnsi{StringCast<ANSICHAR>(*FieldName).Get()};
	ServerMarkObjectFieldDirty(World, Obj, FieldNameAnsi);
}

void IVersePredictsModule::ServerMarkObjectFieldDirty(const UWorld* World, UObject* Obj, const FAnsiString& FieldName)
{
	RETURN_UNLESS(IsRunnable(World));
	RETURN_UNLESS(IsServerWorld(World));
	Server()->MarkObjectFieldDirty(Obj, FieldName);
}

static bool HasUserPredictsVars(const UVerseClass* VerseClass)
{
	if (!VerseClass || VerseClass->IsNativeBound() || VerseClass->IsUHTNative())
	{
		return false;
	}

	for (const TPair<FAnsiString, FPredictsVarInfo>& Entry : VerseClass->PredictsVars)
	{
		if (!Entry.Value.bExtern)
		{
			return true;
		}
	}

	if (const UVerseClass* Super = Cast<UVerseClass>(VerseClass->GetSuperClass()))
	{
		if (HasUserPredictsVars(Super))
		{
			return true;
		}
	}

	for (const TObjectPtr<UVerseClass>& Interface : VerseClass->DirectInterfaces)
	{
		if (HasUserPredictsVars(Interface))
		{
			return true;
		}
	}

	return false;
}

void IVersePredictsModule::ServerAddExtraRoot(const UWorld* World, UObject* Obj)
{
	RETURN_UNLESS(IsRunnable(World));
	RETURN_UNLESS(IsServerWorld(World));
	Server()->AddExtraRoot(Obj);
}

bool IVersePredictsModule::ServerHasExtraRoots() const
{
	return _Server != nullptr && !_Server->ExtraRoots.IsEmpty();
}

void IVersePredictsModule::ServerRemoveExtraRoot(UObject* Obj)
{
	RETURN_UNLESS(_Server);
	_Server->RemoveExtraRoot(Obj);
}

void IVersePredictsModule::ServerAddExtraRootIfUserPredicts(const UWorld* World, UObject* Obj)
{
	RETURN_UNLESS(Obj && !Obj->IsTemplate());
	const UVerseClass* VerseClass = Cast<UVerseClass>(Obj->GetClass());
	RETURN_UNLESS(VerseClass && !VerseClass->IsNativeBound() && !VerseClass->IsUHTNative());
	RETURN_UNLESS(IsRunnable(World));
	RETURN_UNLESS(IsServerWorld(World));
	if (HasUserPredictsVars(VerseClass))
	{
		Server()->AddExtraRoot(Obj);
	}
}

void IVersePredictsModule::ServerRemoveExtraRootIfUserPredicts(UObject* Obj)
{
	RETURN_UNLESS(_Server && !_Server->ExtraRoots.IsEmpty() && Obj && !Obj->IsTemplate());
	const UVerseClass* VerseClass = Cast<UVerseClass>(Obj->GetClass());
	RETURN_UNLESS(VerseClass && !VerseClass->IsNativeBound() && !VerseClass->IsUHTNative());

	const FSetElementId Id = _Server->ExtraRoots.FindId(TWeakObjectPtr<UObject>(Obj));
	if (Id.IsValidId() && HasUserPredictsVars(VerseClass))
	{
		_Server->ExtraRoots.Remove(Id);
	}
}

void IVersePredictsModule::ServerClearObjectFieldDirty(const UWorld* World, UObject* Obj, const FAnsiString& FieldName)
{
	RETURN_UNLESS(IsRunnable(World));
	RETURN_UNLESS(IsServerWorld(World));
	Server()->ClearObjectFieldDirty(Obj, FieldName);
}

void IVersePredictsModule::RegisterNativeReplicatedField(UClass* Class, const FAnsiString& FieldName, FName PropertyName, ENativeFieldReplication Replication)
{
	check(Class);
	_NativeReplicatedFields.FindOrAdd(Class).Add(FieldName, FNativeReplicatedField{PropertyName, Replication});
	VersePredictsNet::ResetFieldLayouts();
	UE_LOGF(LogVersePredicts, Log, "native field `%hs` of %ls travels with the payload as %ls", *FieldName, *Class->GetName(), *PropertyName.ToString());
}

FProperty* IVersePredictsModule::FindNativeReplicatedField(const UClass* Class, const FAnsiString& FieldName) const
{
	for (const UClass* Current = Class; Current != nullptr; Current = Current->GetSuperClass())
	{
		if (const TMap<FAnsiString, FNativeReplicatedField>* Fields = _NativeReplicatedFields.Find(Current))
		{
			if (const FNativeReplicatedField* Field = Fields->Find(FieldName))
			{
				return Class->FindPropertyByName(Field->PropertyName);
			}
		}
	}
	return nullptr;
}

#if !WITH_ENGINE
bool IVersePredictsModule::DebugClientIsObjectRelevant(const UObject* Object)
{
	const FVersePredictsNode* Node = _NodeFromObject.Find(Object);
	if (!Node || !Node->IsClient())
	{
		return false;
	}
	FClientState* State = GetOrCreateClient(*Node);
	const FVersePredictsID* ObjectID = State->Node.IDFromObject.Find(Object);
	return !ObjectID || State->ObjectRelevancy.IsRelevant(*ObjectID);
}

int32 IVersePredictsModule::DebugNumRelevancyFollowers(UObject* Source)
{
	if (!_Server)
	{
		return 0;
	}
	const int32 Slot = _Server->FindIrisSourceSlot(Source);
	return Slot != INDEX_NONE ? _Server->IrisSources[Slot].Followers.Num() : 0;
}

int32 IVersePredictsModule::DebugNumRelevancySources()
{
	if (!_Server)
	{
		return 0;
	}
	int32 Count = 0;
	for (const FServerState::FIrisSource& Record : _Server->IrisSources)
	{
		if (!Record.Followers.IsEmpty())
		{
			++Count;
		}
	}
	return Count;
}

void IVersePredictsModule::DebugNotifyIrisScopeChanged(UObject* Source, uint64 IrisHandle, FVersePredictsNode ClientNode, bool bInScope)
{
	if (!_Server)
	{
		return;
	}
	const int32 Slot = _Server->FindIrisSourceSlot(Source);
	if (Slot != INDEX_NONE)
	{
		VersePredictsNet::FNodeSet Clients;
		Clients.Add(ClientNode);
		_Server->QueueIrisSourceSlot(Slot, Clients, /* bScopedOut = */ !bInScope);
		_Server->ScheduleReplicationToClients();
	}
}

void IVersePredictsModule::DebugNotifyIrisScopeOutUnresolved(uint64 IrisHandle)
{
	if (!_Server)
	{
		return;
	}
	if (const int32* Slot = _Server->HandleToSourceSlot.Find(IrisHandle))
	{
		VersePredictsNet::FNodeSet ReadyClients;
		if (_Server->_CachedRep)
		{
			_Server->_CachedRep->ForEachReadyClient([&ReadyClients](FVersePredictsNode ClientNode)
			{
				ReadyClients.Add(ClientNode);
			});
		}
		_Server->QueueIrisSourceSlot(*Slot, ReadyClients, /* bScopedOut = */ true);
		_Server->ScheduleReplicationToClients();
	}
}

FVersePredictsID IVersePredictsModule::DebugServerFuncCellID(FVersePredictsID SubscriptionID)
{
	const FServerState::FPredictsFuncSubscription* Subscription = _Server ? _Server->PredictsFuncSubscriptions.Find(SubscriptionID) : nullptr;
	return Subscription ? Subscription->FuncCellID : FVersePredictsID{};
}
#endif

void IVersePredictsModule::DebugSetObjectRelevancy(UObject* Obj, FVersePredictsNode ClientNode, bool bRelevant)
{
	if (!_Server)
	{
		return;
	}
	if (const FVersePredictsID* CellID = _Server->Node.IDFromObject.Find(Obj))
	{
		if (_Server->ApplyClientRelevancy(*CellID, ClientNode, bRelevant, /* bResendIfUnchanged = */ false))
		{
			_Server->ScheduleReplicationToClients();
		}
	}
}

void IVersePredictsModule::DebugNetModeOverrideServer()
{
#if WITH_ENGINE
	unimplemented();
#else
	FlushPendingPredictsWrites();
	PREDICTS_LOG(Verbose, FVersePredictsNode{TestEnv::NodeID}, "DEBUG NetModeOverrideServer()");
	TestEnv::NodeID = FVersePredictsNode::Server();
#endif
}


void IVersePredictsModule::DebugNetModeOverrideClient(int32 ClientID)
{
#if WITH_ENGINE
	unimplemented();
#else
	FlushPendingPredictsWrites();
	FVersePredictsNode ClientNode{ClientID};
	PREDICTS_LOG(Verbose, FVersePredictsNode{TestEnv::NodeID}, "DEBUG NetModeOverrideClient(%ls)",
		*DebugStr(ClientNode));
	TestEnv::NodeID = ClientNode;
#endif
}

void IVersePredictsModule::DebugReplicateToClients()
{
#if WITH_ENGINE
	unimplemented();
#else
	FlushPendingPredictsWrites();
	Server()->DebugReplicateToClients();
#endif
}

IVersePredictsModule::FServerState* IVersePredictsModule::Server()
{
	if (!_Server)
	{
		_Server = new FServerState{*this};
	}
	return _Server;
}

IVersePredictsModule::FClientState* IVersePredictsModule::GetOrCreateClient(FVersePredictsNode NodeID)
{
	FClientState*& Result = _Clients.Get(NodeID);
	if (!Result)
	{
		Result = new FClientState{NodeID, *this};
	}
	return Result;
}

IVersePredictsModule::FClientState* IVersePredictsModule::FindClient(FVersePredictsNode NodeID)
{
	FClientState** Slot = _Clients.Find(NodeID);
	return Slot ? *Slot : nullptr;
}

FNodeState& IVersePredictsModule::NodeState(FVersePredictsNode NodeID)
{
	if (NodeID.IsServer())
	{
		return Server()->Node;
	}
	return GetOrCreateClient(NodeID)->Node;
}

FNodeState* IVersePredictsModule::FindNodeState(FVersePredictsNode NodeID)
{
	if (NodeID.IsServer())
	{
		return _Server ? &_Server->Node : nullptr;
	}
	FClientState* Client = FindClient(NodeID);
	return Client ? &Client->Node : nullptr;
}

const FVersePredictsManagedObjectHandler* IVersePredictsModule::FindManagedObjectHandler(uint32 ManagedContext) const
{
	if (!ManagedContext)
	{
		return nullptr;
	}
	const TUniquePtr<FVersePredictsManagedObjectHandler>* Found = _ManagedObjectHandlers.Find(ManagedContext);
	return Found ? Found->Get() : nullptr;
}

void IVersePredictsModule::WithManagedObjectHandler(
	const FString& Context,
	TFunction<void(FVersePredictsManagedObjectHandler&)> ConfigFunc)
{
	// nb: to avoid accidentally computing different hashes on different machines depending on the
	//	   compiled-in representation of FString, we convert `Context` to UTF8 first, and use
	//	   CityHash32 (instead of eg. GetTypeHash, which is not stable in that sense)
	const FTCHARToUTF8 ContextUTF8{*Context};
	const uint32 ContextHash = CityHash32(ContextUTF8.Get(), ContextUTF8.Length());
	TUniquePtr<FVersePredictsManagedObjectHandler>& HandlerSlot = _ManagedObjectHandlers.FindOrAdd(ContextHash);
	if (!HandlerSlot)
	{
		HandlerSlot = MakeUnique<FVersePredictsManagedObjectHandler>();
	}
	FVersePredictsManagedObjectHandler& Handler = *HandlerSlot;
	Handler.Name = Context;
	UE_LOGF(LogVersePredicts, Log, "config managed context `%ls` (hash: %u)", *Context, ContextHash);
	ConfigFunc(Handler);
	checkf(Handler.IsValid(), TEXT("native handler %s is misconfigured"), *Context);
}

bool IVersePredictsModule::IsRunningInNonVkEditClientPredictsContext()
{
	if (!IsRunningInClientPredictsContext())
	{
		return false;
	}

	const FClientState* Client = FindClient(verse::GetTLSPredictsClientContextNodeID());
	return Client && !Client->IsVkEdit();
}

bool IVersePredictsModule::IsRunningInClientPredictsContext()
{
	const FVersePredictsNode Node = verse::GetTLSPredictsClientContextNodeID();
	if (!Node.IsClient())
	{
		return false;
	}

	FClientState* ClientState = FindClient(Node);
	return ClientState && IsRunnable(ClientState->WorldContext.Get());
}

bool IVersePredictsModule::IsRunningInServerPredictsContext()
{
	return verse::IsInServerPredictsContext();
}

void IVersePredictsModule::OnClientConnectionReady(FVersePredictsNode CallerNodeID, AVersePredictsClientConnection* Connection)
{
	if (!IsValid(Connection))
	{
		UE_LOGF(LogVersePredicts, Warning, "OnClientConnectionReady called with null Connection");
		return;
	}

	UWorld* World = Connection->GetWorld();
	if (!IsValid(World))
	{
		UE_LOGF(LogVersePredicts, Warning,
			   "OnClientConnectionReady called with Connection %p but null GetWorld()", Connection);
		return;
	}

	if (CallerNodeID.IsServer())
	{
		Server()->OnClientConnectionReady(Connection);
		return;
	}

	/** A replacement connection in the same world keeps the node's counters and listeners; a later match reusing the node ID starts from zero, and nodes left by a finished match drop theirs. */
	FVersePredictsClientStats CarriedStats;
	bool bSameWorld = false;
	if (FClientState** Slot = _Clients.Nodes.Find(CallerNodeID.Value);
		Slot && *Slot)
	{
		FClientState* ClientState = *Slot;
		bSameWorld = ClientState->WorldContext.Get() == World;
		if (bSameWorld)
		{
			CarriedStats = ClientState->Stats;
		}
		ClientState->TakeFrameStats(_EndedClientFrameStats);
		_EndedClientFrameStats.bHasEndedClients = true;
		*Slot = nullptr;
		delete ClientState;
	}
	if (FCutOffClient CutOff; _CutOffClients.RemoveAndCopyValue(CallerNodeID.Value, CutOff))
	{
		AVersePredictsClientConnection* CutOffConnection = CutOff.Connection.Get();
		if (CutOffConnection && CutOffConnection->GetWorld() == World)
		{
			bSameWorld = true;
			CarriedStats.Accumulate(CutOff.Stats);
		}
	}
	if (!bSameWorld)
	{
		_FuncRegListeners.Remove(CallerNodeID.Value);
	}
	for (TPair<int32, FClientState*>& Pair : _Clients.Nodes)
	{
		if (Pair.Value != nullptr && !Pair.Value->WorldContext.IsValid())
		{
			Pair.Value->Stats = FVersePredictsClientStats{};
			Pair.Value->RebaseFrameStats();
		}
	}

	FClientState* ClientState = GetOrCreateClient(CallerNodeID);
	ClientState->Stats = CarriedStats;
	ClientState->RebaseFrameStats();
	ClientState->OnConnectionReady(World, Connection);
}

IVersePredictsModule& VersePredicts()
{
	return IVersePredictsModule::Get();
}

void PredictsHooks::ReportClientRuntimeError(
	FVersePredictsNode ClientNode,
	UWorld* World,
	VersePredictsNet::FClientErrorReport&& Report)
{
	if (IVersePredictsModule::FServerState* Server = GVersePredictsModule ? GVersePredictsModule->_Server : nullptr)
	{
		++Server->Stats.NumClientErrorReports;
	}
	IVersePredictsModule::ServerOnPredictsClientRuntimeErrorReport.Broadcast(
		FVersePredictsClientRuntimeError{ClientNode, World, Report.Diagnostic, ::MoveTemp(Report.Message), ::MoveTemp(Report.Callstack)});
}

#if WITH_ENGINE
void PredictsHooks::ServerAppendNetAnalytics(TArray<FAnalyticsEventAttribute>& OutAttributes)
{
	IVersePredictsModule::FServerState* Server = GVersePredictsModule ? GVersePredictsModule->_Server : nullptr;
	FVersePredictsServerStats Stats;
	if (Server != nullptr)
	{
		Stats = GVersePredictsModule->ReadServerStats();
		Server->Stats = FVersePredictsServerStats{};
	}

	AppendAnalyticsEventAttributeArray(OutAttributes,
		TEXT("FuncCellsRegistered"), Stats.NumFuncCellsRegistered,
		TEXT("ObjectsRegistered"), Stats.NumObjectsRegistered,
		TEXT("FieldDirtyMarks"), Stats.NumFieldDirtyMarks,
		TEXT("Payloads"), Stats.NumPayloads,
		TEXT("BytesSent"), Stats.BytesSent,
		TEXT("ClientErrorReports"), Stats.NumClientErrorReports,
		TEXT("PeakClients"), Stats.PeakClients,
		TEXT("ClientsCutOff"), Stats.NumClientsCutOff,
		TEXT("NetworkTrips"), Stats.NumNetworkTrips,
		TEXT("InitialSyncOverflows"), Stats.NumInitialSyncOverflows,
		TEXT("ConnectionsClosed"), Stats.NumConnectionsClosed,
		TEXT("PredictsFunctionsLoaded"), Stats.NumPredictsFunctionsLoaded,
		TEXT("PredictsVarsLoaded"), Stats.NumPredictsVarsLoaded
	);
}
#endif

#if !UE_BUILD_SHIPPING
FString PredictsHooks::FormatClientStatsLine(int32 NodeID, const FVersePredictsClientStats& Stats)
{
	const auto& [NumInvokes, NumAborts, NumCircuitBreakerTrips, NumExecutionFailureTrips, NumDataStreamDesyncTrips, NumConnectionOverloadTrips, NumInitialSyncOverflowTrips, NumSplitScreenCutOffs, BytesReceived, NumFullFieldRecordsReceived, NumResentFieldRecordsReceived] = Stats;
	return FString::Printf(TEXT("VERSEPREDICTSSTATS|side=client|node=%d|NumInvokes=%llu|NumAborts=%llu|NumCircuitBreakerTrips=%llu|NumExecutionFailureTrips=%llu|NumDataStreamDesyncTrips=%llu|NumConnectionOverloadTrips=%llu|NumInitialSyncOverflowTrips=%llu|NumSplitScreenCutOffs=%llu|BytesReceived=%llu|NumFullFieldRecordsReceived=%llu|NumResentFieldRecordsReceived=%llu"),
		NodeID, NumInvokes, NumAborts, NumCircuitBreakerTrips, NumExecutionFailureTrips, NumDataStreamDesyncTrips, NumConnectionOverloadTrips, NumInitialSyncOverflowTrips, NumSplitScreenCutOffs, BytesReceived, NumFullFieldRecordsReceived, NumResentFieldRecordsReceived);
}

FString PredictsHooks::FormatServerStatsLine(int32 NodeID, const FVersePredictsServerStats& Stats)
{
	const auto& [NumFuncCellsRegistered, NumObjectsRegistered, NumFieldDirtyMarks, NumPayloads, BytesSent, NumClientErrorReports, PeakClients, NumClientsCutOff, NumNetworkTrips, NumInitialSyncOverflows, NumConnectionsClosed, NumPredictsFunctionsLoaded, NumPredictsVarsLoaded] = Stats;
	return FString::Printf(TEXT("VERSEPREDICTSSTATS|side=server|node=%d|NumFuncCellsRegistered=%llu|NumObjectsRegistered=%llu|NumFieldDirtyMarks=%llu|NumPayloads=%llu|BytesSent=%llu|NumClientErrorReports=%llu|PeakClients=%d|NumClientsCutOff=%llu|NumNetworkTrips=%llu|NumInitialSyncOverflows=%llu|NumConnectionsClosed=%llu|NumPredictsFunctionsLoaded=%u|NumPredictsVarsLoaded=%u"),
		NodeID, NumFuncCellsRegistered, NumObjectsRegistered, NumFieldDirtyMarks, NumPayloads, BytesSent, NumClientErrorReports, PeakClients, NumClientsCutOff, NumNetworkTrips, NumInitialSyncOverflows, NumConnectionsClosed, NumPredictsFunctionsLoaded, NumPredictsVarsLoaded);
}

#if WITH_ENGINE
FString PredictsHooks::FormatStreamsLine(int32 NodeID, const IVersePredictsStreamTransport::FStreamGroupSendInfo& Info)
{
	return FString::Printf(TEXT("VERSEPREDICTSSTREAMS|side=server|node=%d|stream=%d|BytesPerSecond=%.3f|CreditBytes=%u|DelaySeverity=%.6f|LossSeverity=%.6f|HeldBack=%d|Congested=%d|PacketsDelivered=%u|PacketsLost=%u|IndependentPacketsInFlight=%u|RoundTripTimeSeconds=%.6f|ConnectionPacketLossRatio=%.6f|SmoothedRoundTripTimeSeconds=%.6f|BaselineRoundTripTimeSeconds=%.6f"),
		NodeID, Info.StreamGroup, Info.BytesPerSecond, Info.CreditBytes, Info.DelaySeverity, Info.LossSeverity, Info.bHeldBack ? 1 : 0, Info.bCongested ? 1 : 0, Info.PacketsDelivered, Info.PacketsLost, Info.IndependentPacketsInFlight,
		Info.RoundTripTimeSeconds, Info.ConnectionPacketLossRatio, Info.SmoothedRoundTripTimeSeconds, Info.BaselineRoundTripTimeSeconds);
}
#endif

void PredictsHooks::DumpStats()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(PredictsHooks::DumpStats);
	check(IsInGameThread());
	if (!GVersePredictsModule)
	{
		return;
	}
	const IVersePredictsModule& Module = *GVersePredictsModule;
	TMap<int32, FVersePredictsClientStats> ClientStats;
	for (const TPair<int32, IVersePredictsModule::FClientState*>& Pair : Module._Clients.Nodes)
	{
		const IVersePredictsModule::FClientState* Client = Pair.Value;
		if (Client && !Client->WorldContext.IsStale())
		{
			ClientStats.FindOrAdd(Pair.Key).Accumulate(Client->Stats);
		}
	}
	for (const TPair<int32, IVersePredictsModule::FCutOffClient>& CutOff : Module._CutOffClients)
	{
		if (!CutOff.Value.Connection.IsStale())
		{
			ClientStats.FindOrAdd(CutOff.Key).Accumulate(CutOff.Value.Stats);
		}
	}
	ClientStats.KeySort(TLess<int32>());
	for (const TPair<int32, FVersePredictsClientStats>& Pair : ClientStats)
	{
		UE_LOGF(LogVersePredicts, Display, "%ls", *FormatClientStatsLine(Pair.Key, Pair.Value));
	}
	if (Module._Server != nullptr)
	{
		UE_LOGF(LogVersePredicts, Display, "%ls", *FormatServerStatsLine(FVersePredictsNode::ServerID, Module.ReadServerStats()));
	}
#if WITH_ENGINE
	const FVersePredictsReplication* Replication = GetServerReplication();
	const IVersePredictsStreamTransport* Transport = UE::VersePredicts::GetStreamTransport();
	if (!Replication || !Transport)
	{
		return;
	}
	TArray<TPair<int32, IVersePredictsStreamTransport::FStreamGroupSendInfo>> Lines;
	Replication->ServerForEachStreamConnection([Transport, &Lines](UNetConnection& ParentConnection, const FVersePredictsReplication::FConnectionNodes& Nodes)
	{
		if (Nodes.IsEmpty())
		{
			return;
		}
		int32 NodeID = static_cast<int32>(Nodes[0]);
		for (const FVersePredictsNode Node : Nodes)
		{
			NodeID = FMath::Min(NodeID, static_cast<int32>(Node));
		}
		TArray<IVersePredictsStreamTransport::FStreamGroupSendInfo> Groups;
		Transport->ServerGetStreamGroupSendInfos(ParentConnection, Groups);
		for (const IVersePredictsStreamTransport::FStreamGroupSendInfo& Group : Groups)
		{
			Lines.Emplace(NodeID, Group);
		}
	});
	Lines.StableSort([](const TPair<int32, IVersePredictsStreamTransport::FStreamGroupSendInfo>& A, const TPair<int32, IVersePredictsStreamTransport::FStreamGroupSendInfo>& B) { return A.Key < B.Key; });
	for (const TPair<int32, IVersePredictsStreamTransport::FStreamGroupSendInfo>& Line : Lines)
	{
		UE_LOGF(LogVersePredicts, Display, "%ls", *FormatStreamsLine(Line.Key, Line.Value));
	}
#endif
}

static FAutoConsoleCommand GVersePredictsDumpStatsCommand(
	TEXT("Verse.Predicts.DumpStats"),
	TEXT("Logs the <predicts> counters without resetting them: one VERSEPREDICTSSTATS line per client node whose session is still running and one for the server node of this process, then one VERSEPREDICTSSTREAMS line per rate group of each server connection with open predicts streams, named by its lowest client node."),
	FConsoleCommandDelegate::CreateStatic(&PredictsHooks::DumpStats));
#endif

void PredictsHooks::ClientOnDataStreamDesync(FVersePredictsNode ClientNode)
{
	IVersePredictsModule::FClientState* Client = GVersePredictsModule ? GVersePredictsModule->FindClient(ClientNode) : nullptr;
	if (!Client)
	{
		return;
	}

	Client->bLostServerDataStream = true;
	Client->DropPendingUpdate();
	Client->ClassLoadState->PendingPackageClassPaths.Empty();
	Client->ClassLoadState->PinnedClasses.Empty();
	if (Client->CircuitBreaker.Trip())
	{
		Client->ReportCircuitBreakerTrip(nullptr, EClientCircuitBreakerTripReason::DataStreamDesync, IVersePredictsModule::FClientState::ETripSource::Client);
	}
	else
	{
		Client->SendErrorReport(nullptr, EClientCircuitBreakerTripReason::DataStreamDesync);
	}
}

void PredictsHooks::ClientOnServerCutOff(FVersePredictsNode ClientNode)
{
	IVersePredictsModule::FClientState* Client = GVersePredictsModule ? GVersePredictsModule->FindClient(ClientNode) : nullptr;
	if (!Client)
	{
		return;
	}

	EClientCircuitBreakerTripReason Reason = EClientCircuitBreakerTripReason::ConnectionOverload;
	bool bCountsForConnection = true;
#if WITH_ENGINE
	const AVersePredictsClientConnection* Conn = Client->Connection.Get();
	if (Conn)
	{
		Reason = Conn->GetServerCutOffReason();
	}
	if (Reason == EClientCircuitBreakerTripReason::SplitScreen)
	{
		PREDICTS_LOG(Log, ClientNode, "<predicts> off for split screen: the server cut off <predicts> for this connection, which carries splitscreen players");
	}
#endif

	if (Client->CircuitBreaker.Trip())
	{
#if WITH_ENGINE
		if (GVersePredictsModule)
		{
			bCountsForConnection = GVersePredictsModule->ClientClaimServerCutOff(Conn, Reason);
		}
#endif
		if (bCountsForConnection)
		{
			Client->CountCircuitBreakerTrip(Reason);
		}
		Client->ReportCircuitBreakerTrip(nullptr, Reason, IVersePredictsModule::FClientState::ETripSource::Server);
	}
#if WITH_ENGINE
	// The notice can come while a call runs on this state, such as a payload being applied.
	AVersePredictsClientConnection* Connection = Client->Connection.Get();
	if (UWorld* World = Connection ? Connection->GetWorld() : nullptr)
	{
		World->GetTimerManager().SetTimerForNextTick(FTimerDelegate::CreateWeakLambda(Connection, [ClientNode]()
		{
			if (GVersePredictsModule)
			{
				GVersePredictsModule->ClientEndCutOffState(ClientNode);
			}
		}));
	}
#endif
}

#if WITH_ENGINE
bool IVersePredictsModule::ClientClaimServerCutOff(const AVersePredictsClientConnection* PlayerConnection, EClientCircuitBreakerTripReason Reason)
{
	UNetConnection* NetConn = PlayerConnection ? PlayerConnection->GetNetConnection() : nullptr;
	if (!NetConn)
	{
		return true;
	}
	for (auto It = _CountedServerCutOffs.CreateIterator(); It; ++It)
	{
		if (!It->Key.IsValid())
		{
			It.RemoveCurrent();
		}
	}
	const FObjectKey PlayerKey(PlayerConnection);
	FCountedServerCutOff& Counted = _CountedServerCutOffs.FindOrAdd(NetConn);
	// After a re-arm, the same player can trip again for the same reason.
	if (Counted.PlayerConnections.IsEmpty() || Counted.Reason != Reason || Counted.PlayerConnections.Contains(PlayerKey))
	{
		Counted.Reason = Reason;
		Counted.PlayerConnections.Reset();
		Counted.PlayerConnections.Add(PlayerKey);
		return true;
	}
	Counted.PlayerConnections.Add(PlayerKey);
	return false;
}
#endif

void IVersePredictsModule::ClientEndCutOffState(FVersePredictsNode Node)
{
#if WITH_ENGINE
	FClientState** Slot = _Clients.Nodes.Find(Node.Value);
	FClientState* Client = Slot ? *Slot : nullptr;
	AVersePredictsClientConnection* Connection = Client ? Client->Connection.Get() : nullptr;
	if (!Connection || !Connection->IsServerCutOff())
	{
		return;
	}
	Connection->ClientStopApplyingServerData();
	Client->TakeFrameStats(_EndedClientFrameStats);
	_EndedClientFrameStats.bHasEndedClients = true;
	FCutOffClient& CutOff = _CutOffClients.FindOrAdd(Node.Value);
	CutOff.Connection = Connection;
	CutOff.Stats.Accumulate(Client->Stats);
	*Slot = nullptr;
	delete Client;
#endif
}

void PredictsHooks::ServerOnConnectionClosed(UNetConnection& Connection, EPredictsConnectionCloseReason Reason)
{
#if WITH_ENGINE
	if (!GVersePredictsModule || !GVersePredictsModule->_Server)
	{
		return;
	}
	IVersePredictsModule& Module = *GVersePredictsModule;
	++Module._Server->Stats.NumConnectionsClosed;
	for (auto It = Module._ServerClosedConnectionPlayers.CreateIterator(); It; ++It)
	{
		if (!It->Key.IsValid())
		{
			It.RemoveCurrent();
		}
	}
	UChildConnection* ChildConn = Connection.GetUChildConnection();
	UNetConnection* ParentConn = ChildConn ? ChildConn->GetParentConnection() : &Connection;
	if (!ParentConn)
	{
		return;
	}
	if (const APlayerController* Player = ParentConn->PlayerController)
	{
		Module._ServerClosedConnectionPlayers.Add(Player, Reason);
	}
	for (const UChildConnection* Child : ParentConn->Children)
	{
		if (const APlayerController* Player = Child ? Child->PlayerController.Get() : nullptr)
		{
			Module._ServerClosedConnectionPlayers.Add(Player, Reason);
		}
	}
#endif
}

#if WITH_ENGINE
const TCHAR* IVersePredictsModule::ServerGetConnectionCloseReason(const APlayerController& Player) const
{
	const EPredictsConnectionCloseReason* Reason = _ServerClosedConnectionPlayers.Find(&Player);
	return Reason ? LexToString(*Reason) : nullptr;
}
#endif

void PredictsHooks::ClientOnServerRearm(FVersePredictsNode ClientNode, AVersePredictsClientConnection& Connection)
{
#if WITH_ENGINE
	IVersePredictsModule::FClientState* Client = GVersePredictsModule ? GVersePredictsModule->FindClient(ClientNode) : nullptr;
	if (Client && Client->Connection.Get() == &Connection)
	{
		// The connection's restart replaces this state, which must not mark the connection stale on its way out.
		Client->Connection.Reset();
	}
	Connection.ClientRestartAfterRearm();
#endif
}

void PredictsHooks::ClientResetOwnCircuitBreaker(FVersePredictsNode ClientNode)
{
	if (IVersePredictsModule::FClientState* Client = GVersePredictsModule ? GVersePredictsModule->FindClient(ClientNode) : nullptr)
	{
		Client->ResetOwnCircuitBreaker();
	}
}

void PredictsHooks::ClientOnObjectsReenteringScope(FVersePredictsNode ClientNode, TConstArrayView<FVersePredictsID> ObjectCellIDs)
{
	if (IVersePredictsModule::FClientState* Client = GVersePredictsModule ? GVersePredictsModule->FindClient(ClientNode) : nullptr)
	{
		Client->OnObjectsReenteringScope(ObjectCellIDs);
	}
}

bool PredictsHooks::IsVkEditWorld(const UWorld* World)
{
#if WITH_ENGINE
	const TFunction<bool(UWorld*)>& IsVkEditHook = GVersePredictsModule ? GVersePredictsModule->_IsVkEditHook : TFunction<bool(UWorld*)>{};
	return World && IsVkEditHook && IsVkEditHook(const_cast<UWorld*>(World));
#else
	return false;
#endif
}

void PredictsHooks::ServerUnlinkClients(VersePredictsNet::FNodeSet Nodes)
{
	if (GVersePredictsModule && GVersePredictsModule->_Server)
	{
		GVersePredictsModule->_Server->UnlinkDeadClients(Nodes);
	}
}

bool PredictsHooks::ClientHasFieldsReceivedListener()
{
	return IVersePredictsModule::ClientOnFieldsReceived.IsBound();
}

void PredictsHooks::ClientOnFieldsReceived(const UObject* WorldContext, UObject& Object, TArrayView<FPredictsReceivedField> Fields, uint64 ServerFrame)
{
	IVersePredictsModule::ClientOnFieldsReceived.Broadcast(WorldContext, Object, Fields, ServerFrame);
}

void PredictsHooks::ClientOnPayloadReceived(const UObject* WorldContext, uint64 ServerFrame)
{
	if (ServerFrame != 0)
	{
		IVersePredictsModule::ClientOnPayloadReceived.Broadcast(WorldContext, ServerFrame);
	}
}

void PredictsHooks::OnClientConnectionReady(FVersePredictsNode CallerNode, AVersePredictsClientConnection* Connection)
{
	if (!GVersePredictsModule)
	{
		return;
	}
	GVersePredictsModule->OnClientConnectionReady(CallerNode, Connection);
}

void PredictsHooks::CallAfterDelay(float Delay, FVersePredictsNode NodeID, TFunction<void()> Func)
{
	if (!GVersePredictsModule)
	{
		return;
	}
	FNodeState* NodePtr = GVersePredictsModule->FindNodeState(NodeID);
	if (!NodePtr)
	{
		return;
	}
	NodePtr->CallAfterDelay(Delay, ::MoveTemp(Func));
}

void PredictsHooks::RemoveStaleClients(VersePredictsNet::FNodeSet DeadNodes)
{
	if (!GVersePredictsModule)
	{
		return;
	}
	IVersePredictsModule& Module = *GVersePredictsModule;
	DeadNodes.ForEach([&Module](FVersePredictsNode Node) {
		Module._FuncRegListeners.Remove(Node.Value);
		Module._CutOffClients.Remove(Node.Value);
		if (IVersePredictsModule::FClientState*& Client = Module._Clients.Get(Node))
		{
			delete Client;
			Client = nullptr;
		}
	});
}

void PredictsHooks::PreReplication(VersePredictsNet::FReplicationContext& RepContext)
{
	check(GVersePredictsModule);
	IVersePredictsModule& Module = *GVersePredictsModule;

	RepContext.GetFieldProperty = [RepContext = &RepContext](UClass* InClass, const FAnsiString& FieldName) -> FProperty*
	{
		UVerseClass* VerseClass = CastChecked<UVerseClass>(InClass);
		return VerseClassFPropertyFromFieldName(RepContext->CallerNode, VerseClass, FieldName);
	};

	RepContext.GetObjectField = [Module = &Module, RepContext = &RepContext](
		FVersePredictsID SelfID, const FAnsiString& FieldName, VersePredictsNet::FValueRef& Result)
	{
		UObject* Obj = Module->NodeState(RepContext->CallerNode).FindObjectWithID(SelfID);
		if (!Obj)
		{
			return;
		}
		UVerseClass* VerseClass = Cast<UVerseClass>(Obj->GetClass());
		PREDICTS_DIE_UNLESS(VerseClass, "Predicts object %s has non-Verse class %s",
			*Obj->GetName(), *Obj->GetClass()->GetName());
		FProperty* Prop = VerseClassFPropertyFromFieldName(RepContext->CallerNode, VerseClass, FieldName);
		Result.Prop = Prop;
		Result.Data = Prop->ContainerPtrToValuePtr<void>(Obj);
	};

	RepContext.FindObjectWithID = [Module = &Module, RepContext = &RepContext](FVersePredictsID SelfID) -> UObject*
	{
		check(SelfID.IsValid());
		return Module->NodeState(RepContext->CallerNode).FindObjectWithID(SelfID);
	};

	PREDICTS_LOG_SCOPE(Verbose, RepContext.CallerNode, "PreReplicationHook");

	if (RepContext.CallerNode.IsServer())
	{
		Module.Server()->SetupReplicationContext(RepContext);
	}
	else
	{
		Module.GetOrCreateClient(RepContext.CallerNode)->SetupReplicationContext(RepContext);
	}
}

void PredictsHooks::ForEachNativeReplicatedField(const UClass& Class, TFunctionRef<void(const FAnsiString& FieldName, FName PropertyName, bool bIncludeInFullState)> Func)
{
	if (!GVersePredictsModule)
	{
		return;
	}
	for (const UClass* Current = &Class; Current != nullptr; Current = Current->GetSuperClass())
	{
		if (const TMap<FAnsiString, IVersePredictsModule::FNativeReplicatedField>* Fields = GVersePredictsModule->_NativeReplicatedFields.Find(Current))
		{
			for (auto&& [FieldName, Field] : *Fields)
			{
				Func(FieldName, Field.PropertyName, Field.Replication == IVersePredictsModule::ENativeFieldReplication::IncludeInFullState);
			}
		}
	}
}

void PredictsHooks::ServerMarkAllFieldsDirty(FVersePredictsNode ClientNode, FVersePredictsID ObjectCellID)
{
	if (!GVersePredictsModule || !GVersePredictsModule->_Server)
	{
		return;
	}
	IVersePredictsModule::FServerState& Server = *GVersePredictsModule->_Server;
	UObject* Object = Server.Node.FindObjectWithID(ObjectCellID);
	const UVerseClass* VerseClass = Object ? Cast<UVerseClass>(Object->GetClass()) : nullptr;
	if (!VerseClass)
	{
		return;
	}
	for (const FAnsiString& VarKey : VersePredictsNet::GetClassFieldLayout(*VerseClass).FullStateFieldNames())
	{
		Server.DirtyCells.MarkFieldDirty(ObjectCellID, VarKey, ClientNode);
	}
}

const VersePredictsNet::FDirtyCells* PredictsHooks::ServerDirtyCells()
{
	return (GVersePredictsModule && GVersePredictsModule->_Server) ? &GVersePredictsModule->_Server->DirtyCells : nullptr;
}

const VersePredictsNet::FNetRelevancyState* PredictsHooks::ServerNetRelevancy()
{
	return (GVersePredictsModule && GVersePredictsModule->_Server) ? &GVersePredictsModule->_Server->NetRelevancy : nullptr;
}

FVersePredictsReplication* PredictsHooks::GetServerReplication()
{
	return (GVersePredictsModule && GVersePredictsModule->_Server) ? GVersePredictsModule->_Server->_CachedRep.Get() : nullptr;
}

#if WITH_ENGINE
AVersePredictsClientConnection* PredictsHooks::ClientFindStreamConnection(const UNetConnection& ParentConnection, int32 NodeID)
{
	IVersePredictsModule::FClientState* const* Client = GVersePredictsModule ? GVersePredictsModule->_Clients.Nodes.Find(NodeID) : nullptr;
	AVersePredictsClientConnection* Connection = (Client && *Client) ? (*Client)->Connection.Get() : nullptr;
	if (!Connection || Connection->IsStale())
	{
		return nullptr;
	}
	UNetConnection* NetConn = Connection->GetNetConnection();
	UChildConnection* ChildConn = NetConn ? NetConn->GetUChildConnection() : nullptr;
	const UNetConnection* ParentOfNode = ChildConn ? ChildConn->GetParentConnection() : NetConn;
	return ParentOfNode == &ParentConnection ? Connection : nullptr;
}

void PredictsHooks::ClientForEachStreamConnection(const UNetConnection& ParentConnection, TFunctionRef<void(AVersePredictsClientConnection&)> Func)
{
	if (!GVersePredictsModule)
	{
		return;
	}
	TArray<int32, TInlineAllocator<4>> NodeIDs;
	GVersePredictsModule->_Clients.Nodes.GetKeys(NodeIDs);
	for (const int32 NodeID : NodeIDs)
	{
		if (AVersePredictsClientConnection* Connection = ClientFindStreamConnection(ParentConnection, NodeID))
		{
			Func(*Connection);
		}
	}
}
#endif

void PredictsHooks::PostReplication(VersePredictsNet::FReplicationContext& RepContext)
{
	if (!RepContext.CallerNode.IsServer())
	{
		return;
	}
	check(GVersePredictsModule);
	GVersePredictsModule->Server()->PostReplication();
}

IMPLEMENT_MODULE(IVersePredictsModule, VersePredicts)
