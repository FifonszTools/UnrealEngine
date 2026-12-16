// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GpuEditableProvider.h"

#include "GpuScopeNames.h"
#include "StreamRecords.h"
#include "Algo/BinarySearch.h"
#include "Hash/CityHash.h"
#include "Math/UnrealMathUtility.h"
#include "Templates/TypeHash.h"
#include "TraceServices/Model/AnalysisSession.h"

namespace TraceAnalysisCore
{

// The material, mesh and instance count of a draw. A draw that cannot be read gets GpuUnknownName as material and mesh.
static bool ReadDrawFields(const TraceServices::FMetadataSpec* Spec, TConstArrayView<uint8> Payload,
	FGpuStringStore& Strings, FGpuDrawFields& OutDraw)
{
	// Read by position: a material or mesh name can hold a space, so the display name cannot be split back.
	FString Material, Mesh;
	uint32 Instances = 0;
	const bool bHasLod = Spec && Spec->Format && FCString::Strcmp(Spec->Format, TEXT("%s %s LOD%d (%u instances)")) == 0;
	if (!Spec || !Spec->Format || (!bHasLod && FCString::Strcmp(Spec->Format, TEXT("%s %s (%u instances)")) != 0)
		|| !ReadGpuDrawValues(Payload, bHasLod, Material, Mesh, Instances))
	{
		OutDraw.MaterialId = OutDraw.MeshId = Strings.Store(GpuUnknownName);
		OutDraw.Instances = 0;
		return false;
	}
	OutDraw.MaterialId = Strings.Store(Material);
	OutDraw.MeshId = Strings.Store(Mesh);
	OutDraw.Instances = Instances;
	return true;
}

FGpuEditableProvider::FGpuEditableProvider(TraceServices::IAnalysisSession& InSession, FGpuData& InGpuData)
	: Session(InSession)
	, GpuData(InGpuData)
{
	Timers.AddDefaulted();
	FrameTimers.Add(false);
}

void FGpuEditableProvider::Finalize()
{
	// AddGpuQueue creates a queue with its work and breadcrumb timelines, so FindQueue never returns nullptr here
	TSet<uint32> IncompleteFrames;
	for (TPair<uint32, TUniquePtr<FWorkTimeline>>& Pair : WorkTimelines)
	{
		FWorkTimeline& Timeline = *Pair.Value;
		Timeline.CloseOpenScope();
		IncompleteFrames.Append(Timeline.IncompleteFrames);
		GpuData.EarliestStartTime = FMath::Min(GpuData.EarliestStartTime, Timeline.EarliestStartTime);
		GpuData.LatestEndTime = FMath::Max(GpuData.LatestEndTime, Timeline.LatestEndTime);
		GpuData.NumWorkIntervals += Timeline.NumWorkIntervals;
		GpuData.NumWaitIntervals += Timeline.NumWaitIntervals;
		GpuData.NumWorkEvents += Timeline.NumEvents;
		GpuData.NumFrameZeroIntervals += Timeline.NumFrameZeroIntervals;
		GpuData.WorkIntervals.Add(Pair.Key, MoveTemp(Timeline.Intervals));
		FindQueue(Pair.Key)->Errors.Add(Timeline.Errors);
	}

	// The last readers of the metadata entries are the work timelines above.
	WorkMetadatas.Empty();
	BreadcrumbMetadatas.Empty();

	GpuData.BuildFrames(IncompleteFrames);
	const TArray<FGpuFrameRange>& Regions = GpuData.FrameList.FrameRanges;

	for (const TPair<uint32, TUniquePtr<FBreadcrumbTimeline>>& Pair : BreadcrumbTimelines)
	{
		Pair.Value->CloseOpenScopes();
		FGpuBreadcrumbRecords& Records = GpuData.Breadcrumbs.Add(Pair.Key);
		Pair.Value->MoveRecordsTo(Records);
		TArray<FGpuBreadcrumbFrame>& Runs = GpuData.BreadcrumbFrames.Add(Pair.Key, MoveTemp(Pair.Value->Frames));
		// The pass tools use only the first region: the records that begin after it are not in use, and a scope
		// in use ends at the latest at the end of the region.
		if (Regions.Num() > 1)
		{
			const double RegionEnd = Regions[0].EndTime;
			// The first record that begins at or after the end of the region.
			int32 Begin = 0;
			int32 End = Records.Num();
			while (Begin < End)
			{
				const int32 Middle = Begin + (End - Begin) / 2;
				if (Records[Middle].StartTime < RegionEnd)
				{
					Begin = Middle + 1;
				}
				else
				{
					End = Middle;
				}
			}
			Records.KeepFirst(Begin);
			Runs.SetNum(Algo::LowerBoundBy(Runs, Records.Num(), &FGpuBreadcrumbFrame::FirstRecord));
			for (int32 Index = 0; Index < Records.Num(); ++Index)
			{
				FGpuBreadcrumb& Record = Records[Index];
				Record.EndTime = FMath::Min(Record.EndTime, RegionEnd);
			}
		}

		FGpuDataErrors& Errors = FindQueue(Pair.Key)->Errors;
		for (const TPair<uint32, uint64>& Count : Pair.Value->CountsByTimerId)
		{
			GpuData.NumBreadcrumbs += Count.Value;
			const TCHAR* Name = Count.Key < uint32(Timers.Num()) ? Timers[Count.Key].Name : nullptr;
			// The analyzer names a timer "<unknown>" until its breadcrumb spec arrives.
			if (!Name || !*Name || FCString::Strcmp(Name, TEXT("<unknown>")) == 0)
			{
				Errors.NumUnnamedBreadcrumbs += Count.Value;
			}
			else if (FCString::Strcmp(Name, TEXT("MaterialDrawEvent")) == 0)
			{
				GpuData.NumDrawEventScopes += Count.Value;
			}
			// RDG names this timer only for the scope with the pass name that it adds around each pass when pass names
			// are on. Other RDG scopes are timers with their own names, which the trace cannot tell from other breadcrumbs.
			else if (FCString::Strcmp(Name, TEXT("RDGEvent")) == 0)
			{
				GpuData.NumRdgPassNameScopes += Count.Value;
			}
		}
	}

	for (const TPair<uint32, uint64>& Pair : NumEventsWithNoQueueSpec)
	{
		if (FGpuQueueInfo* Queue = FindQueue(Pair.Key))
		{
			Queue->Errors.NumEventsBeforeQueueSpec += Pair.Value;
		}
		else
		{
			GpuData.NumEventsByUndeclaredQueue.Add(Pair.Key, Pair.Value);
		}
	}

	BuildScopeNames();

	// One scan of the records of each queue, with the final names.
	for (FGpuQueueInfo& Queue : GpuData.Queues)
	{
		const FGpuBreadcrumbRecords* QueueRecords = GpuData.Breadcrumbs.Find(Queue.QueueId);
		if (!QueueRecords)
		{
			continue;
		}
		const FGpuBreadcrumbRecords& Records = *QueueRecords;
		for (int32 Index = 0; Index < Records.Num(); ++Index)
		{
			const FGpuBreadcrumb& Record = Records[Index];
			if (UndecodedNames[Record.NameId])
			{
				++Queue.Errors.NumUndecodedScopeNames;
			}
			if (Queue.PassParentName.IsEmpty() && GpuData.ScopeNames.IsSceneScope(Record.NameId))
			{
				Queue.PassParentName = Timers[GpuData.ScopeNames.Names[Record.NameId].TimerId].Name;
			}
		}

		// The scopes whose children are the passes of this queue: its scene scopes, else its Frame breadcrumbs.
		const bool bHasSceneScope = !Queue.PassParentName.IsEmpty();
		if (!bHasSceneScope && !Records.IsEmpty())
		{
			Queue.PassParentName = GpuFrameTimerName;
		}
		Queue.PassParentTimerIds = bHasSceneScope ? GpuData.ScopeNames.SceneScopeTimerIds : GpuData.ScopeNames.FrameTimerIds;
	}

	for (const FGpuQueueInfo& Queue : GpuData.Queues)
	{
		GpuData.Errors.Add(Queue.Errors);
	}

	WorkTimelines.Empty();
	BreadcrumbTimelines.Empty();
	UndecodedNames.Empty();
	FrameTimers.Empty();
	NumEventsWithNoQueueSpec.Empty();
}

uint32 FGpuEditableProvider::AddTimer(TraceServices::ETimingProfilerTimerType Type)
{
	if (Type == TraceServices::ETimingProfilerTimerType::GpuScope)
	{
		TraceServices::FTimingProfilerTimer& Timer = Timers.AddDefaulted_GetRef();
		Timer.Id = uint32(Timers.Num() - 1);
		Timer.Type = Type;
		FrameTimers.Add(false);
		return Timer.Id;
	}
	return 0;
}

void FGpuEditableProvider::SetTimerName(uint32 TimerId, FStringView Name)
{
	check(TimerId > 0 && TimerId < uint32(Timers.Num()));
	Timers[TimerId].Name = Session.StoreString(Name);
	FrameTimers[TimerId] = Name.Equals(FStringView(GpuFrameTimerName), ESearchCase::CaseSensitive);
}

FGpuQueueInfo* FGpuEditableProvider::FindQueue(uint32 QueueId)
{
	return GpuData.Queues.FindByPredicate([QueueId](const FGpuQueueInfo& Queue) { return Queue.QueueId == QueueId; });
}

bool FGpuEditableProvider::IsGpuWaitTimer(uint32 TimerId) const
{
	const TCHAR* Name = TimerId < uint32(Timers.Num()) ? Timers[TimerId].Name : nullptr;
	return Name && FCString::Strcmp(Name, TEXT("GpuWait")) == 0;
}

void FGpuEditableProvider::SetMetadataSpec(uint32 TimerId, uint32 MetadataSpecId)
{
	check(TimerId > 0 && TimerId < uint32(Timers.Num()));
	Timers[TimerId].MetadataSpecId = MetadataSpecId;
}

uint32 FGpuEditableProvider::AddMetadataSpec(TraceServices::FMetadataSpec&& Spec)
{
	// A spec with the same Format and field name pointers gets the existing id.
	uint32 Hash = PointerHash(Spec.Format);
	for (const TCHAR* Field : Spec.FieldNames)
	{
		Hash ^= PointerHash(Field);
	}

	TArray<uint32> FoundMetadataSpecIds;
	MetadataSpecMap.MultiFind(Hash, FoundMetadataSpecIds);
	for (uint32 FoundMetadataSpecId : FoundMetadataSpecIds)
	{
		const TraceServices::FMetadataSpec& FoundSpec = MetadataSpecs[FoundMetadataSpecId];
		// Pointer compare: the analyzer passes strings from Session.StoreString, so equal text has an equal pointer.
		if (FoundSpec.Format == Spec.Format && FoundSpec.FieldNames == Spec.FieldNames)
		{
			return FoundMetadataSpecId;
		}
	}

	const uint32 MetadataSpecId = uint32(MetadataSpecs.Num());
	MetadataSpecs.Add(MoveTemp(Spec));
	MetadataSpecMap.Add(Hash, MetadataSpecId);
	return MetadataSpecId;
}

const TraceServices::FMetadataSpec* FGpuEditableProvider::GetMetadataSpec(uint32 MetadataSpecId) const
{
	return MetadataSpecId < uint32(MetadataSpecs.Num()) ? &MetadataSpecs[MetadataSpecId] : nullptr;
}

uint32 FGpuEditableProvider::AddMetadata(uint32 MainTimerId, TArray<uint8>&& Metadata)
{
	// Every metadata gets an entry, so the analyzer and the timelines can resolve the timer id.
	// The timer is not known to be GpuWork / GpuWait here (timer names can be shared by breadcrumbs), so the
	// kind is taken from the payload: a {"Frame": N} map is a work payload. Breadcrumb payloads are a sequence of
	// values, never a map.
	uint64 Frame = 0;
	if (FindCborMapUint(Metadata.GetData(), Metadata.Num(), "Frame", Frame))
	{
		if (uint32(WorkMetadatas.Num()) >= BreadcrumbMetadataBit)
		{
			return MainTimerId; // no index left: the scope is counted as one with no metadata
		}
		WorkMetadatas.Add({ MainTimerId, uint32(Frame) });
		return ~uint32(WorkMetadatas.Num() - 1);
	}

	if (uint32(BreadcrumbMetadatas.Num()) >= BreadcrumbMetadataBit)
	{
		return MainTimerId; // no index left: the breadcrumb gets the name of its timer alone
	}
	BreadcrumbMetadatas.AddElement({ MainTimerId, InternScopeName(MainTimerId, Metadata) });
	return ~(uint32(BreadcrumbMetadatas.Num() - 1) | BreadcrumbMetadataBit);
}

const FGpuEditableProvider::FWorkMetadata* FGpuEditableProvider::FindWorkMetadata(uint32 MetadataTimerId) const
{
	const uint32 Index = ~MetadataTimerId; // a timer id gives an index with the top bit set, which is out of range
	return Index < uint32(WorkMetadatas.Num()) ? &WorkMetadatas[Index] : nullptr;
}

const FGpuEditableProvider::FBreadcrumbMetadata* FGpuEditableProvider::FindBreadcrumbMetadata(uint32 MetadataTimerId) const
{
	const uint32 Index = ~MetadataTimerId ^ BreadcrumbMetadataBit;
	return Index < uint32(BreadcrumbMetadatas.Num()) ? &BreadcrumbMetadatas[Index] : nullptr;
}

uint32 FGpuEditableProvider::InternScopeName(uint32 TimerId, TConstArrayView<uint8> Payload)
{
	// The table only holds the names with a payload, so every name id of a chain has its payload in PendingPayloads.
	const uint32 Hash = uint32(CityHash64WithSeed(Payload.GetData(), Payload.Num(), TimerId));
	for (uint32 NameId = PendingNameIds.First(Hash); PendingNameIds.IsValid(NameId); NameId = PendingNameIds.Next(NameId))
	{
		const FPendingScopeName& Pending = PendingNames[NameId];
		if (Pending.TimerId == TimerId && Pending.PayloadSize == uint32(Payload.Num())
			&& FMemory::Memcmp(GetPendingPayload(Pending).GetData(), Payload.GetData(), Payload.Num()) == 0)
		{
			return NameId;
		}
	}

	// Offsets are uint32 and the array is indexed by int32.
	if (int64(PendingPayloads.Num()) + Payload.Num() > MAX_int32)
	{
		return NoName;
	}

	const uint32 NameId = uint32(PendingNames.Num());
	PendingNames.Add({ TimerId, uint32(PendingPayloads.Num()), uint32(Payload.Num()) });
	PendingPayloads.Append(Payload.GetData(), Payload.Num());
	PendingNameIds.Add(Hash, NameId);
	return NameId;
}

uint32 FGpuEditableProvider::ResolveScopeName(uint32 TimerIndex, uint32& OutTimerId)
{
	OutTimerId = GetOriginalTimerIdFromMetadata(TimerIndex);
	if (int32(TimerIndex) < 0)
	{
		const FBreadcrumbMetadata* Entry = FindBreadcrumbMetadata(TimerIndex);
		if (Entry && Entry->NameId != NoName)
		{
			return Entry->NameId;
		}
		// No entry, no stored name, or the entry of a {"Frame": N} payload: one name for all such breadcrumbs.
		if (UnknownNameId == NoName)
		{
			UnknownNameId = uint32(PendingNames.Num());
			PendingNames.Add({ NoName, 0, 0 });
		}
		return UnknownNameId;
	}

	// A breadcrumb with no metadata: one name per timer.
	if (const uint32* NameId = NameIdByTimerId.Find(TimerIndex))
	{
		return *NameId;
	}
	const uint32 NameId = uint32(PendingNames.Num());
	PendingNames.Add({ TimerIndex, 0, 0 });
	NameIdByTimerId.Add(TimerIndex, NameId);
	return NameId;
}

void FGpuEditableProvider::BuildScopeNames()
{
	FGpuScopeNames& Names = GpuData.ScopeNames;
	UndecodedNames.Init(false, PendingNames.Num());
	for (int32 NameId = 0; NameId < PendingNames.Num(); ++NameId)
	{
		const FPendingScopeName& Pending = PendingNames[NameId];
		// The name of the breadcrumbs with no usable metadata entry
		if (Pending.TimerId == NoName)
		{
			Names.Names.Add({ NoName, Names.DisplayNames.Store(GpuUnknownName) });
			Names.DrawFields.AddDefaulted();
			UndecodedNames[NameId] = true;
			continue;
		}

		const TraceServices::FTimingProfilerTimer& Timer = Timers[Pending.TimerId];
		const TraceServices::FMetadataSpec* Spec = Timer.HasValidMetadataSpecId() ? GetMetadataSpec(Timer.MetadataSpecId) : nullptr;
		FString DisplayName;
		const TConstArrayView<uint8> Payload = GetPendingPayload(Pending);
		if (!MakeGpuScopeDisplayName(Timer.Name, Spec ? Spec->Format : nullptr, Payload, DisplayName))
		{
			UndecodedNames[NameId] = true;
		}
		const uint32 DisplayId = Names.DisplayNames.Store(DisplayName);
		Names.Names.Add({ Pending.TimerId, DisplayId });

		FGpuDrawFields& Draw = Names.DrawFields.AddDefaulted_GetRef();
		if (FCString::Strcmp(Timer.Name, TEXT("MaterialDrawEvent")) == 0
			&& !ReadDrawFields(Spec, Payload, Names.DrawStrings, Draw))
		{
			UndecodedNames[NameId] = true;
		}
	}

	Names.DisplayNames.EndStore();
	Names.DrawStrings.EndStore();
	SetScopeKinds(Names);

	PendingNames.Empty();
	PendingPayloads.Empty();
	PendingNameIds.Free();
	NameIdByTimerId.Empty();
}

void FGpuEditableProvider::SetScopeKinds(FGpuScopeNames& Names) const
{
	// Timer names are compared with their case: these are engine names. Entry 0 is the reserved timer, with no name.
	for (int32 TimerId = 1; TimerId < Timers.Num(); ++TimerId)
	{
		const FStringView Name(Timers[TimerId].Name);
		if (Name.Equals(TEXTVIEW("MaterialDrawEvent"), ESearchCase::CaseSensitive))
		{
			Names.KindByTimerId.Add(TimerId, EGpuScopeKind::Draw);
		}
		else if (Name.Equals(TEXTVIEW("RDGEvent"), ESearchCase::CaseSensitive))
		{
			Names.KindByTimerId.Add(TimerId, EGpuScopeKind::RdgPassName);
		}
		else if (Name.StartsWith(TEXTVIEW("ParallelDraw"), ESearchCase::CaseSensitive))
		{
			Names.KindByTimerId.Add(TimerId, EGpuScopeKind::Structural);
		}
		else if (Name.Equals(TEXTVIEW("MobileSceneRender"), ESearchCase::CaseSensitive)
			|| Name.Equals(TEXTVIEW("Scene"), ESearchCase::CaseSensitive))
		{
			Names.SceneScopeTimerIds.Add(TimerId);
		}
		else if (Name.Equals(FStringView(GpuFrameTimerName), ESearchCase::CaseSensitive))
		{
			Names.FrameTimerIds.Add(TimerId);
		}
	}
}

uint32 FGpuEditableProvider::GetOriginalTimerIdFromMetadata(uint32 MetadataTimerId) const
{
	// A timer id is returned as is; a metadata id out of range gives 0.
	if (int32(MetadataTimerId) >= 0)
	{
		return MetadataTimerId;
	}
	if (const FWorkMetadata* Work = FindWorkMetadata(MetadataTimerId))
	{
		return Work->TimerId;
	}
	const FBreadcrumbMetadata* Breadcrumb = FindBreadcrumbMetadata(MetadataTimerId);
	return Breadcrumb ? Breadcrumb->TimerId : 0;
}

uint32 FGpuEditableProvider::GetTimerCount() const
{
	return uint32(Timers.Num());
}

const TraceServices::FTimingProfilerTimer* FGpuEditableProvider::GetTimer(uint32 TimerId) const
{
	TimerId = GetOriginalTimerIdFromMetadata(TimerId);
	return TimerId < uint32(Timers.Num()) ? &Timers[TimerId] : nullptr;
}

TArrayView<uint8> FGpuEditableProvider::GetEditableMetadata(uint32 MetadataTimerId)
{
	// Not called by the GPU analyzer.
	return TArrayView<uint8>();
}

void FGpuEditableProvider::AddGpuQueue(uint32 QueueId, uint8 GPU, uint8 Index, uint8 Type, const TCHAR* Name)
{
	// A queue declared again is ignored. Only the name can differ:
	// GPU, index and type are bits of the queue id.
	if (WorkTimelines.Contains(QueueId))
	{
		FGpuQueueInfo* Queue = FindQueue(QueueId);
		if (!Queue->Name.Equals(Name, ESearchCase::CaseSensitive))
		{
			++Queue->Errors.NumRedeclarations;
		}
		return;
	}

	const FWorkTimeline* WorkTimeline = WorkTimelines.Add(QueueId, MakeUnique<FWorkTimeline>(this)).Get();
	BreadcrumbTimelines.Add(QueueId, MakeUnique<FBreadcrumbTimeline>(this, WorkTimeline));

	FGpuQueueInfo& Queue = GpuData.Queues.AddDefaulted_GetRef();
	Queue.QueueId = QueueId;
	Queue.Gpu = GPU;
	Queue.Index = Index;
	Queue.Type = Type;
	Queue.Name = Name;
}

TraceServices::IEditableTimeline<TraceServices::FTimingProfilerEvent>* FGpuEditableProvider::GetGpuQueueEditableTimeline(uint32 QueueId)
{
	const TUniquePtr<FBreadcrumbTimeline>* Timeline = BreadcrumbTimelines.Find(QueueId);
	if (!Timeline)
	{
		++NumEventsWithNoQueueSpec.FindOrAdd(QueueId);
		return nullptr;
	}
	return Timeline->Get();
}

TraceServices::IEditableTimeline<TraceServices::FTimingProfilerEvent>* FGpuEditableProvider::GetGpuQueueWorkEditableTimeline(uint32 QueueId)
{
	const TUniquePtr<FWorkTimeline>* Timeline = WorkTimelines.Find(QueueId);
	if (!Timeline)
	{
		++NumEventsWithNoQueueSpec.FindOrAdd(QueueId);
		return nullptr;
	}
	return Timeline->Get();
}

TraceServices::IEditableTimeline<TraceServices::FTimingProfilerEvent>& FGpuEditableProvider::GetCpuThreadEditableTimeline(uint32 ThreadId)
{
	// Pure virtual on the interface; the GPU analyzer never calls it.
	checkNoEntry();
	static FBreadcrumbTimeline Unused(nullptr, nullptr);
	return Unused;
}

void FGpuEditableProvider::FWorkTimeline::AppendBeginEvent(double StartTime, const TraceServices::FTimingProfilerEvent& Event)
{
	++NumEvents;
	// GpuWork and GpuWait scopes do not nest on a queue: a begin while a scope is open means that the open scope's end is
	// not in the trace (the gpu trace channel was turned off inside it). That scope is dropped, and its frame lost work.
	if (OpenScope.IsSet())
	{
		AddIncompleteFrame(*OpenScope);
		++Errors.NumDroppedOpenScopes;
	}
	OpenScope = FOpenScope{ StartTime, Event.TimerIndex };
	LastTime = StartTime;

	if (const FWorkMetadata* Entry = Provider->FindWorkMetadata(Event.TimerIndex))
	{
		CurrentFrame = Entry->Frame;
	}
}

void FGpuEditableProvider::FWorkTimeline::AppendEndEvent(double EndTime)
{
	++NumEvents;
	EndScope(EndTime);
}

void FGpuEditableProvider::FWorkTimeline::EndScope(double EndTime)
{
	LastTime = EndTime;
	// The analyzer ends only the scopes on its own work stack, so this means the queue had no timeline when the scope began
	// (queue declared after its first work), or the scope was dropped by AppendBeginEvent (its begin is still on the
	// analyzer's stack).
	if (!OpenScope.IsSet())
	{
		++Errors.NumEndsWithNoOpenScope;
		return;
	}

	const FOpenScope Scope = *OpenScope;
	OpenScope.Reset();

	// Only GpuWork and GpuWait scopes are on this timeline, and they always carry metadata, so their timer index is
	// a metadata id. A scope whose payload gave no frame has an entry of the other kind, and is dropped.
	const FWorkMetadata* Entry = Provider->FindWorkMetadata(Scope.TimerIndex);
	if (!Entry)
	{
		if (Provider->FindBreadcrumbMetadata(Scope.TimerIndex))
		{
			++Errors.NumFrameDecodeFailures;
		}
		else
		{
			++Errors.NumScopesWithNoMetadata;
		}
		return;
	}
	// Frame 0 is dropped: the first two frames together, or the end of a frame already running (late or cut trace)
	if (Entry->Frame == 0)
	{
		++NumFrameZeroIntervals;
		return;
	}

	FGpuWorkInterval& Interval = Intervals.AddDefaulted_GetRef();
	Interval.StartTime = Scope.StartTime;
	Interval.EndTime = EndTime;
	Interval.Frame = Entry->Frame;
	Interval.bIsWait = Provider->IsGpuWaitTimer(Entry->TimerId);
	NumWorkIntervals += Interval.bIsWait ? 0 : 1;
	NumWaitIntervals += Interval.bIsWait ? 1 : 0;
	EarliestStartTime = FMath::Min(EarliestStartTime, Interval.StartTime);
	LatestEndTime = FMath::Max(LatestEndTime, Interval.EndTime);
}

void FGpuEditableProvider::FWorkTimeline::AddIncompleteFrame(const FOpenScope& Scope)
{
	const FWorkMetadata* Entry = Provider->FindWorkMetadata(Scope.TimerIndex);
	if (Entry && Entry->Frame != 0)
	{
		IncompleteFrames.Add(Entry->Frame);
	}
}

void FGpuEditableProvider::FWorkTimeline::CloseOpenScope()
{
	if (OpenScope.IsSet())
	{
		++Errors.NumOpenAtEnd;
		AddIncompleteFrame(*OpenScope);
		EndScope(LastTime);
	}
}

void FGpuEditableProvider::FBreadcrumbTimeline::AppendBeginEvent(double StartTime, const TraceServices::FTimingProfilerEvent& Event)
{
	// A breadcrumb with metadata has a metadata id as timer index: count it by its timer id.
	uint32 TimerId = 0;
	const uint32 NameId = Provider->ResolveScopeName(Event.TimerIndex, TimerId);
	++CountsByTimerId.FindOrAdd(TimerId);

	LastTime = StartTime;

	// A Frame breadcrumb is always a root. The scopes still open when one begins lost their end events: they end here.
	if (!OpenRecords.IsEmpty() && Provider->IsFrameTimer(TimerId))
	{
		for (const int32 RecordIndex : OpenRecords)
		{
			Records[RecordIndex].EndTime = StartTime;
		}
		OpenRecords.Reset();
	}

	const uint32 Frame = WorkTimeline->CurrentFrame;
	if (Frames.IsEmpty() || Frames.Last().Frame != Frame)
	{
		Frames.Add({ Records.Num(), Frame });
	}

	FGpuBreadcrumb Record;
	Record.StartTime = StartTime;
	Record.EndTime = StartTime;
	Record.NameId = NameId;
	Record.ParentIndex = OpenRecords.IsEmpty() ? INDEX_NONE : OpenRecords.Last();
	OpenRecords.Push(Records.AddElement(Record));
}

void FGpuEditableProvider::FBreadcrumbTimeline::AppendEndEvent(double EndTime)
{
	LastTime = EndTime;
	// An end with no open breadcrumb is dropped.
	if (OpenRecords.IsEmpty())
	{
		return;
	}
	Records[OpenRecords.Pop(EAllowShrinking::No)].EndTime = EndTime;
}

void FGpuEditableProvider::FBreadcrumbTimeline::CloseOpenScopes()
{
	for (const int32 RecordIndex : OpenRecords)
	{
		Records[RecordIndex].EndTime = LastTime;
	}
	OpenRecords.Empty();
}

void FGpuEditableProvider::FBreadcrumbTimeline::MoveRecordsTo(FGpuBreadcrumbRecords& OutRecords)
{
	OutRecords.SetRecords(MoveTemp(Records));
}

} // namespace TraceAnalysisCore
