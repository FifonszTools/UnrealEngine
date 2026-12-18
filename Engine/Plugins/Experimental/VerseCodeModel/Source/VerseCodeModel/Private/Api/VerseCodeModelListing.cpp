// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Api/VerseCodeModelListing.h"

#include "Algo/BinarySearch.h"
#include "Algo/ParallelSort.h"
#include "Api/VerseCodeModelEvent.h"
#include "Api/VerseCodeModelQuery.h"
#include "Containers/ArrayView.h"
#include "Containers/StringView.h"
#include "HAL/CriticalSection.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "Misc/ScopeLock.h"
#include "String/Find.h"
#include "Tasks/Task.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "Types/VerseCodeModelClassHeader.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelLog.h"

#include <atomic>

namespace UE::VerseCodeModel::Private::Listing
{

static TAutoConsoleVariable<bool> CVarEnableListingCache(
	TEXT("vce.CodeModel.EnableListingCache"),
	true,
	TEXT("Off: each listing of the code model reads the program by itself, and nothing is kept between two reads. ")
	TEXT("On: one index of the program's modules and classes is made when a listing first needs it, and every listing ")
	TEXT("filters it until the model changes. Read as each read starts."));

static TAutoConsoleVariable<int32> CVarListingStepNum(
	TEXT("vce.CodeModel.ListingStepNum"),
	2048,
	TEXT("The paths a listing of the code model looks at in one step: between two looks at the clock where it reads the ")
	TEXT("program, and between two hand-overs of rows where a worker walks the index. A step of 2048 paths measured ")
	TEXT("under a millisecond. Small values are for tests, which force a listing to take several steps with them."));

static int32 GetStepNum()
{
	return FMath::Max(1, CVarListingStepNum.GetValueOnGameThread());
}

/**
 * Choice: what the open listings may spend of each frame on the game thread, all together: the index's read and the
 * row filters. The walk of the index for a request is not in it, a worker does that. Measured on 500,000 paths with
 * the walk still on the game thread: a frame of 6.8 ms became one of 11.5 ms at 0.004 and of 15 ms at 0.008.
 */
static constexpr double TickBudgetSeconds = 0.004;

/** Choice: up to this many rows are sorted where they are read; more go to a worker, a sort of a million paths being a visible hitch. */
static constexpr int32 InlineSortMaxNum = 4096;

static constexpr EVerseCodeModelListingKinds ClassListingKinds =
	EVerseCodeModelListingKinds::Class | EVerseCodeModelListingKinds::Interface | EVerseCodeModelListingKinds::Struct;

struct FRow
{
	UE::Core::FVersePath VersePath;

	EVersePathKind Kind = EVersePathKind::Unknown;
};

/**
 * Rows a listing shows some of, by their index: those one listing read for itself, or the index all listings filter.
 * Not changed once a listing has it.
 */
struct FRowStore
{
	/** By Verse path for the index; in the order of its request for a listing's own. */
	TArray<FRow> Rows;

	/** The indices of Rows by name. Only the index has it. */
	TArray<int32> NameOrder;
};

/** What a worker sorts, held by the read and by the task: a read that starts again lets go of it and the task ends alone. */
struct FSortJob
{
	TArray<FRow> Rows;

	TArray<int32> NameOrder;

	EVerseCodeModelListingSort Sort = EVerseCodeModelListingSort::Name;

	bool bMakeNameOrder = false;

	double SortSeconds = 0.0;
};

static FStringView GetLeafView(const UE::Core::FVersePath& VersePath)
{
	const FStringView View = VersePath.AsStringView();
	int32 SlashIndex = INDEX_NONE;
	return View.FindLastChar(TEXT('/'), SlashIndex) ? View.RightChop(SlashIndex + 1) : View;
}

static bool IsVersePathBefore(EVerseCodeModelListingSort Sort, const UE::Core::FVersePath& Left, const UE::Core::FVersePath& Right)
{
	switch (Sort)
	{
	case EVerseCodeModelListingSort::Name:
	{
		const int32 NameOrder = GetLeafView(Left).Compare(GetLeafView(Right), ESearchCase::IgnoreCase);
		return NameOrder != 0 ? NameOrder < 0 : Left.Compare(Right) < 0;
	}
	case EVerseCodeModelListingSort::VersePath:
		return Left.Compare(Right) < 0;
	}

	checkf(false, TEXT("Unhandled EVerseCodeModelListingSort %d"), static_cast<int32>(Sort));
	return false;
}

static void RunSortJob(FSortJob& Job)
{
	const double SortStartSeconds = FPlatformTime::Seconds();

	const EVerseCodeModelListingSort Sort = Job.Sort;
	// Choice: sorted over every worker, a million paths being seconds on one. The order is total, a path being its own tie-break.
	Algo::ParallelDeterministicSort(Job.Rows, [Sort](const FRow& Left, const FRow& Right)
		{
			return IsVersePathBefore(Sort, Left.VersePath, Right.VersePath);
		});

	if (Job.bMakeNameOrder)
	{
		Job.NameOrder.SetNumUninitialized(Job.Rows.Num());
		for (int32 RowIndex = 0; RowIndex < Job.Rows.Num(); ++RowIndex)
		{
			Job.NameOrder[RowIndex] = RowIndex;
		}

		const TArray<FRow>& Rows = Job.Rows;
		Algo::ParallelDeterministicSort(Job.NameOrder, [&Rows](int32 Left, int32 Right)
			{
				return IsVersePathBefore(EVerseCodeModelListingSort::Name, Rows[Left].VersePath, Rows[Right].VersePath);
			});
	}

	Job.SortSeconds = FPlatformTime::Seconds() - SortStartSeconds;
}

static EVerseCodeModelListingKinds ToListingKind(EVersePathKind Kind)
{
	switch (Kind)
	{
	case EVersePathKind::Class:
		return EVerseCodeModelListingKinds::Class;
	case EVersePathKind::Interface:
		return EVerseCodeModelListingKinds::Interface;
	case EVersePathKind::Struct:
		return EVerseCodeModelListingKinds::Struct;
	case EVersePathKind::Module:
		return EVerseCodeModelListingKinds::Module;
	case EVersePathKind::Unknown:
	case EVersePathKind::Data:
	case EVersePathKind::Enumeration:
	case EVersePathKind::Enumerator:
	case EVersePathKind::Function:
	case EVersePathKind::ModuleAlias:
	case EVersePathKind::TypeAlias:
	case EVersePathKind::TypeVariable:
	case EVersePathKind::Union:
	case EVersePathKind::UnionVariant:
		return EVerseCodeModelListingKinds::None;
	}

	checkf(false, TEXT("Unhandled EVersePathKind %d"), static_cast<int32>(Kind));
	return EVerseCodeModelListingKinds::None;
}

/** Whether VersePath is under one of the request's roots and holds its text. The request's kinds and bound are not looked at. */
static bool PassesRootsAndText(const FVerseCodeModelListingRequest& Request, const UE::Core::FVersePath& VersePath)
{
	if (!Request.RootVersePaths.IsEmpty())
	{
		bool bUnderRoot = false;
		for (const UE::Core::FVersePath& RootVersePath : Request.RootVersePaths)
		{
			if (RootVersePath.IsBaseOf(VersePath))
			{
				bUnderRoot = true;
				break;
			}
		}

		if (!bUnderRoot)
		{
			return false;
		}
	}

	if (Request.TextFilter.IsEmpty())
	{
		return true;
	}

	switch (Request.TextMatch)
	{
	case EVerseCodeModelListingTextMatch::VersePath:
		return UE::String::FindFirst(VersePath.AsStringView(), Request.TextFilter, ESearchCase::IgnoreCase) != INDEX_NONE;
	case EVerseCodeModelListingTextMatch::Name:
		return UE::String::FindFirst(GetLeafView(VersePath), Request.TextFilter, ESearchCase::IgnoreCase) != INDEX_NONE;
	}

	checkf(false, TEXT("Unhandled EVerseCodeModelListingTextMatch %d"), static_cast<int32>(Request.TextMatch));
	return false;
}

/** The rows of the index a worker found for a request over one step of its walk, in the request's order. */
struct FFilterChunk
{
	TArray<int32> RowIds;

	/** How many of the index's rows are walked once this chunk is. */
	int32 WalkedNum = 0;
};

/** One stretch of the index, in the request's order, that one worker walks. */
struct FFilterRange
{
	/** Set before the tasks start and only read after: the stretch, as slots in the request's order. */
	int32 BeginNum = 0;
	int32 EndNum = 0;

	FCriticalSection Lock;

	/** Under Lock: the chunks the listing has not taken yet, in order. */
	TArray<FFilterChunk> Chunks;

	/** Under Lock: no chunk comes after those in Chunks. */
	bool bEnded = false;

	/** Under Lock: when the stretch was walked, as FPlatformTime::Seconds counts, once bEnded. */
	double EndSeconds = 0.0;
};

/**
 * The walk of the index for one request, done by workers, a stretch each: the request's kinds, roots and text, which
 * need nothing of the model. Held by the listing and by the tasks: a listing that reads again cancels it, lets go of
 * it and the tasks end alone. A row filter is not the workers': the listing runs it on the game thread over the
 * chunks, which it takes stretch after stretch, so the rows stay in the request's order.
 */
struct FFilterJob
{
	/** Set before the tasks start and only read after. */
	TSharedPtr<const FRowStore> Store;
	FVerseCodeModelListingRequest Request;
	int32 StepNum = 1;
	double StartSeconds = 0.0;
	TArray<TUniquePtr<FFilterRange>> Ranges;

	std::atomic<bool> bCancelled = false;
};

/** Choice: the workers one request may have. Not measured past 8. */
static constexpr int32 MaxFilterRangeNum = 8;

/** Choice: a stretch is this many steps at least, so that a small index is not cut into stretches of a few rows. */
static constexpr int32 MinStepsPerFilterRange = 8;

static void RunFilterRange(FFilterJob& Job, FFilterRange& Range)
{
	const FRowStore& Store = *Job.Store;
	const FVerseCodeModelListingRequest& Request = Job.Request;
	const bool bByName = Request.Sort == EVerseCodeModelListingSort::Name;

	int32 WalkedNum = Range.BeginNum;
	do
	{
		if (Job.bCancelled.load(std::memory_order_relaxed))
		{
			return;
		}

		FFilterChunk Chunk;
		const int32 EndNum = FMath::Min(WalkedNum + Job.StepNum, Range.EndNum);
		for (; WalkedNum < EndNum; ++WalkedNum)
		{
			const int32 RowId = bByName ? Store.NameOrder[WalkedNum] : WalkedNum;
			const FRow& Row = Store.Rows[RowId];
			if (EnumHasAnyFlags(Request.Kinds, ToListingKind(Row.Kind)) && PassesRootsAndText(Request, Row.VersePath))
			{
				Chunk.RowIds.Add(RowId);
			}
		}
		Chunk.WalkedNum = WalkedNum;

		// A chunk with no row is handed over too: it is how the listing knows how far the walk is.
		const FScopeLock ScopeLock(&Range.Lock);
		Range.Chunks.Add(MoveTemp(Chunk));
		if (WalkedNum == Range.EndNum)
		{
			Range.EndSeconds = FPlatformTime::Seconds();
			Range.bEnded = true;
		}
	}
	while (WalkedNum < Range.EndNum);
}

static void LaunchFilterJob(const TSharedRef<FFilterJob, ESPMode::ThreadSafe>& Job)
{
	const int32 TotalNum = Job->Store->Rows.Num();
	const int32 MinRangeNum = Job->StepNum * MinStepsPerFilterRange;
	const int32 RangeNum = FMath::Clamp(FMath::DivideAndRoundUp(TotalNum, MinRangeNum), 1, MaxFilterRangeNum);
	const int32 RowsPerRange = FMath::DivideAndRoundUp(TotalNum, RangeNum);

	Job->StartSeconds = FPlatformTime::Seconds();
	for (int32 RangeIndex = 0; RangeIndex < RangeNum; ++RangeIndex)
	{
		TUniquePtr<FFilterRange>& Range = Job->Ranges.Emplace_GetRef(MakeUnique<FFilterRange>());
		Range->BeginNum = FMath::Min(RangeIndex * RowsPerRange, TotalNum);
		Range->EndNum = FMath::Min(Range->BeginNum + RowsPerRange, TotalNum);
	}

	// Launched once every stretch is made: a task reads Ranges, which must not grow under it.
	for (int32 RangeIndex = 0; RangeIndex < RangeNum; ++RangeIndex)
	{
		UE::Tasks::Launch(UE_SOURCE_LOCATION, [Job, RangeIndex]()
			{
				RunFilterRange(*Job, *Job->Ranges[RangeIndex]);
			});
	}
}

/** One read of the program for the rows of a request, a step at a time: a listing's own, or the index's. */
struct FRead
{
	using FRowFilter = TFunction<bool(const UE::Core::FVersePath&)>;

	enum class EPhase : uint8
	{
		Idle,
		Start,
		Modules,
		Classes,
		/** A worker has the rows. */
		Sorting,
		/** Rows holds the rows asked for, in the request's order. */
		Done,
	};

	void Begin(bool bInMakeNameOrder);

	void Reset();

	/** @return Whether another step can be taken at once: false once Done, and while a worker sorts. */
	bool Step(const FVerseCodeModel& CodeModel, const FVerseCodeModelListingRequest& Request, const FRowFilter& RowFilter);

	void BeginClasses(const FVerseCodeModel& CodeModel, const FVerseCodeModelListingRequest& Request);

	void BeginSort(const FVerseCodeModelListingRequest& Request);

	FVerseCodeModelListingProgress GetProgress() const;

	EPhase Phase = EPhase::Idle;

	bool bMakeNameOrder = false;

	/** The paths still to filter: a page of modules, then of classes, at a time, or the implementors of the request's bound. */
	TArray<UE::Core::FVersePath> Candidates;

	int32 CandidateIndex = 0;

	/** FVerseCodeModelQuery::GatherModuleVersePathsPage's; INDEX_NONE once the last modules are read. */
	int32 ModuleCursor = INDEX_NONE;

	/** FVerseCodeModelQuery::GatherClassVersePathsPage's; INDEX_NONE once Candidates holds the last classes. */
	int32 ClassCursor = INDEX_NONE;

	TArray<FRow> Rows;

	TArray<int32> NameOrder;

	TSharedPtr<FSortJob, ESPMode::ThreadSafe> SortJob;

	UE::Tasks::FTask SortTask;

	TArray<UE::Core::FVersePath> StepVersePaths;

	TArray<FVerseCodeModelClassHeader> StepHeaders;

	int32 CandidateNum = 0;

	/** The slots of the model's lists the read has to cover, or the implementors of the request's bound. */
	int32 TotalSlotNum = 0;

	/** Of TotalSlotNum, those the module pages cover. */
	int32 ModuleSlotNum = 0;

	/** Of TotalSlotNum, those whose paths are in hand, the ones waiting in Candidates included. */
	int32 GatheredSlotNum = 0;

	double SortSeconds = 0.0;
};

void FRead::Begin(bool bInMakeNameOrder)
{
	Reset();
	Phase = EPhase::Start;
	bMakeNameOrder = bInMakeNameOrder;
}

void FRead::Reset()
{
	Phase = EPhase::Idle;
	Candidates.Reset();
	CandidateIndex = 0;
	ModuleCursor = INDEX_NONE;
	ClassCursor = INDEX_NONE;
	Rows.Reset();
	NameOrder.Reset();
	SortJob.Reset();
	SortTask = UE::Tasks::FTask();
	CandidateNum = 0;
	TotalSlotNum = 0;
	ModuleSlotNum = 0;
	GatheredSlotNum = 0;
	SortSeconds = 0.0;
}

FVerseCodeModelListingProgress FRead::GetProgress() const
{
	FVerseCodeModelListingProgress Progress;
	Progress.TotalNum = TotalSlotNum;
	Progress.ReadNum = Phase == EPhase::Classes ? GatheredSlotNum - (Candidates.Num() - CandidateIndex) : GatheredSlotNum;
	return Progress;
}

bool FRead::Step(const FVerseCodeModel& CodeModel, const FVerseCodeModelListingRequest& Request, const FRowFilter& RowFilter)
{
	switch (Phase)
	{
	case EPhase::Idle:
	case EPhase::Done:
		return false;

	case EPhase::Start:
	{
		if (EnumHasAnyFlags(Request.Kinds, EVerseCodeModelListingKinds::Module) && !Request.SubtypeOfVersePath.IsValid())
		{
			ModuleSlotNum = CodeModel.Query().GetModuleVersePathsSlotNum();
			TotalSlotNum = ModuleSlotNum;
			if (EnumHasAnyFlags(Request.Kinds, ClassListingKinds))
			{
				TotalSlotNum += CodeModel.Query().GetClassVersePathsSlotNum();
			}
			ModuleCursor = 0;
			Phase = EPhase::Modules;
		}
		else
		{
			BeginClasses(CodeModel, Request);
		}
		return Phase != EPhase::Done;
	}

	case EPhase::Modules:
	{
		if (ModuleCursor == INDEX_NONE)
		{
			BeginClasses(CodeModel, Request);
			return Phase != EPhase::Done;
		}

		// Trap: not FindModule and its submodules, which makes and keeps a node for each module it is asked for.
		Candidates.Reset();
		ModuleCursor = CodeModel.Query().GatherModuleVersePathsPage(ModuleCursor, GetStepNum(), Candidates);
		GatheredSlotNum = ModuleCursor == INDEX_NONE ? ModuleSlotNum : ModuleCursor;
		CandidateNum += Candidates.Num();
		for (UE::Core::FVersePath& ModuleVersePath : Candidates)
		{
			if (PassesRootsAndText(Request, ModuleVersePath) && (!RowFilter || RowFilter(ModuleVersePath)))
			{
				Rows.Add(FRow{ MoveTemp(ModuleVersePath), EVersePathKind::Module });
			}
		}
		return true;
	}

	case EPhase::Classes:
	{
		if (CandidateIndex == Candidates.Num())
		{
			if (ClassCursor == INDEX_NONE)
			{
				BeginSort(Request);
				return false;
			}

			Candidates.Reset();
			CandidateIndex = 0;
			ClassCursor = CodeModel.Query().GatherClassVersePathsPage(ClassCursor, GetStepNum(), Candidates);
			GatheredSlotNum = ClassCursor == INDEX_NONE ? TotalSlotNum : ModuleSlotNum + ClassCursor;
			CandidateNum += Candidates.Num();
		}

		StepVersePaths.Reset();
		StepHeaders.Reset();
		const int32 EndIndex = FMath::Min(CandidateIndex + GetStepNum(), Candidates.Num());
		for (; CandidateIndex < EndIndex; ++CandidateIndex)
		{
			if (PassesRootsAndText(Request, Candidates[CandidateIndex]))
			{
				StepVersePaths.Add(MoveTemp(Candidates[CandidateIndex]));
			}
		}

		// Headers rather than GetVersePathKind: a header is read with no class extracted and no parent path built.
		CodeModel.Query().GatherClassHeaders(StepVersePaths, StepHeaders);

		// The headers come in the order of the paths, less the paths that have none.
		int32 HeaderIndex = 0;
		for (UE::Core::FVersePath& ClassVersePath : StepVersePaths)
		{
			// Choice: a class path with no header is listed as a class. Every class of the project's source is one
			// while the last build failed.
			EVersePathKind Kind = EVersePathKind::Class;
			if (StepHeaders.IsValidIndex(HeaderIndex) && StepHeaders[HeaderIndex].VersePath == ClassVersePath)
			{
				Kind = UE::VerseCodeModel::Private::ToVersePathKind(StepHeaders[HeaderIndex].Kind);
				++HeaderIndex;
			}

			if (EnumHasAnyFlags(Request.Kinds, ToListingKind(Kind)) && (!RowFilter || RowFilter(ClassVersePath)))
			{
				Rows.Add(FRow{ MoveTemp(ClassVersePath), Kind });
			}
		}
		return true;
	}

	case EPhase::Sorting:
	{
		if (!SortTask.IsCompleted())
		{
			return false;
		}

		Rows = MoveTemp(SortJob->Rows);
		NameOrder = MoveTemp(SortJob->NameOrder);
		SortSeconds = SortJob->SortSeconds;
		SortJob.Reset();
		SortTask = UE::Tasks::FTask();
		Phase = EPhase::Done;
		return false;
	}
	}

	checkf(false, TEXT("Unhandled read phase %d"), static_cast<int32>(Phase));
	return false;
}

void FRead::BeginClasses(const FVerseCodeModel& CodeModel, const FVerseCodeModelListingRequest& Request)
{
	Candidates.Reset();
	CandidateIndex = 0;
	ClassCursor = INDEX_NONE;

	if (!EnumHasAnyFlags(Request.Kinds, ClassListingKinds))
	{
		BeginSort(Request);
		return;
	}

	if (Request.SubtypeOfVersePath.IsValid())
	{
		// Trap: one call, not sliced. Its time is in the read's longest advance.
		CodeModel.Query().GatherImplementors(Request.SubtypeOfVersePath, Candidates);
		CandidateNum += Candidates.Num();
		TotalSlotNum = Candidates.Num();
		GatheredSlotNum = TotalSlotNum;
	}
	else
	{
		TotalSlotNum = ModuleSlotNum + CodeModel.Query().GetClassVersePathsSlotNum();
		ClassCursor = 0;
	}

	Phase = EPhase::Classes;
}

void FRead::BeginSort(const FVerseCodeModelListingRequest& Request)
{
	SortJob = MakeShared<FSortJob, ESPMode::ThreadSafe>();
	SortJob->Rows = MoveTemp(Rows);
	SortJob->Sort = Request.Sort;
	SortJob->bMakeNameOrder = bMakeNameOrder;
	Rows.Reset();

	if (SortJob->Rows.Num() <= InlineSortMaxNum)
	{
		RunSortJob(*SortJob);
		Rows = MoveTemp(SortJob->Rows);
		NameOrder = MoveTemp(SortJob->NameOrder);
		SortSeconds = SortJob->SortSeconds;
		SortJob.Reset();
		Phase = EPhase::Done;
		return;
	}

	SortTask = UE::Tasks::Launch(UE_SOURCE_LOCATION, [Job = SortJob.ToSharedRef()]()
		{
			RunSortJob(*Job);
		});
	Phase = EPhase::Sorting;
}

} // namespace UE::VerseCodeModel::Private::Listing

struct FVerseCodeModelListing::FImpl
{
	using FRow = UE::VerseCodeModel::Private::Listing::FRow;
	using FRowStore = UE::VerseCodeModel::Private::Listing::FRowStore;
	using FRead = UE::VerseCodeModel::Private::Listing::FRead;

	enum class EPhase : uint8
	{
		/** Nothing to read: the rows are those asked for, or the listing has no model. */
		Idle,
		Start,
		/** Read reads the program for this listing alone. */
		Reading,
		WaitingForIndex,
		/** The rows are being picked from FilterStore, the index. */
		Filtering,
		/** As Filtering, once the first rows are handed over: the ones found go straight behind them. */
		FilteringMore,
	};

	/** Reads again from the start. The rows stay as they are until the new ones are whole. */
	void Restart();

	/** Leaves the listing with no rows and nothing to read. */
	void Detach();

	/** Whether the listing waits for the index, or is about to: one that starts with bIndexEnabled and has no bound. */
	bool NeedsIndex(bool bIndexEnabled) const;

	/**
	 * Reads until DeadlineSeconds, as FPlatformTime::Seconds counts, and one step at least.
	 * @param Index The index when it is whole; null while it is not.
	 */
	void Advance(const FVerseCodeModel& CodeModel, double DeadlineSeconds, bool bIndexEnabled, const TSharedPtr<const FRowStore>& Index);

	/** @return Whether another step can be taken at once. */
	bool Step(const FVerseCodeModel& CodeModel, bool bIndexEnabled, const TSharedPtr<const FRowStore>& Index);

	/** Lets go of the worker's walk, which then ends alone. */
	void CancelFilterJob();

	/**
	 * Whether the listing's rows are Index's and nothing else: an edit of the model that leaves Index as it is leaves
	 * them as they are. Not with a row filter, which may ask the model anything, nor for a listing that reads by itself.
	 */
	bool HasOnlyRowsOf(const TSharedPtr<const FRowStore>& Index) const;

	/** Replaces the rows. */
	void Publish(TSharedPtr<const FRowStore> InRowStore, TArray<int32> InRowIds);

	void EndRead(int32 CandidateNum, double SortSeconds, bool bFromIndex);

	const FRow& GetRow(int32 RowIndex) const
	{
		return RowStore->Rows[RowIds[RowIndex]];
	}

	FVerseCodeModelListings* Owner = nullptr;

	FVerseCodeModelListingRequest Request;

	TFunction<bool(const UE::Core::FVersePath&)> RowFilter;

	/** Where the rows are: the index, or a store of this listing's own. Null until the first rows are read. */
	TSharedPtr<const FRowStore> RowStore;

	/** The rows, as indices into RowStore's, in the order of RowsSort. */
	TArray<int32> RowIds;

	/** The order the rows are in, which is the request's only once its rows are read: FindRow searches by it. */
	EVerseCodeModelListingSort RowsSort = EVerseCodeModelListingSort::Name;

	int32 Generation = 0;

	EVerseCodeModelListingState State = EVerseCodeModelListingState::Reading;

	FSimpleMulticastDelegate ChangedEvent;

	/** Whether the rows or the state changed since ChangedEvent was last raised: FVerseCodeModelListings raises it. */
	bool bChangedPending = false;

	EPhase Phase = EPhase::Start;

	FRead Read;

	TSharedPtr<const FRowStore> FilterStore;

	/** How many of FilterStore's rows, in the request's order, are filtered so far. */
	int32 FilterNum = 0;

	/** The worker's walk of FilterStore; null when none is under way. */
	TSharedPtr<UE::VerseCodeModel::Private::Listing::FFilterJob, ESPMode::ThreadSafe> FilterJob;

	/** The stretch of FilterJob whose chunks are being taken: the ones before it are all in the rows. */
	int32 FilterRangeIndex = 0;

	/** The chunks taken from FilterJob, those from FilterChunkIndex still to go through the row filter and into the rows. */
	TArray<UE::VerseCodeModel::Private::Listing::FFilterChunk> FilterChunks;

	int32 FilterChunkIndex = 0;

	/**
	 * Whether the stretch at FilterRangeIndex has not been asked for its chunks yet: it may have some ready, so another
	 * step is worth taking at once rather than at the next advance.
	 */
	bool bFilterRangeUnasked = false;

	/** Whether FilterJob had ended when its chunks were last taken: no chunk comes after FilterChunks. */
	bool bFilterJobEnded = false;

	double FilterWalkSeconds = 0.0;

	TArray<int32> PendingRowIds;

	double ReadStartSeconds = 0.0;

	/** From ReadStartSeconds to the rows being replaced. */
	double FirstRowsSeconds = 0.0;

	double ReadWorkSeconds = 0.0;

	double LongestAdvanceSeconds = 0.0;

	int32 AdvanceNum = 0;

	/** When the last advance of this read ended, and what the frames spent between its advances: the rest of the frame, not the listing. */
	double LastAdvanceEndSeconds = 0.0;

	double GapSeconds = 0.0;

	double LongestGapSeconds = 0.0;

	/** The advance the longest gap came before, counted from zero. */
	int32 LongestGapAdvance = 0;

	/** The gaps of more than 25 ms: frames that were long for a reason other than the listing. */
	int32 LongGapNum = 0;
};

void FVerseCodeModelListing::FImpl::Restart()
{
	if (Owner == nullptr)
	{
		return;
	}

	Phase = EPhase::Start;
	Read.Reset();
	CancelFilterJob();
	FilterStore.Reset();
	FilterNum = 0;
	PendingRowIds.Reset();

	if (State != EVerseCodeModelListingState::Reading)
	{
		State = EVerseCodeModelListingState::Reading;
		bChangedPending = true;
	}
}

void FVerseCodeModelListing::FImpl::Detach()
{
	Owner = nullptr;
	Phase = EPhase::Idle;
	Read.Reset();
	CancelFilterJob();
	FilterStore.Reset();
	PendingRowIds.Empty();
	RowStore.Reset();
	RowIds.Empty();
	++Generation;
	State = EVerseCodeModelListingState::Ready;
	bChangedPending = false;
}

void FVerseCodeModelListing::FImpl::CancelFilterJob()
{
	if (FilterJob.IsValid())
	{
		FilterJob->bCancelled.store(true, std::memory_order_relaxed);
		FilterJob.Reset();
	}

	FilterChunks.Reset();
	FilterChunkIndex = 0;
	FilterRangeIndex = 0;
	bFilterRangeUnasked = false;
	bFilterJobEnded = false;
}

bool FVerseCodeModelListing::FImpl::HasOnlyRowsOf(const TSharedPtr<const FRowStore>& Index) const
{
	if (RowFilter || Request.SubtypeOfVersePath.IsValid())
	{
		return false;
	}

	switch (Phase)
	{
	case EPhase::Idle:
		return RowStore == Index;

	case EPhase::Start:
	case EPhase::Reading:
		return false;

	case EPhase::WaitingForIndex:
		return true;

	case EPhase::Filtering:
	case EPhase::FilteringMore:
		return FilterStore == Index;
	}

	checkf(false, TEXT("Unhandled listing phase %d"), static_cast<int32>(Phase));
	return false;
}

bool FVerseCodeModelListing::FImpl::NeedsIndex(bool bIndexEnabled) const
{
	// Choice: a bound's rows come from GatherImplementors, which is not a read of the whole program.
	return bIndexEnabled && !Request.SubtypeOfVersePath.IsValid() && (Phase == EPhase::Start || Phase == EPhase::WaitingForIndex);
}

void FVerseCodeModelListing::FImpl::Advance(
	const FVerseCodeModel& CodeModel,
	double DeadlineSeconds,
	bool bIndexEnabled,
	const TSharedPtr<const FRowStore>& Index)
{
	if (Phase == EPhase::Idle)
	{
		return;
	}

	const double AdvanceStartSeconds = FPlatformTime::Seconds();

	// Not for the advance a read starts in: its Start step resets these.
	if (Phase != EPhase::Start && AdvanceNum > 0)
	{
		const double Gap = AdvanceStartSeconds - LastAdvanceEndSeconds;
		GapSeconds += Gap;
		LongGapNum += Gap > 0.025 ? 1 : 0;
		if (Gap > LongestGapSeconds)
		{
			LongestGapSeconds = Gap;
			LongestGapAdvance = AdvanceNum;
		}
	}

	bool bCanStep = true;
	do
	{
		bCanStep = Step(CodeModel, bIndexEnabled, Index);
	}
	while (bCanStep && FPlatformTime::Seconds() < DeadlineSeconds);

	LastAdvanceEndSeconds = FPlatformTime::Seconds();
	const double AdvanceSeconds = LastAdvanceEndSeconds - AdvanceStartSeconds;
	ReadWorkSeconds += AdvanceSeconds;
	LongestAdvanceSeconds = FMath::Max(LongestAdvanceSeconds, AdvanceSeconds);
	++AdvanceNum;
}

bool FVerseCodeModelListing::FImpl::Step(const FVerseCodeModel& CodeModel, bool bIndexEnabled, const TSharedPtr<const FRowStore>& Index)
{
	using namespace UE::VerseCodeModel::Private::Listing;

	switch (Phase)
	{
	case EPhase::Idle:
		return false;

	case EPhase::Start:
	{
		ReadStartSeconds = FPlatformTime::Seconds();
		ReadWorkSeconds = 0.0;
		LongestAdvanceSeconds = 0.0;
		AdvanceNum = 0;
		GapSeconds = 0.0;
		LongestGapSeconds = 0.0;
		LongestGapAdvance = 0;
		LongGapNum = 0;
		FilterWalkSeconds = 0.0;

		if (NeedsIndex(bIndexEnabled))
		{
			Phase = EPhase::WaitingForIndex;
		}
		else
		{
			Read.Begin(/*bInMakeNameOrder*/ false);
			Phase = EPhase::Reading;
		}
		return true;
	}

	case EPhase::Reading:
	{
		const bool bCanStep = Read.Step(CodeModel, Request, RowFilter);
		if (Read.Phase != FRead::EPhase::Done)
		{
			return bCanStep;
		}

		const TSharedRef<FRowStore> OwnStore = MakeShared<FRowStore>();
		OwnStore->Rows = MoveTemp(Read.Rows);

		TArray<int32> OwnRowIds;
		OwnRowIds.SetNumUninitialized(OwnStore->Rows.Num());
		for (int32 RowIndex = 0; RowIndex < OwnRowIds.Num(); ++RowIndex)
		{
			OwnRowIds[RowIndex] = RowIndex;
		}

		const int32 CandidateNum = Read.CandidateNum;
		const double SortSeconds = Read.SortSeconds;
		Read.Reset();
		Publish(OwnStore, MoveTemp(OwnRowIds));
		EndRead(CandidateNum, SortSeconds, /*bFromIndex*/ false);
		return false;
	}

	case EPhase::WaitingForIndex:
	{
		if (!bIndexEnabled)
		{
			Phase = EPhase::Start;
			return true;
		}

		if (!Index.IsValid())
		{
			return false;
		}

		FilterStore = Index;
		FilterNum = 0;
		PendingRowIds.Reset();
		FilterWalkSeconds = 0.0;

		CancelFilterJob();
		FilterJob = MakeShared<FFilterJob, ESPMode::ThreadSafe>();
		FilterJob->Store = Index;
		FilterJob->Request = Request;
		FilterJob->StepNum = GetStepNum();
		LaunchFilterJob(FilterJob.ToSharedRef());

		Phase = EPhase::Filtering;
		return true;
	}

	case EPhase::Filtering:
	case EPhase::FilteringMore:
	{
		if (FilterChunkIndex == FilterChunks.Num() && !bFilterJobEnded)
		{
			FilterChunks.Reset();
			FilterChunkIndex = 0;
			bFilterRangeUnasked = false;
			bool bStretchEnded = false;

			FFilterRange& Range = *FilterJob->Ranges[FilterRangeIndex];
			{
				// The chunks and the end are read together, so that no chunk is left behind an end already seen.
				const FScopeLock ScopeLock(&Range.Lock);
				Swap(FilterChunks, Range.Chunks);
				bStretchEnded = Range.bEnded;
				if (bStretchEnded)
				{
					FilterWalkSeconds = FMath::Max(FilterWalkSeconds, Range.EndSeconds - FilterJob->StartSeconds);
				}
			}

			if (bStretchEnded)
			{
				if (FilterRangeIndex + 1 < FilterJob->Ranges.Num())
				{
					++FilterRangeIndex;
					bFilterRangeUnasked = true;
				}
				else
				{
					bFilterJobEnded = true;
				}
			}
		}

		// The index is walked in the request's order, so the rows found are in order as they are found. One chunk a
		// step: a chunk is one step of the worker's walk, and the row filter's time is the listing's own.
		TArray<int32>& FoundRowIds = Phase == EPhase::FilteringMore ? RowIds : PendingRowIds;
		const int32 FoundNumBefore = FoundRowIds.Num();
		if (FilterChunkIndex < FilterChunks.Num())
		{
			FFilterChunk& Chunk = FilterChunks[FilterChunkIndex];
			if (RowFilter)
			{
				const FRowStore& Store = *FilterStore;
				for (const int32 RowId : Chunk.RowIds)
				{
					if (RowFilter(Store.Rows[RowId].VersePath))
					{
						FoundRowIds.Add(RowId);
					}
				}
			}
			else
			{
				FoundRowIds.Append(Chunk.RowIds);
			}

			FilterNum = Chunk.WalkedNum;
			++FilterChunkIndex;
		}

		const bool bHasChunk = FilterChunkIndex < FilterChunks.Num();
		const bool bEnded = bFilterJobEnded && !bHasChunk;
		const bool bCanStep = bHasChunk || bFilterRangeUnasked;
		if (Phase == EPhase::Filtering)
		{
			if (!bEnded && (Request.FirstRowNum == 0 || PendingRowIds.Num() < Request.FirstRowNum))
			{
				// With no chunk in hand a worker is waited for: the next advance asks again.
				return bCanStep;
			}

			Publish(FilterStore, MoveTemp(PendingRowIds));
			if (!bEnded)
			{
				State = EVerseCodeModelListingState::ReadingMore;
				Phase = EPhase::FilteringMore;
				return bCanStep;
			}
		}
		else if (FoundRowIds.Num() != FoundNumBefore)
		{
			bChangedPending = true;
		}

		if (!bEnded)
		{
			return bCanStep;
		}

		CancelFilterJob();
		FilterStore.Reset();
		EndRead(FilterNum, 0.0, /*bFromIndex*/ true);
		return false;
	}
	}

	checkf(false, TEXT("Unhandled listing phase %d"), static_cast<int32>(Phase));
	return false;
}

void FVerseCodeModelListing::FImpl::Publish(TSharedPtr<const FRowStore> InRowStore, TArray<int32> InRowIds)
{
	RowStore = MoveTemp(InRowStore);
	RowIds = MoveTemp(InRowIds);
	PendingRowIds.Reset();
	RowsSort = Request.Sort;
	++Generation;
	bChangedPending = true;
	FirstRowsSeconds = FPlatformTime::Seconds() - ReadStartSeconds;
}

void FVerseCodeModelListing::FImpl::EndRead(int32 CandidateNum, double SortSeconds, bool bFromIndex)
{
	State = EVerseCodeModelListingState::Ready;
	Phase = EPhase::Idle;
	bChangedPending = true;

	UE_LOGF(LogVerseCodeModel, Log,
		"Verse listing: %d row(s) of %d path(s) %ls (kinds 0x%x, %d root(s), bound '%ls', text '%ls', first rows %d): %.3f s of work over %d advance(s), the longest %.3f s, the first rows after %.3f s, %.3f s in all, sorted in %.3f s, the index walked by workers in %.3f s. Between advances: %.3f s, the longest %.3f s before advance %d, %d of over 25 ms.",
		RowIds.Num(), CandidateNum, bFromIndex ? TEXT("filtered from the index") : TEXT("read"),
		static_cast<uint32>(Request.Kinds), Request.RootVersePaths.Num(), *Request.SubtypeOfVersePath, *Request.TextFilter, Request.FirstRowNum,
		ReadWorkSeconds, AdvanceNum, LongestAdvanceSeconds, FirstRowsSeconds, FPlatformTime::Seconds() - ReadStartSeconds, SortSeconds, FilterWalkSeconds,
		GapSeconds, LongestGapSeconds, LongestGapAdvance, LongGapNum);
}

FVerseCodeModelListing::FVerseCodeModelListing(FVerseCodeModelListings& InOwner, FVerseCodeModelListingRequest InRequest)
	: Impl(MakeUnique<FImpl>())
{
	Impl->Owner = &InOwner;
	Impl->Request = MoveTemp(InRequest);
	InOwner.Register(*this);
}

FVerseCodeModelListing::~FVerseCodeModelListing()
{
	check(IsInGameThread());

	Impl->CancelFilterJob();

	if (Impl->Owner != nullptr)
	{
		Impl->Owner->Unregister(*this);
	}
}

void FVerseCodeModelListing::SetRequest(FVerseCodeModelListingRequest InRequest)
{
	check(IsInGameThread());

	if (Impl->Request == InRequest)
	{
		return;
	}

	Impl->Request = MoveTemp(InRequest);
	Impl->Restart();
}

void FVerseCodeModelListing::SetRowFilter(TFunction<bool(const UE::Core::FVersePath&)> InRowFilter)
{
	check(IsInGameThread());

	Impl->RowFilter = MoveTemp(InRowFilter);
	Impl->Restart();
}

EVerseCodeModelListingState FVerseCodeModelListing::GetState() const
{
	check(IsInGameThread());
	return Impl->State;
}

FVerseCodeModelListingProgress FVerseCodeModelListing::GetProgress() const
{
	check(IsInGameThread());

	FVerseCodeModelListingProgress Progress;
	switch (Impl->Phase)
	{
	case FImpl::EPhase::Idle:
	case FImpl::EPhase::Start:
		return Progress;

	case FImpl::EPhase::Reading:
		return Impl->Read.GetProgress();

	case FImpl::EPhase::WaitingForIndex:
		return Impl->Owner != nullptr ? Impl->Owner->GetIndexProgress() : Progress;

	case FImpl::EPhase::Filtering:
	case FImpl::EPhase::FilteringMore:
		Progress.ReadNum = Impl->FilterNum;
		Progress.TotalNum = Impl->FilterStore->Rows.Num();
		return Progress;
	}

	checkf(false, TEXT("Unhandled listing phase %d"), static_cast<int32>(Impl->Phase));
	return Progress;
}

int32 FVerseCodeModelListing::GetGeneration() const
{
	check(IsInGameThread());
	return Impl->Generation;
}

int32 FVerseCodeModelListing::Num() const
{
	check(IsInGameThread());
	return Impl->RowIds.Num();
}

UE::Core::FVersePath FVerseCodeModelListing::GetVersePath(int32 RowIndex) const
{
	check(IsInGameThread());
	return Impl->GetRow(RowIndex).VersePath;
}

EVersePathKind FVerseCodeModelListing::GetVersePathKind(int32 RowIndex) const
{
	check(IsInGameThread());
	return Impl->GetRow(RowIndex).Kind;
}

FVerseCodeModelClassHeader FVerseCodeModelListing::GetClassHeader(int32 RowIndex) const
{
	check(IsInGameThread());

	const FImpl::FRow& Row = Impl->GetRow(RowIndex);
	if (Impl->Owner == nullptr || Row.Kind == EVersePathKind::Module)
	{
		return FVerseCodeModelClassHeader();
	}

	TArray<FVerseCodeModelClassHeader> Headers;
	Impl->Owner->CodeModel.Query().GatherClassHeaders(MakeArrayView(&Row.VersePath, 1), Headers);
	return Headers.IsEmpty() ? FVerseCodeModelClassHeader() : MoveTemp(Headers[0]);
}

int32 FVerseCodeModelListing::FindRow(const UE::Core::FVersePath& VersePath) const
{
	check(IsInGameThread());

	if (!VersePath.IsValid() || !Impl->RowStore.IsValid())
	{
		return INDEX_NONE;
	}

	const FImpl::FRowStore& Store = *Impl->RowStore;
	const EVerseCodeModelListingSort Sort = Impl->RowsSort;
	const int32 RowIndex = Algo::LowerBoundBy(Impl->RowIds, VersePath,
		[&Store](int32 RowId) -> const UE::Core::FVersePath&
		{
			return Store.Rows[RowId].VersePath;
		},
		[Sort](const UE::Core::FVersePath& Left, const UE::Core::FVersePath& Right)
		{
			return UE::VerseCodeModel::Private::Listing::IsVersePathBefore(Sort, Left, Right);
		});

	return Impl->RowIds.IsValidIndex(RowIndex) && Impl->GetRow(RowIndex).VersePath == VersePath ? RowIndex : INDEX_NONE;
}

FSimpleMulticastDelegate& FVerseCodeModelListing::OnChanged()
{
	check(IsInGameThread());
	return Impl->ChangedEvent;
}

struct FVerseCodeModelListings::FIndexState
{
	using FRowStore = UE::VerseCodeModel::Private::Listing::FRowStore;
	using FRead = UE::VerseCodeModel::Private::Listing::FRead;

	FIndexState()
	{
		Request.Kinds = EVerseCodeModelListingKinds::Module | EVerseCodeModelListingKinds::Class
			| EVerseCodeModelListingKinds::Interface | EVerseCodeModelListingKinds::Struct;
		Request.Sort = EVerseCodeModelListingSort::VersePath;
	}

	void Reset()
	{
		Index.Reset();
		Read.Reset();
	}

	/** Every module and class, by Verse path. */
	FVerseCodeModelListingRequest Request;

	/** Null until its read ends, and again once the model changed. */
	TSharedPtr<const FRowStore> Index;

	/** Not Idle while the index is being read. */
	FRead Read;

	FRead::FRowFilter NoRowFilter;

	double ReadStartSeconds = 0.0;

	double ReadWorkSeconds = 0.0;

	double LongestAdvanceSeconds = 0.0;

	int32 AdvanceNum = 0;
};

FVerseCodeModelListings::FVerseCodeModelListings(FVerseCodeModel& InCodeModel)
	: CodeModel(InCodeModel)
	, IndexState(MakeUnique<FIndexState>())
{
}

FVerseCodeModelListings::~FVerseCodeModelListings() = default;

TUniquePtr<FVerseCodeModelListing> FVerseCodeModelListings::Open(FVerseCodeModelListingRequest Request)
{
	check(IsInGameThread());
	return TUniquePtr<FVerseCodeModelListing>(new FVerseCodeModelListing(*this, MoveTemp(Request)));
}

void FVerseCodeModelListings::Advance(double BudgetSeconds)
{
	check(IsInGameThread());

	if (CodeModel.GetState() == EVerseCodeModelState::Building)
	{
		bHeldForBuild = true;
		return;
	}

	if (bHeldForBuild)
	{
		// Whatever was read before or during the build is of a program that is gone, and so is its cursor.
		bHeldForBuild = false;
		RestartAll();
	}

	const double DeadlineSeconds = FPlatformTime::Seconds() + BudgetSeconds;

	const bool bIndexEnabled = UE::VerseCodeModel::Private::Listing::CVarEnableListingCache.GetValueOnGameThread();
	if (!bIndexEnabled)
	{
		IndexState->Reset();
	}
	else if (!IndexState->Index.IsValid())
	{
		for (const FVerseCodeModelListing* Listing : Listings)
		{
			if (Listing->Impl->NeedsIndex(bIndexEnabled))
			{
				AdvanceIndex(DeadlineSeconds);
				break;
			}
		}
	}

	// A copy: a listener of a listing's OnChanged may open a listing or destroy one, this one included.
	TArray<FVerseCodeModelListing*, TInlineAllocator<8>> ListingsToAdvance;
	ListingsToAdvance.Reserve(Listings.Num());
	for (int32 Offset = 0; Offset < Listings.Num(); ++Offset)
	{
		ListingsToAdvance.Add(Listings[(FirstListingIndex + Offset) % Listings.Num()]);
	}
	FirstListingIndex = Listings.IsEmpty() ? 0 : (FirstListingIndex + 1) % Listings.Num();

	for (FVerseCodeModelListing* Listing : ListingsToAdvance)
	{
		if (!Listings.Contains(Listing))
		{
			continue;
		}

		FVerseCodeModelListing::FImpl& ListingImpl = *Listing->Impl;

		// A copy of the pointer: a listener below may edit the model, which drops the index.
		const TSharedPtr<const FIndexState::FRowStore> Index = IndexState->Index;
		ListingImpl.Advance(CodeModel, DeadlineSeconds, bIndexEnabled, Index);
		if (ListingImpl.bChangedPending)
		{
			ListingImpl.bChangedPending = false;

			// A copy: the listener may destroy the listing, and its delegate with it.
			const FSimpleMulticastDelegate ChangedEvent = ListingImpl.ChangedEvent;
			ChangedEvent.Broadcast();
		}
	}
}

void FVerseCodeModelListings::AdvanceIndex(double DeadlineSeconds)
{
	using namespace UE::VerseCodeModel::Private::Listing;

	FIndexState& State = *IndexState;
	const double AdvanceStartSeconds = FPlatformTime::Seconds();

	if (State.Read.Phase == FRead::EPhase::Idle)
	{
		State.Read.Begin(/*bInMakeNameOrder*/ true);
		State.ReadStartSeconds = AdvanceStartSeconds;
		State.ReadWorkSeconds = 0.0;
		State.LongestAdvanceSeconds = 0.0;
		State.AdvanceNum = 0;
	}

	bool bCanStep = true;
	do
	{
		bCanStep = State.Read.Step(CodeModel, State.Request, State.NoRowFilter);
	}
	while (bCanStep && FPlatformTime::Seconds() < DeadlineSeconds);

	const double AdvanceSeconds = FPlatformTime::Seconds() - AdvanceStartSeconds;
	State.ReadWorkSeconds += AdvanceSeconds;
	State.LongestAdvanceSeconds = FMath::Max(State.LongestAdvanceSeconds, AdvanceSeconds);
	++State.AdvanceNum;

	if (State.Read.Phase != FRead::EPhase::Done)
	{
		return;
	}

	const TSharedRef<FRowStore> Store = MakeShared<FRowStore>();
	Store->Rows = MoveTemp(State.Read.Rows);
	Store->NameOrder = MoveTemp(State.Read.NameOrder);
	const int32 CandidateNum = State.Read.CandidateNum;
	const double SortSeconds = State.Read.SortSeconds;
	State.Read.Reset();
	State.Index = Store;

	SIZE_T PathTextSize = 0;
	for (const FRow& Row : Store->Rows)
	{
		PathTextSize += Row.VersePath.ToString().GetAllocatedSize();
	}

	UE_LOGF(LogVerseCodeModel, Log,
		"Verse listing index: %d path(s) of %d read, %.1f MB (%.1f MB of it path text): %.3f s of work over %d advance(s), the longest %.3f s, %.3f s in all, sorted both ways in %.3f s.",
		Store->Rows.Num(), CandidateNum,
		static_cast<double>(Store->Rows.GetAllocatedSize() + Store->NameOrder.GetAllocatedSize() + PathTextSize) / (1024.0 * 1024.0),
		static_cast<double>(PathTextSize) / (1024.0 * 1024.0),
		State.ReadWorkSeconds, State.AdvanceNum, State.LongestAdvanceSeconds, FPlatformTime::Seconds() - State.ReadStartSeconds, SortSeconds);
}

FVerseCodeModelListingProgress FVerseCodeModelListings::GetIndexProgress() const
{
	return IndexState->Read.GetProgress();
}

void FVerseCodeModelListings::Register(FVerseCodeModelListing& Listing)
{
	Listings.Add(&Listing);
	UpdateSubscriptions();
}

void FVerseCodeModelListings::Unregister(FVerseCodeModelListing& Listing)
{
	Listings.RemoveSingle(&Listing);
	UpdateSubscriptions();
}

void FVerseCodeModelListings::DetachAll()
{
	check(IsInGameThread());

	IndexState->Reset();

	// Copies of the delegates: a listener may destroy any of the listings.
	TArray<FSimpleMulticastDelegate> ChangedEvents;
	ChangedEvents.Reserve(Listings.Num());
	for (FVerseCodeModelListing* Listing : Listings)
	{
		Listing->Impl->Detach();
		ChangedEvents.Add(Listing->Impl->ChangedEvent);
	}

	Listings.Reset();
	UpdateSubscriptions();

	for (const FSimpleMulticastDelegate& ChangedEvent : ChangedEvents)
	{
		ChangedEvent.Broadcast();
	}
}

void FVerseCodeModelListings::RestartAll()
{
	IndexState->Reset();

	for (FVerseCodeModelListing* Listing : Listings)
	{
		Listing->Impl->Restart();
	}
}

void FVerseCodeModelListings::HandleModelEdited(const UE::Core::FVersePath& VersePath)
{
	using namespace UE::VerseCodeModel::Private::Listing;

	// Choice: the index is not patched. It is kept when the edit leaves the path it is announced for as the index has
	// it, which is every edit inside a class or a module, and made again when a class came, went or changed kind.
	// Trap: OnModelEdited is raised for the new path of a renamed class and for no module added or removed, so this
	// compares one path and nothing around it.
	const TSharedPtr<const FRowStore> Index = IndexState->Index;
	bool bIndexIsCurrent = false;
	if (Index.IsValid())
	{
		const int32 RowIndex = Algo::LowerBoundBy(Index->Rows, VersePath,
			[](const FRow& Row) -> const UE::Core::FVersePath&
			{
				return Row.VersePath;
			},
			[](const UE::Core::FVersePath& Left, const UE::Core::FVersePath& Right)
			{
				return IsVersePathBefore(EVerseCodeModelListingSort::VersePath, Left, Right);
			});
		const FRow* const IndexRow = Index->Rows.IsValidIndex(RowIndex) && Index->Rows[RowIndex].VersePath == VersePath ? &Index->Rows[RowIndex] : nullptr;

		if (CodeModel.Query().HasVersePath(VersePath))
		{
			// As the read has it: a class with no header is listed as a class.
			TArray<FVerseCodeModelClassHeader> Headers;
			CodeModel.Query().GatherClassHeaders(MakeArrayView(&VersePath, 1), Headers);
			const EVersePathKind Kind = Headers.IsEmpty() ? EVersePathKind::Class : UE::VerseCodeModel::Private::ToVersePathKind(Headers[0].Kind);
			bIndexIsCurrent = IndexRow != nullptr && IndexRow->Kind == Kind;
		}
		else
		{
			bIndexIsCurrent = IndexRow == nullptr || IndexRow->Kind == EVersePathKind::Module;
		}
	}

	if (!bIndexIsCurrent)
	{
		RestartAll();
		return;
	}

	for (FVerseCodeModelListing* Listing : Listings)
	{
		if (!Listing->Impl->HasOnlyRowsOf(Index))
		{
			Listing->Impl->Restart();
		}
	}
}

bool FVerseCodeModelListings::Tick(float DeltaSeconds)
{
	Advance(UE::VerseCodeModel::Private::Listing::TickBudgetSeconds);
	return true;
}

void FVerseCodeModelListings::UpdateSubscriptions()
{
	const bool bWanted = !Listings.IsEmpty();
	if (bWanted == TickerHandle.IsValid())
	{
		return;
	}

	if (bWanted)
	{
		TickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateRaw(this, &FVerseCodeModelListings::Tick));
		ModelChangedHandle = CodeModel.Event().OnModelChanged().AddRaw(this, &FVerseCodeModelListings::RestartAll);
		ModelEditedHandle = CodeModel.Event().OnModelEdited().AddRaw(this, &FVerseCodeModelListings::HandleModelEdited);
		BuildStartingHandle = CodeModel.Event().OnBuildStarting().AddRaw(this, &FVerseCodeModelListings::RestartAll);
		return;
	}

	// Trap: with no listing open nothing listens to the model, so an index kept past this point would go stale unseen.
	IndexState->Reset();

	FTSTicker::GetCoreTicker().RemoveTicker(TickerHandle);
	TickerHandle.Reset();
	CodeModel.Event().OnModelChanged().Remove(ModelChangedHandle);
	ModelChangedHandle.Reset();
	CodeModel.Event().OnModelEdited().Remove(ModelEditedHandle);
	ModelEditedHandle.Reset();
	CodeModel.Event().OnBuildStarting().Remove(BuildStartingHandle);
	BuildStartingHandle.Reset();
}
