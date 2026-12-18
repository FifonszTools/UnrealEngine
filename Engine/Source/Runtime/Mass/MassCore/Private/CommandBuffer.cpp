// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Mass/CommandBuffer.h"
#include "Containers/AnsiString.h"
#include "Mass/EntityManager.h"
#include "Mass/ObserverManager.h"
#include "HAL/IConsoleManager.h"
#include "ProfilingDebugging/CsvProfiler.h"


CSV_DEFINE_CATEGORY(MassEntities, true);
CSV_DEFINE_CATEGORY(MassEntitiesCounters, true);
DECLARE_CYCLE_STAT(TEXT("Mass Flush Commands"), STAT_Mass_FlushCommands, STATGROUP_Mass);

namespace UE::Mass::Command
{
	/**
	 * Controls whether an observer lock is held during command flushing to batch additive observer notifications.
	 * Removals are delivered immediately under the lock before the removed data leaves the entity.
	 */
	bool bLockObserversDuringFlushing = false;
	FAutoConsoleVariableRef CVarLockObserversDuringFlushing(TEXT("mass.commands.LockObserversDuringFlushing"), bLockObserversDuringFlushing
		, TEXT("Controls whether observers will get locked during commands flushing."), ECVF_Default);

#if CSV_PROFILER_STATS
	bool bEnableDetailedStats = false;

	FAutoConsoleVariableRef CVarEnableDetailedCommandStats(TEXT("massentities.EnableCommandDetailedStats"), bEnableDetailedStats,
		TEXT("Set to true create a dedicated stat per type of command."), ECVF_Default);

	/** CSV stat names */
	static FString DefaultBatchedName = TEXT("BatchedCommand");
	static TMap<FName, TPair<FString, FAnsiString>> CommandBatchedFNames;

	/** CSV custom stat names (ANSI) */
	static FAnsiString DefaultANSIBatchedName = "BatchedCommand";

	/**
	 * Provides valid names for CSV profiling.
	 * FCsvProfiler keeps the `const char*` behind **OutANSIName as the stat id and dereferences it later on the CSV processing thread,
	 * so that character buffer must outlive the capture.
	 * **OutName resolves to RecordCustomStat's FName overload, which copies the text, so its lifetime does not matter.
	 * DefaultANSIBatchedName and each pair's FAnsiString are assigned once and never removed or reassigned.
	 * Growing CommandBatchedFNames relocates the pairs but not the FAnsiString heap buffers, so the character pointer survives it.
	 * The out-params point into the map's element storage and are only valid until the next call.
	 * @param Command is the command instance
	 * @param OutName is the name to use for csv custom stats
	 * @param OutANSIName is the name to use for csv stats
	 */
	void GetCommandStatNames(FMassBatchedCommand& Command, FString*& OutName, FAnsiString*& OutANSIName)
	{
		OutANSIName = &DefaultANSIBatchedName;
		OutName     = &DefaultBatchedName;
		if (!bEnableDetailedStats)
		{
			return;
		}

		const FName CommandFName = Command.GetFName();

		TPair<FString, FAnsiString>& Names = CommandBatchedFNames.FindOrAdd(CommandFName);
		OutName     = &Names.Get<FString>();
		OutANSIName = &Names.Get<FAnsiString>();
		if (OutName->IsEmpty())
		{
			*OutName     = CommandFName.ToString();
			*OutANSIName = **OutName;
		}
	}
#endif
} // namespace UE::Mass::Command

//-----------------------------------------------------------------------------
// FMassBatchedCommand
//-----------------------------------------------------------------------------
std::atomic<uint32> FMassBatchedCommand::CommandsCounter;

//-----------------------------------------------------------------------------
// FMassCommandBuffer
//-----------------------------------------------------------------------------
FMassCommandBuffer::FMassCommandBuffer()
	: OwnerThreadId(FPlatformTLS::GetCurrentThreadId())
{
}

FMassCommandBuffer::~FMassCommandBuffer()
{
	ensureMsgf(HasPendingCommands() == false, TEXT("Destroying FMassCommandBuffer while there are still unprocessed commands. These operations will never be performed now."));

	CleanUp();
}

void FMassCommandBuffer::ForceUpdateCurrentThreadID()
{
	OwnerThreadId = FPlatformTLS::GetCurrentThreadId();
}

bool FMassCommandBuffer::Flush(FMassEntityManager& EntityManager)
{
	// Flush is private to FMassEntityManager, which only ever calls it on the buffer it has just swapped out of the open slot,
	// so this can only trip from a new call site, not a mistimed one.
	check(!bIsFlushing);
	TGuardValue FlushingGuard(bIsFlushing, true);

	// short-circuit exit
	if (HasPendingCommands() == false)
	{
		return false;
	}

	UE_MT_SCOPED_WRITE_ACCESS(PendingBatchCommandsDetector);
	LLM_SCOPE_BYNAME(TEXT("Mass/FlushCommands"));
	SCOPE_CYCLE_COUNTER(STAT_Mass_FlushCommands);

	// array used to group commands depending on their operations. Based on EMassCommandOperationType
	constexpr int32 CommandTypeOrder[static_cast<uint8>(EMassCommandOperationType::MAX)] =
	{
		MAX_int32 - 1, // None
		0, // Create
		2, // Add
		6, // Remove
		3, // ChangeComposition
		4, // Set
		6, // Destroy
	};

	struct FBatchedCommandsSortedIndex
	{
		FBatchedCommandsSortedIndex(const int32 InIndex, const int32 InGroupOrder)
			: Index(InIndex), GroupOrder(InGroupOrder)
		{
		}

		const int32 Index = -1;
		const int32 GroupOrder = MAX_int32;
		bool IsValid() const
		{
			return GroupOrder < MAX_int32;
		}
		bool operator<(const FBatchedCommandsSortedIndex& Other) const
		{
			return GroupOrder < Other.GroupOrder;
		}
	};

	TArray<FBatchedCommandsSortedIndex> CommandsOrder;
	const int32 OwnedCommandsCount = CommandInstances.Num();
	const int32 AppendedCommandsCount = AppendedCommandInstances.Num();

	CommandsOrder.Reserve(OwnedCommandsCount + AppendedCommandsCount);
	for (int32 i = 0; i < OwnedCommandsCount; ++i)
	{
		const TUniquePtr<FMassBatchedCommand>& Command = CommandInstances[i];
		CommandsOrder.Add(FBatchedCommandsSortedIndex(i, (Command && Command->HasWork())? CommandTypeOrder[static_cast<int32>(Command->GetOperationType())] : MAX_int32));
	}
	for (int32 i = 0; i < AppendedCommandsCount; ++i)
	{
		const TUniquePtr<FMassBatchedCommand>& Command = AppendedCommandInstances[i];
		CommandsOrder.Add(FBatchedCommandsSortedIndex(i + OwnedCommandsCount, (Command && Command->HasWork()) ? CommandTypeOrder[static_cast<int32>(Command->GetOperationType())] : MAX_int32));
	}
	CommandsOrder.StableSort();

	TSharedPtr<FMassObserverManager::FObserverLock> ObserverLock;
	TSharedPtr<FMassObserverManager::FCreationContext> CreationLock;
	// Acquire the lock only when there is Create or Add work to batch.
	// Once acquired it stays held through the flush because removals are delivered immediately under a lock before data leaves the entity.
	// CommandsOrder is empty only when this buffer holds no slots at all,
	// e.g. a fresh target whose MoveAppend sources held only counted pushes without work.
	if (UE::Mass::Command::bLockObserversDuringFlushing
		&& CommandsOrder.Num() > 0
		&& CommandsOrder[0].GroupOrder <= CommandTypeOrder[static_cast<uint8>(EMassCommandOperationType::Add)])
	{
		ObserverLock = EntityManager.GetOrMakeObserversLock();
		// we only want to create CreationLock if the very first command is of `Create` type.
		if (CommandsOrder[0].GroupOrder == CommandTypeOrder[static_cast<uint8>(EMassCommandOperationType::Create)])
		{
			CreationLock = EntityManager.GetOrMakeCreationContext();
		}
	}
	bool bCreationLock = CreationLock.IsValid();

	for (int32 k = 0; k < CommandsOrder.Num() && CommandsOrder[k].IsValid(); ++k)
	{
		if (bCreationLock && CommandsOrder[k].GroupOrder > 0)
		{
			bCreationLock = false;
			CreationLock.Reset();
		}

		const int32 CommandIndex = CommandsOrder[k].Index;
		// Raw pointer, not a reference into CommandInstances: a push into this buffer mid-Run() would grow the array and relocate the slots.
		// Engine paths push into the other buffer, since FlushCommandsImpl advances OpenedCommandBufferIndex before calling Flush.
		// Only a reference to this buffer held across that swap, such as an execution context created before it, can push here from Run().
		FMassBatchedCommand* Command = (CommandIndex < OwnedCommandsCount
			? CommandInstances[CommandIndex]
			: AppendedCommandInstances[CommandIndex - OwnedCommandsCount]).Get();
		check(Command)

#if CSV_PROFILER_STATS
		using namespace UE::Mass::Command;

		// Extract name (default or detailed)
		FAnsiString* ANSIName = nullptr;
		FString*     Name     = nullptr;
		GetCommandStatNames(*Command, Name, ANSIName);

		// Push stats
		FScopedCsvStat ScopedCsvStat(**ANSIName, CSV_CATEGORY_INDEX(MassEntities));
		FCsvProfiler::RecordCustomStat(**Name, CSV_CATEGORY_INDEX(MassEntitiesCounters), Command->GetNumOperationsStat(), ECsvCustomStatOp::Accumulate);
#endif // CSV_PROFILER_STATS

		Command->Run(EntityManager);
		Command->Reset();
	}

	// A push into this buffer during Flush, through a reference held across the swap or an off-game-thread AppendCommands racing it,
	// runs now, runs in a later flush, or is lost, depending on slot and timing.
	// COMMAND_PUSHING_CHECK and MoveAppend's checkf report the first route where DO_CHECK is enabled.
	// The second is a data race on this buffer, which MoveAppend's unsynchronized IsFlushing() read may miss.
	AppendedCommandInstances.Reset();

	ActiveCommandsCounter = 0;

	return true;
}

void FMassCommandBuffer::CleanUp()
{
	CommandInstances.Reset();
	AppendedCommandInstances.Reset();

	ActiveCommandsCounter = 0;
}

void FMassCommandBuffer::MoveAppend(FMassCommandBuffer& Other)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(MassCommandBuffer_MoveAppend);
	checkf(!IsFlushing() && !Other.IsFlushing(), TEXT("MoveAppend during either buffer's flush would lose the moved commands"));

	// @todo optimize, there's surely a way to do this faster than this.
	UE_MT_SCOPED_WRITE_ACCESS(Other.PendingBatchCommandsDetector);
	if (Other.HasPendingCommands())
	{
		UE::TScopeLock Lock(AppendingCommandsCS);
		UE_MT_SCOPED_WRITE_ACCESS(PendingBatchCommandsDetector);
		// Other.CommandInstances is type-indexed: a slot is null until the producer first pushes that type,
		// and again after CleanUp or a MoveAppend out of it.
		// Only owned instances with pending work are moved, so idle owned slots do not reach this buffer's sort.
		for (TUniquePtr<FMassBatchedCommand>& Command : Other.CommandInstances)
		{
			if (Command && Command->HasWork())
			{
				AppendedCommandInstances.Add(MoveTemp(Command));
			}
		}
		Other.CommandInstances.Reset();
		AppendedCommandInstances.Append(MoveTemp(Other.AppendedCommandInstances));
		ActiveCommandsCounter += Other.ActiveCommandsCounter;
		Other.ActiveCommandsCounter = 0;
	}
}

SIZE_T FMassCommandBuffer::GetAllocatedSize() const
{
	SIZE_T TotalSize = 0;
	for (const TUniquePtr<FMassBatchedCommand>& Command : CommandInstances)
	{
		TotalSize += Command ? Command->GetAllocatedSize() : 0;
	}
	for (const TUniquePtr<FMassBatchedCommand>& Command : AppendedCommandInstances)
	{
		TotalSize += Command ? Command->GetAllocatedSize() : 0;
	}

	TotalSize += CommandInstances.GetAllocatedSize();
	TotalSize += AppendedCommandInstances.GetAllocatedSize();

	return TotalSize;
}

