// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GpuScopeWalk.h"

#include "Containers/Map.h"

namespace
{

// Where a record is, seen from the pass level of its queue
enum class EGpuPassRole : uint8
{
	AboveScene, // a Frame breadcrumb, or a scope with a pass parent inside: its children can be scopes outside
	SceneScope, // a pass parent: its children are at the pass level
	Wrapper,    // looked through: its children are at the pass level
	Row,        // a counted instance: a pass, or a scope outside the pass parents
	InsideRow,  // under a counted instance, or a draw at their level
};

// The walk state of a record: its role, and the row of the counted instance that holds it
struct FGpuPassWalkState
{
	EGpuPassRole Role = EGpuPassRole::AboveScene;
	int32 RowIndex = INDEX_NONE; // INDEX_NONE: in no counted instance
	bool bOutside = false;       // the row is in FGpuPassQueueSummary::OutsideRows
};

// True when the record has a pass inside: a scope that is not a draw and not a structural scope, as a direct child or
// under structural children.
bool HasPassInside(const FGpuData& GpuData, const FGpuBreadcrumbRecords& Records, int32 Index)
{
	// The record and its open structural descendants: a child of one of them is seen from the record.
	TArray<int32, TInlineAllocator<8>> Seen;
	Seen.Add(Index);
	// The subtree of a record ends at the first later record whose parent is before it.
	for (int32 Child = Index + 1; Child < Records.Num() && Records[Child].ParentIndex >= Index; ++Child)
	{
		while (Seen.Last() > Records[Child].ParentIndex)
		{
			Seen.Pop(EAllowShrinking::No);
		}
		if (Seen.Last() != Records[Child].ParentIndex)
		{
			continue; // under a scope that is not seen through
		}
		const EGpuScopeKind Kind = GpuData.ScopeNames.GetKind(Records[Child].NameId);
		if (Kind == EGpuScopeKind::Structural)
		{
			Seen.Add(Child);
		}
		else if (Kind != EGpuScopeKind::Draw)
		{
			return true;
		}
	}
	return false;
}

// The first scope under the record, at any depth, that is a pass parent (a scene scope, or a Frame breadcrumb on a
// queue with no scene scope); INDEX_NONE when there is none.
int32 FindPassParentInside(const FGpuData& GpuData, const FGpuQueueInfo& Queue, const FGpuBreadcrumbRecords& Records, int32 Index)
{
	for (int32 Child = Index + 1; Child < Records.Num() && Records[Child].ParentIndex >= Index; ++Child)
	{
		if (Queue.PassParentTimerIds.Contains(GpuData.ScopeNames.Names[Records[Child].NameId].TimerId))
		{
			return Child;
		}
	}
	return INDEX_NONE;
}

} // namespace

FGpuPassQueueSummary ComputePassSummary(const FGpuData& GpuData, int32 QueueIndex, int32 FrameBegin, int32 FrameEnd, const FString& Filter)
{
	const FGpuQueueInfo& Queue = GpuData.Queues[QueueIndex];
	const FGpuScopeNames& Names = GpuData.ScopeNames;
	const FGpuBreadcrumbRecords* Records = GpuData.Breadcrumbs.Find(Queue.QueueId);
	FGpuIntervalCursor Cursor(GpuData.WorkIntervals.Find(Queue.QueueId));
	FGpuPassQueueSummary Summary;
	// By display id. INDEX_NONE: the name does not match the filter
	TMap<uint32, int32> PassRowByDisplayId;
	TMap<uint32, int32> OutsideRowByDisplayId;

	// The last pass parent found under a record, and the scopes between that record and it, the nearest to the pass
	// parent first.
	int32 FoundPassParent = INDEX_NONE;
	TArray<int32> PathToPassParent;
	// True when the record has a pass parent inside. It searches only for a record after the found pass parent. A
	// record before it has a pass parent inside only when it is the next one on the path, so the records must be
	// asked in begin order.
	auto HasPassParentInside = [&GpuData, &Queue, Records, &FoundPassParent, &PathToPassParent](int32 Index)
	{
		if (Index < FoundPassParent)
		{
			const bool bOnPath = !PathToPassParent.IsEmpty() && PathToPassParent.Last() == Index;
			if (bOnPath)
			{
				PathToPassParent.Pop(EAllowShrinking::No);
			}
			return bOnPath;
		}
		const int32 Found = FindPassParentInside(GpuData, Queue, *Records, Index);
		if (Found == INDEX_NONE)
		{
			return false;
		}
		FoundPassParent = Found;
		PathToPassParent.Reset();
		for (int32 PathIndex = (*Records)[Found].ParentIndex; PathIndex != Index; PathIndex = (*Records)[PathIndex].ParentIndex)
		{
			PathToPassParent.Add(PathIndex);
		}
		return true;
	};

	auto Visit = [&Queue, &Names, &GpuData, Records, &Filter, &Cursor, &Summary, &PassRowByDisplayId, &OutsideRowByDisplayId, &HasPassParentInside]
		(int32 Index, const FGpuBreadcrumb& Record, int32 FrameIndex, const FGpuPassWalkState* Parent)
	{
		const bool bInFrames = FrameIndex != INDEX_NONE;
		Summary.bHasScopes |= bInFrames;
		const EGpuPassRole ParentRole = Parent ? Parent->Role : EGpuPassRole::AboveScene;
		const EGpuScopeKind Kind = Names.GetKind(Record.NameId);
		const uint32 TimerId = Names.Names[Record.NameId].TimerId;

		FGpuPassWalkState State;
		if (ParentRole == EGpuPassRole::Row || ParentRole == EGpuPassRole::InsideRow)
		{
			State.Role = EGpuPassRole::InsideRow;
			State.RowIndex = Parent->RowIndex;
			State.bOutside = Parent->bOutside;
		}
		else if (ParentRole == EGpuPassRole::AboveScene && Queue.PassParentTimerIds.Contains(TimerId))
		{
			State.Role = EGpuPassRole::SceneScope;
		}
		else if (ParentRole == EGpuPassRole::AboveScene
			&& (Names.FrameTimerIds.Contains(TimerId) || HasPassParentInside(Index)))
		{
			// A Frame breadcrumb is not asked: it is always a root, so it is never on a path.
			State.Role = EGpuPassRole::AboveScene;
		}
		else if (Kind == EGpuScopeKind::Draw)
		{
			// A draw at the pass level is never a pass.
			State.Role = EGpuPassRole::InsideRow;
		}
		else if (ParentRole != EGpuPassRole::AboveScene && (Kind == EGpuScopeKind::Structural
			|| (Kind == EGpuScopeKind::RdgPassName && HasPassInside(GpuData, *Records, Index))))
		{
			State.Role = EGpuPassRole::Wrapper;
		}
		else
		{
			State.Role = EGpuPassRole::Row;
			State.bOutside = ParentRole == EGpuPassRole::AboveScene;
			// An instance counts by its own frame.
			if (bInFrames)
			{
				TArray<FGpuPassRow>& Rows = State.bOutside ? Summary.OutsideRows : Summary.Rows;
				TMap<uint32, int32>& RowByDisplayId = State.bOutside ? OutsideRowByDisplayId : PassRowByDisplayId;
				const uint32 DisplayId = Names.Names[Record.NameId].DisplayId;
				const int32* RowIndex = RowByDisplayId.Find(DisplayId);
				if (!RowIndex)
				{
					const bool bMatches = Filter.IsEmpty() || FCString::Stristr(Names.DisplayNames[DisplayId], *Filter) != nullptr;
					RowIndex = &RowByDisplayId.Add(DisplayId, bMatches ? Rows.AddDefaulted() : INDEX_NONE);
					if (bMatches)
					{
						Rows.Last().DisplayId = DisplayId;
					}
				}
				State.RowIndex = *RowIndex;
				if (State.RowIndex != INDEX_NONE)
				{
					FGpuPassRow& Row = Rows[State.RowIndex];
					const double Seconds = Record.EndTime - Record.StartTime;
					Row.TotalSeconds += Seconds;
					Row.TimePerFrame.Add(FrameIndex, Seconds);
					Cursor.AddOverlap(Record.StartTime, Record.EndTime, Row.BusySeconds, Row.WaitSeconds);
				}
			}
		}

		// A draw under a counted instance counts, in any frame.
		if (Kind == EGpuScopeKind::Draw && State.RowIndex != INDEX_NONE)
		{
			++(State.bOutside ? Summary.OutsideRows : Summary.Rows)[State.RowIndex].DrawCount;
		}
		return State;
	};
	WalkGpuScopes<FGpuPassWalkState>(GpuData, Queue.QueueId, FrameBegin, FrameEnd, Visit);

	for (TArray<FGpuPassRow>* Rows : { &Summary.Rows, &Summary.OutsideRows })
	{
		for (FGpuPassRow& Row : *Rows)
		{
			Row.TimePerFrame.CloseFrame();
		}
		Rows->Sort([&Names](const FGpuPassRow& A, const FGpuPassRow& B)
		{
			if (A.TotalSeconds != B.TotalSeconds)
			{
				return A.TotalSeconds > B.TotalSeconds;
			}
			// By name with no case difference, then by exact text for the names that differ only by case.
			const TCHAR* NameA = Names.DisplayNames[A.DisplayId];
			const TCHAR* NameB = Names.DisplayNames[B.DisplayId];
			const int32 ByName = FCString::Stricmp(NameA, NameB);
			return ByName != 0 ? ByName < 0 : FCString::Strcmp(NameA, NameB) < 0;
		});
	}
	return Summary;
}
