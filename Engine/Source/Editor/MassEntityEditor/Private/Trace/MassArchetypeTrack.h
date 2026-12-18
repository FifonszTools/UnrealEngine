// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "RewindDebuggerRebuildGate.h"
#include "RewindDebuggerTrack.h"
#include "SEventTimelineView.h"

namespace UE::Mass::Trace
{
class FEntityEventCache;
class FEntityTrack;

/**
 * Groups entity tracks by archetype composition.
 * Shows aggregate timeline windows for periods where entities of this archetype are active.
 * Details panel shows fragment list (name, type, size).
 */
class FArchetypeTrack final : public RewindDebugger::FRewindDebuggerTrack
{
public:
	FArchetypeTrack(uint64 InArchetypeId, uint64 InOwnerId, TSharedRef<FEntityEventCache> InCache);

	uint64 GetArchetypeId() const
	{
		return ArchetypeId;
	}

	/**
	 * Computes merged non-overlapping [Start, End] activity windows for all entities that belong to ArchetypeId under OwnerId.
	 * Entities still in ArchetypeId at the end of their event stream stay open until RecordingEnd.
	 */
	static void BuildMergedActivityWindows(
		const FEntityEventCache& InCache
		, uint64 InArchetypeId
		, uint64 InOwnerId
		, double RecordingEnd
		, TArray<TPair<double, double>>& OutMergedWindows);

private:
	//~ FRewindDebuggerTrack interface
	virtual bool UpdateInternal() override;
	virtual TSharedPtr<SWidget> GetTimelineViewInternal() override;
	virtual TSharedPtr<SWidget> GetDetailsViewInternal() override;
	virtual FSlateIcon GetIconInternal() override;
	virtual FName GetNameInternal() const override;
	virtual FText GetDisplayNameInternal() const override;
	virtual uint64 GetObjectIdInternal() const override
	{
		return OwnerId;
	}
	virtual bool HasDebugDataInternal() const override;
	virtual TConstArrayView<TSharedPtr<FRewindDebuggerTrack>> GetChildrenInternal(TArray<TSharedPtr<FRewindDebuggerTrack>>& OutTracks) const override;

	void RebuildBaseName();

	uint64 ArchetypeId = 0;
	uint64 OwnerId = 0;
	TSharedRef<FEntityEventCache> Cache;

	TSharedRef<SEventTimelineView::FTimelineEventData> EventData;

	/** Rebuilds the entity children when the cache version, passed as the extra key, changes. */
	RewindDebugger::FRewindDebuggerRebuildGate MembershipGate{ ERewindDebuggerInputs::None };

	/** Rebuilds the timeline when the recording or the cache version, passed as the extra key, changes. */
	RewindDebugger::FRewindDebuggerRebuildGate RebuildGate{ ERewindDebuggerInputs::RecordingData };

	FText BaseName;
	FText DisplayName;
	FSlateIcon Icon;
	bool bHasResolvedBaseName = false;

	TArray<TSharedPtr<FEntityTrack>> EntityChildren;
	TArray<TSharedPtr<FRewindDebuggerTrack>> ChildrenAsBase;

	static constexpr int32 MaxEntityChildren = 100;
};

} // namespace UE::Mass::Trace
