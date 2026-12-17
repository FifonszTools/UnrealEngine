// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NessDrainBinding.h"
#include "NessLog.h"
#include "NessMount.h"
#include "NessPropertyBindingFactories.h"
#include "NessUObjectGlobals.h"
#include "NessUObjectStatsInternal.h"
#include "Logging/StructuredLog.h"

namespace Ness::UE
{

void FBindingDrainQueue::Push(TUniquePtr<FRefCountedCustomBinding>&& Binding)
{
	if (FreeIfQuiescent())
	{
		Binding.Reset();
		Drain();
		return;
	}

	Customs.Add(MoveTemp(Binding));
	NotePark();
}

void FBindingDrainQueue::Push(TUniquePtr<FRefCountedItemRangeBinding>&& Binding)
{
	if (FreeIfQuiescent())
	{
		Binding.Reset();
		Drain();
		return;
	}

	Ranges.Add(MoveTemp(Binding));
	NotePark();
}

void FBindingDrainQueue::Drain()
{
	if (Num() == 0 || NumMountedReadSchemas() != 0)
	{
		return;
	}

	// Swap out first so a destructor that frees more bindings can't invalidate the iteration
	TArray<TUniquePtr<FRefCountedCustomBinding>> DeadCustoms;
	TArray<TUniquePtr<FRefCountedItemRangeBinding>> DeadRanges;
	Swap(DeadCustoms, Customs);
	Swap(DeadRanges, Ranges);

	const uint32 NumDead = DeadCustoms.Num() + DeadRanges.Num();
	GetUObjectLoadStats().NumDrainedBindings.fetch_add(NumDead, std::memory_order_relaxed);
	UE_LOGFMT(LogNessUObject, VeryVerbose, "Draining {Num} queued bindings", NumDead);
}

bool FBindingDrainQueue::FreeIfQuiescent()
{
	FUObjectLoadStats& Stats = GetUObjectLoadStats();
	Stats.NumFreedBindings.fetch_add(1, std::memory_order_relaxed);
	if (NumMountedReadSchemas() == 0)
	{
		Stats.NumImmediateBindingFrees.fetch_add(1, std::memory_order_relaxed);
		return true;
	}
	return false;
}

void FBindingDrainQueue::NotePark()
{
	FUObjectLoadStats& Stats = GetUObjectLoadStats();
	Stats.NumParkedBindings.fetch_add(1, std::memory_order_relaxed);
	if (Num() > Stats.PeakParkedBindings.load(std::memory_order_relaxed))
	{
		Stats.PeakParkedBindings.store(Num(), std::memory_order_relaxed);
	}
}

void DrainBindings()
{
	if (NumMountedReadSchemas() != 0)
	{
		return;
	}

	NESS_WRITE_LOCK(DrainBindings);

	if (!FreeDroppedBindings())
	{
		return;
	}

	if (GUE.Factories)
	{
		GUE.Factories->ExpiredBindings.Drain();
	}
}

bool FreeDroppedBindings()
{
	NESS_ASSERT_WRITING();

	if (NumMountedReadSchemas() != 0)
	{
		return false;
	}

	GUE.Schemas.FreeRetired();
	GUE.Enums.FreeRetired();

	return true;
}

} // namespace Ness::UE
