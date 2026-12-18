// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "IRewindDebuggerTrackCreator.h"
#include "MassEntityEventCache.h"
#include "RewindDebuggerRebuildGate.h"
#include "RewindDebuggerTrack.h"

namespace UE::Mass::Trace
{
class FArchetypeTrack;

/**
 * Top-level container track for Mass entities.
 * Creates FArchetypeTrack children for each active archetype.
 */
class FEntitiesContainerTrack final : public RewindDebugger::FRewindDebuggerTrack
{
public:
	FEntitiesContainerTrack(uint64 InObjectId, TSharedRef<FEntityEventCache> InCache, FName InTrackName = FName("MassEntities"));

private:
	//~ FRewindDebuggerTrack interface
	virtual bool UpdateInternal() override;
	virtual FSlateIcon GetIconInternal() override;
	virtual FName GetNameInternal() const override;
	virtual FText GetDisplayNameInternal() const override;
	virtual uint64 GetObjectIdInternal() const override
	{
		return ObjectId;
	}
	virtual bool HasDebugDataInternal() const override;
	virtual TConstArrayView<TSharedPtr<FRewindDebuggerTrack>> GetChildrenInternal(TArray<TSharedPtr<FRewindDebuggerTrack>>& OutTracks) const override;

	uint64 ObjectId = 0;
	FName TrackName;
	TSharedRef<FEntityEventCache> Cache;

	/** Rebuilds the archetype children when the cache version, passed as the extra key, changes. */
	RewindDebugger::FRewindDebuggerRebuildGate MembershipGate{ ERewindDebuggerInputs::None };

	FSlateIcon Icon;

	TArray<TSharedPtr<FArchetypeTrack>> ArchetypeChildren;
	TArray<TSharedPtr<FRewindDebuggerTrack>> ChildrenAsBase;
};

/**
 * Track creator for the Mass entities container track.
 * Parameterized by TargetTypeName so both MassEntitySubsystem and MassEntityEditorSubsystem host entity tracks.
 */
class FEntitiesContainerTrackCreator final : public RewindDebugger::IRewindDebuggerTrackCreator
{
public:
	FEntitiesContainerTrackCreator(
		FName InTargetTypeName
		, FName InCreatorName
		, TSharedRef<FEntityEventCache> InCache);

private:
	virtual FName GetTargetTypeNameInternal() const override;
	virtual FName GetNameInternal() const override;
	virtual void GetTrackTypesInternal(TArray<RewindDebugger::FRewindDebuggerTrackType>& Types) const override;
	virtual TSharedPtr<RewindDebugger::FRewindDebuggerTrack> CreateTrackInternal(const RewindDebugger::FObjectId& InObjectId) const override;
	virtual bool HasDebugInfoInternal(const RewindDebugger::FObjectId& InObjectId) const override;

	FName TargetTypeName;
	FName CreatorName;
	TSharedRef<FEntityEventCache> Cache;
};

} // namespace UE::Mass::Trace
