// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassArchetypeTrack.h"
#include "Common/ProviderLock.h"
#include "IRewindDebugger.h"
#include "Mass/EntityHandle.h"
#include "MassEntityEventCache.h"
#include "MassEntityTrack.h"
#include "MassTraceTrackHelpers.h"
#include "Misc/Optional.h"
#include "Styling/CoreStyle.h"
#include "Trace/MassTraceTypes.h"
#include "TraceServices/Model/AnalysisSession.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "MassArchetypeTrack"

namespace UE::Mass::Trace
{

FArchetypeTrack::FArchetypeTrack(const uint64 InArchetypeId, const uint64 InOwnerId, TSharedRef<FEntityEventCache> InCache)
	: ArchetypeId(InArchetypeId)
	, OwnerId(InOwnerId)
	, Cache(MoveTemp(InCache))
	, EventData(MakeShared<SEventTimelineView::FTimelineEventData>())
{
	Icon = FSlateIcon("EditorStyle", "ClassIcon.DataTable");
	RebuildBaseName();
	DisplayName = BaseName;
}

void FArchetypeTrack::RebuildBaseName()
{
	const IRewindDebugger* RewindDebugger = IRewindDebugger::Instance();
	const TSharedPtr<const TraceServices::IAnalysisSession> Session =
		RewindDebugger != nullptr ? RewindDebugger->GetAnalysisSessionAsShared() : nullptr;
	if (!Session.IsValid())
	{
		BaseName = FText::Format(LOCTEXT("ArchetypeIdOnly", "Archetype {0}"), FText::AsNumber(ArchetypeId));
		return;
	}

	const IMassTraceProvider* Provider = Session->ReadProvider<IMassTraceProvider>(GetProviderName());
	if (Provider == nullptr)
	{
		BaseName = FText::Format(LOCTEXT("ArchetypeIdOnly", "Archetype {0}"), FText::AsNumber(ArchetypeId));
		return;
	}

	TraceServices::FProviderReadScopeLock ReadLock(*Provider);
	const FArchetypeInfo* ArchetypeInfo = Provider->FindArchetypeById(ArchetypeId);
	if (!ArchetypeInfo)
	{
		BaseName = FText::Format(LOCTEXT("ArchetypeIdOnly", "Archetype {0}"), FText::AsNumber(ArchetypeId));
		return;
	}

	bHasResolvedBaseName = true;

	if (ArchetypeInfo->Fragments.Num() == 0)
	{
		BaseName = FText::Format(LOCTEXT("ArchetypeIdOnly", "Archetype {0}"), FText::AsNumber(ArchetypeId));
		return;
	}

	constexpr int32 MaxDisplayedFragments = 3;
	int32 DisplayedFragments = 0;
	int32 ValidFragmentCount = 0;
	FString Name;

	for (const FFragmentInfo* Fragment : ArchetypeInfo->Fragments)
	{
		if (!Fragment)
		{
			continue;
		}

		++ValidFragmentCount;
		if (DisplayedFragments < MaxDisplayedFragments)
		{
			if (!Name.IsEmpty())
			{
				Name += TEXT(", ");
			}
			Name += Fragment->Name;
			++DisplayedFragments;
		}
	}

	if (ValidFragmentCount == 0)
	{
		BaseName = FText::Format(LOCTEXT("ArchetypeIdOnly", "Archetype {0}"), FText::AsNumber(ArchetypeId));
		return;
	}

	if (ValidFragmentCount > MaxDisplayedFragments)
	{
		Name += FString::Printf(TEXT(" (+%d)"), ValidFragmentCount - MaxDisplayedFragments);
	}

	BaseName = FText::FromString(MoveTemp(Name));
}

void FArchetypeTrack::BuildMergedActivityWindows(
	const FEntityEventCache& InCache
	, const uint64 InArchetypeId
	, const uint64 InOwnerId
	, const double RecordingEnd
	, TArray<TPair<double, double>>& OutMergedWindows)
{
	OutMergedWindows.Reset();

	TArray<TPair<double, double>> RawIntervals;
	if (const TSet<uint64>* EntityIds = InCache.GetEntitiesForArchetype(InArchetypeId, InOwnerId))
	{
		for (const uint64 EntityId : *EntityIds)
		{
			const TConstArrayView<FEntityEventCache::FCachedEntityEventRecord> Events =
				InCache.GetEntityEvents(EntityId, InOwnerId);

			TOptional<double> WindowStart;
			for (const FEntityEventCache::FCachedEntityEventRecord& Event : Events)
			{
				if (Event.ArchetypeID != InArchetypeId && Event.Operation != EEntityEventType::Destroyed)
				{
					if (WindowStart.IsSet())
					{
						RawIntervals.Emplace(WindowStart.GetValue(), FMath::Max(WindowStart.GetValue(), Event.Time));
						WindowStart.Reset();
					}
					continue;
				}

				if (Event.Operation == EEntityEventType::Created
					|| Event.Operation == EEntityEventType::ArchetypeChange)
				{
					if (Event.ArchetypeID == InArchetypeId && !WindowStart.IsSet())
					{
						WindowStart = Event.Time;
					}
				}
				else if (Event.Operation == EEntityEventType::Destroyed)
				{
					if (WindowStart.IsSet())
					{
						RawIntervals.Emplace(WindowStart.GetValue(), FMath::Max(WindowStart.GetValue(), Event.Time));
						WindowStart.Reset();
					}
				}
			}

			if (WindowStart.IsSet())
			{
				const double WindowEnd = FMath::Max(WindowStart.GetValue(), RecordingEnd);
				RawIntervals.Emplace(WindowStart.GetValue(), WindowEnd);
			}
		}
	}

	// Merge overlapping intervals across all entities to cover beyond MaxEntityChildren without stacked translucent overdraw.
	if (RawIntervals.IsEmpty())
	{
		return;
	}

	RawIntervals.Sort([](const TPair<double, double>& A, const TPair<double, double>& B)
	{
		return A.Key < B.Key;
	});

	double MergedStart = RawIntervals[0].Key;
	double MergedEnd = RawIntervals[0].Value;
	for (int32 Idx = 1; Idx < RawIntervals.Num(); ++Idx)
	{
		if (RawIntervals[Idx].Key <= MergedEnd)
		{
			MergedEnd = FMath::Max(MergedEnd, RawIntervals[Idx].Value);
		}
		else
		{
			OutMergedWindows.Emplace(MergedStart, MergedEnd);
			MergedStart = RawIntervals[Idx].Key;
			MergedEnd = RawIntervals[Idx].Value;
		}
	}
	OutMergedWindows.Emplace(MergedStart, MergedEnd);
}

bool FArchetypeTrack::UpdateInternal()
{
	bool bChanged = false;

	// FEntitiesContainerTrack updates the cache before forwarding, so this track reads its current version;
	// child FEntityTrack::Update() calls below still refresh via Cache->Update() for standalone-track parity.
	const uint64 CacheVersion = Cache->GetVersion();

	if (!bHasResolvedBaseName)
	{
		RebuildBaseName();
		if (bHasResolvedBaseName)
		{
			MembershipGate.Invalidate();
		}
	}

	if (MembershipGate.ShouldRebuild(CacheVersion))
	{
		const TSet<uint64>* EntityIds = Cache->GetEntitiesForArchetype(ArchetypeId, OwnerId);
		TArray<uint64> SortedEntityIds = EntityIds != nullptr ? EntityIds->Array() : TArray<uint64>();
		SortedEntityIds.Sort();

		const int32 NumToShow = FMath::Min(SortedEntityIds.Num(), MaxEntityChildren);
		const TConstArrayView<uint64> VisibleEntityIds(SortedEntityIds.GetData(), NumToShow);
		if (ReconcileSortedChildTracks(
			EntityChildren
			, ChildrenAsBase
			, VisibleEntityIds
			, [](const FEntityTrack& Child) { return Child.GetEntityId(); }
			, [this](const uint64 EntityId)
			{
				const FMassEntityHandle EntityHandle = FMassEntityHandle::FromNumber(EntityId);
				const FText EntityLabel = FText::FromString(
					FString::Printf(TEXT("Entity [%d:%d]"), EntityHandle.Index, EntityHandle.SerialNumber));
				return MakeShared<FEntityTrack>(EntityId, Cache, EntityLabel, OwnerId);
			}))
		{
			bChanged = true;
		}

		const FText NewDisplayName = SortedEntityIds.Num() > MaxEntityChildren
			? FText::Format(
				LOCTEXT("ArchetypeWithCount", "{0} [{1} entities, showing {2}]")
				, BaseName
				, FText::AsNumber(SortedEntityIds.Num())
				, FText::AsNumber(MaxEntityChildren))
			: BaseName;
		if (!NewDisplayName.EqualTo(DisplayName))
		{
			DisplayName = NewDisplayName;
			bChanged = true;
		}
	}

	if (RebuildGate.ShouldRebuild(CacheVersion))
	{
		EventData->EventWindows.Reset();
		EventData->EventPoints.Reset();

		const IRewindDebugger* RewindDebugger = IRewindDebugger::Instance();
		const double RecordingEnd = RewindDebugger != nullptr ? RewindDebugger->GetRecordingDuration() : 0.0;
		static constexpr FLinearColor ArchetypeWindowColor(0.2f, 0.5f, 0.8f, 0.4f);

		TArray<TPair<double, double>> MergedWindows;
		BuildMergedActivityWindows(*Cache, ArchetypeId, OwnerId, RecordingEnd, MergedWindows);
		EventData->EventWindows.Reserve(MergedWindows.Num());
		for (const TPair<double, double>& Window : MergedWindows)
		{
			EventData->EventWindows.Add({ Window.Key, Window.Value, FText(), FText(), ArchetypeWindowColor });
		}
	}

	for (const TSharedPtr<FEntityTrack>& Child : EntityChildren)
	{
		if (Child->Update())
		{
			bChanged = true;
		}
	}

	return bChanged;
}

TSharedPtr<SWidget> FArchetypeTrack::GetTimelineViewInternal()
{
	return SNew(SEventTimelineView)
		.ViewRange_Lambda([]()
		{
			const IRewindDebugger* RewindDebugger = IRewindDebugger::Instance();
			return RewindDebugger != nullptr ? RewindDebugger->GetCurrentViewRange() : TRange<double>(0.0, 0.0);
		})
		.EventData(EventData.ToSharedPtr());
}

TSharedPtr<SWidget> FArchetypeTrack::GetDetailsViewInternal()
{
	const IRewindDebugger* RewindDebugger = IRewindDebugger::Instance();
	const TSharedPtr<const TraceServices::IAnalysisSession> Session =
		RewindDebugger != nullptr ? RewindDebugger->GetAnalysisSessionAsShared() : nullptr;
	if (!Session.IsValid())
	{
		return SNullWidget::NullWidget;
	}

	TArray<FFragmentInfo> Fragments;
	bool bHasArchetypeInfo = false;
	if (const IMassTraceProvider* Provider = Session->ReadProvider<IMassTraceProvider>(GetProviderName()))
	{
		TraceServices::FProviderReadScopeLock ReadLock(*Provider);
		if (const FArchetypeInfo* ArchetypeInfo = Provider->FindArchetypeById(ArchetypeId))
		{
			bHasArchetypeInfo = true;
			Fragments.Reserve(ArchetypeInfo->Fragments.Num());
			for (const FFragmentInfo* Fragment : ArchetypeInfo->Fragments)
			{
				if (Fragment)
				{
					Fragments.Add(*Fragment);
				}
			}
		}
	}

	if (!bHasArchetypeInfo)
	{
		return SNew(STextBlock).Text(LOCTEXT("NoArchetypeInfo", "Archetype info not available"));
	}

	TSharedRef<SVerticalBox> Box = SNew(SVerticalBox);

	Box->AddSlot()
		.AutoHeight()
		.Padding(4.0f)
		[
			SNew(STextBlock)
			.Text(FText::Format(LOCTEXT("ArchetypeHeader", "Archetype - {0} fragments"), FText::AsNumber(Fragments.Num())))
			.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
		];

	for (const FFragmentInfo& Fragment : Fragments)
	{
		FText TypeText;
		switch (Fragment.Type)
		{
		case EFragmentType::Fragment:
			TypeText = LOCTEXT("TypeFragment", "Fragment");
			break;
		case EFragmentType::Tag:
			TypeText = LOCTEXT("TypeTag", "Tag");
			break;
		case EFragmentType::Shared:
			TypeText = LOCTEXT("TypeShared", "Shared");
			break;
		case EFragmentType::Sparse:
			TypeText = LOCTEXT("TypeSparse", "Sparse");
			break;
		case EFragmentType::ConstShared:
			TypeText = LOCTEXT("TypeConstShared", "Const Shared");
			break;
		case EFragmentType::SparseTag:
			TypeText = LOCTEXT("TypeSparseTag", "Sparse Tag");
			break;
		default:
			TypeText = LOCTEXT("TypeUnknown", "Unknown");
			break;
		}

		Box->AddSlot()
			.AutoHeight()
			.Padding(8.0f, 2.0f)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				[
					SNew(STextBlock).Text(FText::FromString(Fragment.Name))
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(8.0f, 0.0f)
				[
					SNew(STextBlock).Text(TypeText)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					SNew(STextBlock).Text(FText::Format(LOCTEXT("FragSize", "{0} bytes"), FText::AsNumber(Fragment.Size)))
				]
			];
	}

	return SNew(SScrollBox)
		+ SScrollBox::Slot()
		[
			Box
		];
}

FSlateIcon FArchetypeTrack::GetIconInternal()
{
	return Icon;
}

FName FArchetypeTrack::GetNameInternal() const
{
	static const FName TrackName("MassArchetype");
	return TrackName;
}

FText FArchetypeTrack::GetDisplayNameInternal() const
{
	return DisplayName;
}

bool FArchetypeTrack::HasDebugDataInternal() const
{
	return Cache->GetEntitiesForArchetype(ArchetypeId, OwnerId) != nullptr;
}

TConstArrayView<TSharedPtr<RewindDebugger::FRewindDebuggerTrack>>
FArchetypeTrack::GetChildrenInternal(
	TArray<TSharedPtr<FRewindDebuggerTrack>>& /*OutTracks*/) const
{
	return ChildrenAsBase;
}

} // namespace UE::Mass::Trace

#undef LOCTEXT_NAMESPACE
