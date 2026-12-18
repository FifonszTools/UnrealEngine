// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "IRewindDebuggerTrackCreator.h"
#include "MassEntityEventCache.h"
#include "RewindDebuggerRebuildGate.h"
#include "RewindDebuggerTrack.h"
#include "SEventTimelineView.h"

class SMassEntityDetailsView;

namespace UE::Mass::Trace
{

/**
 * Per-entity leaf track showing lifecycle events (created, archetype change, destroyed)
 * on a timeline with color-coded points and lifetime windows.
 */
class FEntityTrack : public RewindDebugger::FRewindDebuggerTrack
{
public:
	FEntityTrack(uint64 InEntityId, TSharedRef<FEntityEventCache> InCache, FText InDisplayName = FText(), uint64 InOwnerId = 0);

	uint64 GetEntityId() const
	{
		return EntityId;
	}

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
		return EntityId;
	}
	virtual bool HasDebugDataInternal() const override;
	virtual FText GetStepCommandTooltipInternal(RewindDebugger::EStepMode StepMode) const override;
	virtual TOptional<double> GetStepFrameTimeInternal(RewindDebugger::EStepMode StepMode, const FScrubTimeInformation& CurrentScrubTime) const override;

	uint64 EntityId = 0;
	uint64 OwnerId = 0;
	TSharedRef<FEntityEventCache> Cache;

	TSharedPtr<SEventTimelineView::FTimelineEventData> EventData;

	/**
	 * Rebuilds the timeline when the view range or the recording changes,
	 * or when the cache version, passed as the extra key, changes.
	 */
	RewindDebugger::FRewindDebuggerRebuildGate RebuildGate{ ERewindDebuggerInputs::ViewRange | ERewindDebuggerInputs::RecordingData };

	TSharedPtr<SMassEntityDetailsView> DetailsView;

	FText DisplayName;
	FSlateIcon Icon;
};

/**
 * Track creator for individual Mass entity tracks.
 * Creates FEntityTrack under FMassEntityHandle object tracks.
 */
class FEntityTrackCreator : public RewindDebugger::IRewindDebuggerTrackCreator
{
public:
	explicit FEntityTrackCreator(TSharedRef<FEntityEventCache> InCache = MakeShared<FEntityEventCache>());

private:
	virtual FName GetTargetTypeNameInternal() const override;
	virtual FName GetNameInternal() const override;
	virtual void GetTrackTypesInternal(TArray<RewindDebugger::FRewindDebuggerTrackType>& Types) const override;
	virtual TSharedPtr<RewindDebugger::FRewindDebuggerTrack> CreateTrackInternal(const RewindDebugger::FObjectId& InObjectId) const override;
	virtual bool HasDebugInfoInternal(const RewindDebugger::FObjectId& InObjectId) const override;

	mutable TSharedRef<FEntityEventCache> Cache;
};

} // UE::Mass::Trace
