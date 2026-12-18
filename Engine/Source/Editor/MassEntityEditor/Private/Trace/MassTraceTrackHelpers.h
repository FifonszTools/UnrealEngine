// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Templates/SharedPointer.h"

namespace RewindDebugger
{
class FRewindDebuggerTrack;
}

namespace UE::Mass::Trace
{
/**
 * Reconciles a sorted child-track array and its base-pointer view against SortedTargetIds,
 * reusing existing child tracks by ID and creating missing ones via CreateChild.
 * Returns true if child membership or ordering changed.
 */
template<typename TChildTrack, typename TGetIdFn, typename TCreateChildFn>
bool ReconcileSortedChildTracks(
	TArray<TSharedPtr<TChildTrack>>& Children
	, TArray<TSharedPtr<RewindDebugger::FRewindDebuggerTrack>>& ChildrenAsBase
	, const TConstArrayView<uint64> SortedTargetIds
	, TGetIdFn&& GetId
	, TCreateChildFn&& CreateChild)
{
	bool bMembershipChanged = Children.Num() != SortedTargetIds.Num();
	if (!bMembershipChanged)
	{
		for (int32 Idx = 0; Idx < SortedTargetIds.Num(); ++Idx)
		{
			if (GetId(*Children[Idx]) != SortedTargetIds[Idx])
			{
				bMembershipChanged = true;
				break;
			}
		}
	}

	if (!bMembershipChanged)
	{
		return false;
	}

	TMap<uint64, TSharedPtr<TChildTrack>> ExistingById;
	ExistingById.Reserve(Children.Num());
	for (const TSharedPtr<TChildTrack>& Child : Children)
	{
		ExistingById.Add(GetId(*Child), Child);
	}

	TArray<TSharedPtr<TChildTrack>> NewChildren;
	NewChildren.Reserve(SortedTargetIds.Num());
	for (const uint64 TargetId : SortedTargetIds)
	{
		if (TSharedPtr<TChildTrack>* Existing = ExistingById.Find(TargetId))
		{
			NewChildren.Add(MoveTemp(*Existing));
		}
		else
		{
			NewChildren.Add(CreateChild(TargetId));
		}
	}

	Children = MoveTemp(NewChildren);

	ChildrenAsBase.Reset();
	ChildrenAsBase.Reserve(Children.Num());
	for (const TSharedPtr<TChildTrack>& Child : Children)
	{
		ChildrenAsBase.Add(Child);
	}

	return true;
}
} // namespace UE::Mass::Trace
