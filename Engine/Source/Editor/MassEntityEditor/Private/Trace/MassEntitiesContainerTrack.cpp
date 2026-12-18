// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntitiesContainerTrack.h"
#include "IRewindDebugger.h"
#include "MassArchetypeTrack.h"
#include "MassEntityEventCache.h"
#include "MassTraceTrackHelpers.h"
#include "Trace/MassTraceTypes.h"
#include "TraceServices/Model/AnalysisSession.h"

#define LOCTEXT_NAMESPACE "MassEntitiesContainerTrack"

namespace UE::Mass::Trace
{

FEntitiesContainerTrackCreator::FEntitiesContainerTrackCreator(
	const FName InTargetTypeName
	, const FName InCreatorName
	, TSharedRef<FEntityEventCache> InCache)
	: TargetTypeName(InTargetTypeName)
	, CreatorName(InCreatorName)
	, Cache(MoveTemp(InCache))
{
}

FName FEntitiesContainerTrackCreator::GetTargetTypeNameInternal() const
{
	return TargetTypeName;
}

FName FEntitiesContainerTrackCreator::GetNameInternal() const
{
	return CreatorName;
}

void FEntitiesContainerTrackCreator::GetTrackTypesInternal(TArray<RewindDebugger::FRewindDebuggerTrackType>& Types) const
{
	Types.Add({ FName("MassEntities"), LOCTEXT("MassEntities", "Mass Entities") });
}

TSharedPtr<RewindDebugger::FRewindDebuggerTrack> FEntitiesContainerTrackCreator::CreateTrackInternal(
	const RewindDebugger::FObjectId& InObjectId) const
{
	if (const IRewindDebugger* RewindDebugger = IRewindDebugger::Instance())
	{
		if (const TSharedPtr<const TraceServices::IAnalysisSession> Session = RewindDebugger->GetAnalysisSessionAsShared())
		{
			if (const IMassTraceProvider* Provider = Session->ReadProvider<IMassTraceProvider>(GetProviderName()))
			{
				Cache->Update(*Provider, Session.ToSharedRef());
			}
		}
	}

	return MakeShared<FEntitiesContainerTrack>(InObjectId.GetMainId(), Cache, CreatorName);
}

bool FEntitiesContainerTrackCreator::HasDebugInfoInternal(const RewindDebugger::FObjectId& InObjectId) const
{
	const IRewindDebugger* RewindDebugger = IRewindDebugger::Instance();
	const TSharedPtr<const TraceServices::IAnalysisSession> Session =
		RewindDebugger != nullptr ? RewindDebugger->GetAnalysisSessionAsShared() : nullptr;
	if (!Session.IsValid())
	{
		return false;
	}

	const IMassTraceProvider* Provider = Session->ReadProvider<IMassTraceProvider>(GetProviderName());
	if (Provider == nullptr)
	{
		return false;
	}
	Cache->Update(*Provider, Session.ToSharedRef());
	return !Cache->GetActiveArchetypeIds(InObjectId.GetMainId()).IsEmpty();
}

FEntitiesContainerTrack::FEntitiesContainerTrack(
	const uint64 InObjectId
	, TSharedRef<FEntityEventCache> InCache
	, const FName InTrackName)
	: ObjectId(InObjectId)
	, TrackName(InTrackName)
	, Cache(MoveTemp(InCache))
{
	Icon = FSlateIcon("EditorStyle", "ClassIcon.DataTable");
}

bool FEntitiesContainerTrack::UpdateInternal()
{
	const IRewindDebugger* RewindDebugger = IRewindDebugger::Instance();
	const TSharedPtr<const TraceServices::IAnalysisSession> Session =
		RewindDebugger != nullptr ? RewindDebugger->GetAnalysisSessionAsShared() : nullptr;
	if (!Session.IsValid())
	{
		const bool bHadChildren = !ArchetypeChildren.IsEmpty();
		ArchetypeChildren.Reset();
		ChildrenAsBase.Reset();
		MembershipGate.Invalidate();
		return bHadChildren;
	}

	const IMassTraceProvider* Provider = Session->ReadProvider<IMassTraceProvider>(GetProviderName());
	if (Provider == nullptr)
	{
		const bool bHadChildren = !ArchetypeChildren.IsEmpty();
		ArchetypeChildren.Reset();
		ChildrenAsBase.Reset();
		MembershipGate.Invalidate();
		return bHadChildren;
	}
	Cache->Update(*Provider, Session.ToSharedRef());

	bool bChanged = false;

	if (MembershipGate.ShouldRebuild(Cache->GetVersion()))
	{
		const TSet<uint64>& ActiveArchetypes = Cache->GetActiveArchetypeIds(ObjectId);
		TArray<uint64> SortedArchetypeIds = ActiveArchetypes.Array();
		if (!ensure(!ActiveArchetypes.Contains(0)))
		{
			SortedArchetypeIds.Remove(0);
		}
		SortedArchetypeIds.Sort();

		if (ReconcileSortedChildTracks(
			ArchetypeChildren
			, ChildrenAsBase
			, SortedArchetypeIds
			, [](const FArchetypeTrack& Child) { return Child.GetArchetypeId(); }
			, [this](const uint64 ArchetypeId)
			{
				return MakeShared<FArchetypeTrack>(ArchetypeId, ObjectId, Cache);
			}))
		{
			bChanged = true;
		}
	}

	for (const TSharedPtr<FArchetypeTrack>& Child : ArchetypeChildren)
	{
		if (Child->Update())
		{
			bChanged = true;
		}
	}

	return bChanged;
}

FSlateIcon FEntitiesContainerTrack::GetIconInternal()
{
	return Icon;
}

FName FEntitiesContainerTrack::GetNameInternal() const
{
	return TrackName;
}

FText FEntitiesContainerTrack::GetDisplayNameInternal() const
{
	return LOCTEXT("MassEntitiesTrack", "Mass Entities");
}

bool FEntitiesContainerTrack::HasDebugDataInternal() const
{
	return !ArchetypeChildren.IsEmpty();
}

TConstArrayView<TSharedPtr<RewindDebugger::FRewindDebuggerTrack>>
FEntitiesContainerTrack::GetChildrenInternal(
	TArray<TSharedPtr<FRewindDebuggerTrack>>& /*OutTracks*/) const
{
	return ChildrenAsBase;
}

} // namespace UE::Mass::Trace

#undef LOCTEXT_NAMESPACE
