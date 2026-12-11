// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MaterialCache/MaterialCacheVirtualTextureAllocator.h"
#include "ScenePrivate.h"
#include "MaterialCache/IMaterialCacheVirtualTextureAllocation.h"
#include "VT/AllocatedVirtualTexture.h"
#include "VT/TexturePagePool.h"
#include "VT/VirtualTexturePhysicalSpace.h"
#include "VT/VirtualTextureProducer.h"
#include "VT/VirtualTextureSystem.h"

static TAutoConsoleVariable CVarMCVTA_ResidencyMaxPinnedTiles(
	TEXT("r.MaterialCache.VirtualTextureAllocator.Residency.MaxPinnedTiles"),
	1 << 14,
	TEXT("Maximum number of tiles that residency pins may hold at once"),
	ECVF_Default
);

static TAutoConsoleVariable CVarMCVTA_ResidencyMaxTilesPerRequest(
	TEXT("r.MaterialCache.VirtualTextureAllocator.Residency.MaxTilesPerRequest"),
	4096,
	TEXT("Maximum number of tiles a single residency request may cover. Bounds the per frame page lookup cost"),
	ECVF_Default
);

static constexpr int32 GMaterialCacheResidencyMaxLevel = 15;

static FBox2f NormalizeResidencyRegion(const FBox2f& UVRegion)
{
	return FBox2f(
		FVector2f(FMath::Min(UVRegion.Min.X, UVRegion.Max.X), FMath::Min(UVRegion.Min.Y, UVRegion.Max.Y)),
		FVector2f(FMath::Max(UVRegion.Min.X, UVRegion.Max.X), FMath::Max(UVRegion.Min.Y, UVRegion.Max.Y))
	);
}

static bool IsValidResidencyRegion(const FBox2f& UVRegion)
{
	const FBox2f Normalized = NormalizeResidencyRegion(UVRegion);

	return Normalized.Min.X < Normalized.Max.X
		&& Normalized.Min.Y < Normalized.Max.Y
		&& Normalized.Intersect(FBox2f(FVector2f::Zero(), FVector2f::One()));
}

static FIntPoint GetLevelSizeInTiles(FIntPoint SizeInTiles, int32 Level)
{
	const int32 Divisor = 1 << FMath::Clamp(Level, 0, GMaterialCacheResidencyMaxLevel);

	return FIntPoint(
		FMath::Max(1, FMath::DivideAndRoundUp(SizeInTiles.X, Divisor)),
		FMath::Max(1, FMath::DivideAndRoundUp(SizeInTiles.Y, Divisor))
	);
}

static FIntRect GetResidencyTileRect(const FBox2f& UVRegion, FIntPoint LevelSizeInTiles)
{
	const FBox2f Normalized = NormalizeResidencyRegion(UVRegion);

	FIntRect Out;
	Out.Min.X = FMath::Clamp(FMath::FloorToInt32(Normalized.Min.X * LevelSizeInTiles.X), 0, LevelSizeInTiles.X - 1);
	Out.Min.Y = FMath::Clamp(FMath::FloorToInt32(Normalized.Min.Y * LevelSizeInTiles.Y), 0, LevelSizeInTiles.Y - 1);
	Out.Max.X = FMath::Clamp(FMath::CeilToInt32(Normalized.Max.X * LevelSizeInTiles.X), Out.Min.X + 1, LevelSizeInTiles.X);
	Out.Max.Y = FMath::Clamp(FMath::CeilToInt32(Normalized.Max.Y * LevelSizeInTiles.Y), Out.Min.Y + 1, LevelSizeInTiles.Y);

	return Out;
}

static FVirtualTextureLocalTile GetMaterialCacheLocalTile(
	const FVirtualTextureProducer& Producer,
	const FVirtualTextureProducerHandle& ProducerHandle,
	int32 TileX,
	int32 TileY,
	int32 Level
)
{
	uint32 LocalAddress = FMath::MortonCode2(static_cast<uint32>(TileX)) | (FMath::MortonCode2(static_cast<uint32>(TileY)) << 1);
	uint8  LocalLevel   = static_cast<uint8>(Level);

	// A streaming producer may only be able to serve a coarser page than the one asked for
	const uint32 LocalMipBias = Producer.GetVirtualTexture()->GetLocalMipBias(LocalLevel, LocalAddress);
	if (LocalMipBias > 0u)
	{
		LocalAddress >>= LocalMipBias * Producer.GetDescription().Dimensions;
		LocalLevel   += static_cast<uint8>(LocalMipBias);
	}

	return FVirtualTextureLocalTile(ProducerHandle, LocalAddress, LocalLevel);
}

static bool IsMaterialCacheTileResident(
	const FVirtualTextureProducer& Producer,
	const FVirtualTextureProducerHandle& ProducerHandle,
	int32 TileX,
	int32 TileY,
	int32 Level
)
{
	const FVirtualTextureLocalTile Tile = GetMaterialCacheLocalTile(Producer, ProducerHandle, TileX, TileY, Level);

	// TODO: The material cache uses a single physical group today, but nothing in the layout guarantees that
	for (uint32 GroupIndex = 0u; GroupIndex < Producer.GetNumPhysicalGroups(); GroupIndex++)
	{
		const FTexturePagePool& PagePool = Producer.GetPhysicalSpaceForPhysicalGroup(GroupIndex)->GetPagePool();

		const uint32 PhysicalAddress = PagePool.FindPageAddress(
			ProducerHandle,
			static_cast<uint8>(GroupIndex),
			Tile.Local_vAddress,
			Tile.Local_vLevel
		);

		if (PhysicalAddress == ~0u)
		{
			return false;
		}
	}

	return true;
}

void FMaterialCacheVirtualTextureAllocator::LockResidencyTiles(
	const FVirtualTextureProducer& Producer,
	const FVirtualTextureProducerHandle& ProducerHandle,
	const FIntRect& TileRect,
	int32 Level
)
{
	FVirtualTextureSystem& System = FVirtualTextureSystem::Get();

	for (int32 TileY = TileRect.Min.Y; TileY < TileRect.Max.Y; TileY++)
	{
		for (int32 TileX = TileRect.Min.X; TileX < TileRect.Max.X; TileX++)
		{
			System.LockTile(GetMaterialCacheLocalTile(Producer, ProducerHandle, TileX, TileY, Level));
		}
	}
}

void FMaterialCacheVirtualTextureAllocator::RegisterResidencyTask(
	FMaterialCacheVirtualTextureAllocation* Allocation,
	FMaterialCacheResidencyTask* Task
)
{
	check(IsInRenderingThread());
	check(Allocation);
	check(Task);

	const FMaterialCacheResidencyParams& Params = Task->GetParams();

	FResidencyRequest& Request = ResidencyRequests.AddDefaulted_GetRef();
	Request.Task       = Task;
	Request.Allocation = Allocation;

	const double Now = FPlatformTime::Seconds();
	Request.AcquireDeadline = Params.AcquireTimeoutSeconds > 0.0f ? Now + Params.AcquireTimeoutSeconds : 0.0;

	if (Task->IsQuery())
	{
		return;
	}

	// Seed the level constraint now so that the next ProcessFeedback already accounts for it
	FAllocationEntry& Entry = AllocationEntries[Allocation->AllocationIndex];
	Entry.ResidencyRequestedLevel = FMath::Min<uint32>(
		Entry.ResidencyRequestedLevel,
		static_cast<uint32>(FMath::Clamp(Params.MipLevel, 0, GMaterialCacheResidencyMaxLevel))
	);
}

void FMaterialCacheVirtualTextureAllocator::InvalidateResidencyTasks(const FMaterialCacheVirtualTextureAllocation& Allocation)
{
	for (FResidencyRequest& Request : ResidencyRequests)
	{
		if (Request.Allocation != &Allocation)
		{
			continue;
		}

		// The pages are going away with the allocation
		ReleaseResidencyPin(Request);
		Request.Allocation = nullptr;
	}
}

void FMaterialCacheVirtualTextureAllocator::UpdateResidencyRequests()
{
	const double Now = FPlatformTime::Seconds();

	// Rebuilt below from whatever survives this pass
	for (FAllocationEntry& Entry : AllocationEntries)
	{
		Entry.ResidencyRequestedLevel = FAllocationEntry::UnassignedRequestedLevel;
	}

	for (int32 i = 0; i < ResidencyRequests.Num();)
	{
		FResidencyRequest& Request = ResidencyRequests[i];

		if (UpdateResidencyTask(Request, Now))
		{
			// Still live, hold the allocation fine enough to address the level it needs
			FAllocationEntry& Entry = AllocationEntries[Request.Allocation->AllocationIndex];

			Entry.ResidencyRequestedLevel = FMath::Min<uint32>(
				Entry.ResidencyRequestedLevel,
				static_cast<uint32>(FMath::Clamp(Request.Task->GetParams().MipLevel, 0, GMaterialCacheResidencyMaxLevel))
			);

			i++;
			continue;
		}

		ResidencyRequests.RemoveAtSwap(i);
	}
}

bool FMaterialCacheVirtualTextureAllocator::UpdateResidencyTask(FResidencyRequest& Request, double Now)
{
	FMaterialCacheResidencyTask& Task = *Request.Task;

	if (Task.IsCancelled())
	{
		ReleaseResidencyPin(Request);
		Task.SetStatus(EMaterialCacheResidencyStatus::Released);
		return false;
	}

	if (!Request.Allocation)
	{
		Task.SetStatus(EMaterialCacheResidencyStatus::Invalidated);
		return false;
	}

	const FMaterialCacheResidencyParams& Params = Task.GetParams();

	const FResidencyEvaluation Eval = EvaluateResidency(*Request.Allocation, Params.UVRegion, Params.MipLevel);

	// Permanently unsatisfiable, fail now rather than burning the acquire deadline first
	switch (Eval.Result)
	{
	case EResidencyEval::InvalidRegion:
		ReleaseResidencyPin(Request);
		Task.SetStatus(EMaterialCacheResidencyStatus::RejectedInvalidRegion);
		return false;

	case EResidencyEval::LevelOutOfRange:
		ReleaseResidencyPin(Request);
		Task.SetStatus(EMaterialCacheResidencyStatus::RejectedLevelOutOfRange);
		return false;

	case EResidencyEval::RegionTooLarge:
		ReleaseResidencyPin(Request);
		Task.SetStatus(EMaterialCacheResidencyStatus::RejectedRegionTooLarge);
		return false;

	default:
		break;
	}

	// A query observes and retires
	if (Task.IsQuery())
	{
		FMaterialCacheResidencyResult Result = MakeResidencyResult(Eval);

		if (!Result.IsFullyResident())
		{
			Result.FinestResidentLevel = FindFinestResidentLevel(*Request.Allocation, Params.UVRegion, Params.MipLevel);
		}

		Task.SetResult(Result);
		Task.SetStatus(EMaterialCacheResidencyStatus::Completed);
		return false;
	}

	// Was resident?
	const bool bResident = Eval.Result == EResidencyEval::Evaluated && Eval.TileCount > 0 && Eval.ResidentTileCount == Eval.TileCount;
	if (!bResident)
	{
		// A pin both loads and holds, so a pinned request needs no separate tile request
		if (Task.IsPin())
		{
			if (!ApplyResidencyPin(Request, Eval))
			{
				Task.SetStatus(EMaterialCacheResidencyStatus::RejectedPinBudget);
				return false;
			}
		}
		else
		{
			RequestResidencyTiles(Request, Eval);
		}

		// The acquire deadline only governs the first arrival
		if (!Request.bAcquired && Request.AcquireDeadline > 0.0 && Now > Request.AcquireDeadline)
		{
			ReleaseResidencyPin(Request);

			// Report how far it got, a partial result is more useful than nothing
			Task.SetResult(MakeResidencyResult(Eval));
			Task.SetStatus(EMaterialCacheResidencyStatus::TimedOut);
			return false;
		}

		Task.SetStatus(EMaterialCacheResidencyStatus::Pending);
		return true;
	}

	const bool bFirstAcquisition = !Request.bAcquired;
	Request.bAcquired = true;

	// An unpinned request is one shot
	if (!Task.IsPin())
	{
		Task.SetResult(MakeResidencyResult(Eval));
		Task.SetStatus(EMaterialCacheResidencyStatus::Resident);
		return false;
	}

	if (!ApplyResidencyPin(Request, Eval))
	{
		Task.SetStatus(EMaterialCacheResidencyStatus::RejectedPinBudget);
		return false;
	}

	if (bFirstAcquisition)
	{
		Task.SetResult(MakeResidencyResult(Eval));
	}

	Task.SetStatus(EMaterialCacheResidencyStatus::Resident);
	return true;
}

FMaterialCacheVirtualTextureAllocator::FResidencyEvaluation FMaterialCacheVirtualTextureAllocator::EvaluateResidency(
	const FMaterialCacheVirtualTextureAllocation& Allocation,
	const FBox2f& UVRegion,
	int32 MipLevel
) const
{
	FResidencyEvaluation Out;

	if (!IsValidResidencyRegion(UVRegion))
	{
		Out.Result = EResidencyEval::InvalidRegion;
		return Out;
	}

	// Backing allocations are allowed to fail, in which case there is nothing to be resident in yet
	if (!Allocation.VirtualTexture)
	{
		Out.Result = EResidencyEval::NoBacking;
		return Out;
	}

	FVirtualTextureProducer* Producer = FVirtualTextureSystem::Get().FindProducer(Allocation.ProducerHandle);
	if (!Producer)
	{
		Out.Result = EResidencyEval::NoBacking;
		return Out;
	}

	if (MipLevel < 0 || MipLevel > static_cast<int32>(Producer->GetMaxLevel()))
	{
		Out.Result = EResidencyEval::LevelOutOfRange;
		return Out;
	}

	// The backing allocation addresses levels from its adaptive bias upwards
	if (MipLevel < static_cast<int32>(Allocation.VirtualTexture->GetAllocatedAdaptiveBias()))
	{
		Out.Result = EResidencyEval::TooCoarse;
		return Out;
	}

	const FIntPoint SizeInTiles(
		static_cast<int32>(Producer->GetWidthInTiles()),
		static_cast<int32>(Producer->GetHeightInTiles())
	);

	Out.Level     = MipLevel;
	Out.TileRect  = GetResidencyTileRect(UVRegion, GetLevelSizeInTiles(SizeInTiles, MipLevel));
	Out.TileCount = Out.TileRect.Area();

	if (Out.TileCount > CVarMCVTA_ResidencyMaxTilesPerRequest->GetInt())
	{
		Out.Result = EResidencyEval::RegionTooLarge;
		return Out;
	}

	Out.Result = EResidencyEval::Evaluated;

	for (int32 TileY = Out.TileRect.Min.Y; TileY < Out.TileRect.Max.Y; TileY++)
	{
		for (int32 TileX = Out.TileRect.Min.X; TileX < Out.TileRect.Max.X; TileX++)
		{
			if (IsMaterialCacheTileResident(*Producer, Allocation.ProducerHandle, TileX, TileY, MipLevel))
			{
				Out.ResidentTileCount++;
			}
		}
	}

	return Out;
}

void FMaterialCacheVirtualTextureAllocator::RequestResidencyTiles(FResidencyRequest& Request, const FResidencyEvaluation& Eval)
{
	FMaterialCacheResidencyTask& Task = *Request.Task;

	// Nothing to ask for until the backing allocation can address the level
	if (Eval.Result != EResidencyEval::Evaluated)
	{
		return;
	}

	const FMaterialCacheVirtualTextureAllocation& Allocation = *Request.Allocation;

	// Tile requests are addressed relative to the allocated virtual textur
	const int32 AllocationLevel = Eval.Level - static_cast<int32>(Allocation.VirtualTexture->GetAllocatedAdaptiveBias());
	if (AllocationLevel < 0)
	{
		return;
	}

	const FBox2f Region = NormalizeResidencyRegion(Task.GetParams().UVRegion);

	FVirtualTextureSystem::Get().RequestTiles(
		Allocation.VirtualTexture,
		FVector2D(1.0, 1.0),
		FVector2D::ZeroVector,
		FVector2D(1.0, 1.0),
		FVector2D(Region.Min),
		FVector2D(Region.Max),
		AllocationLevel
	);
}

bool FMaterialCacheVirtualTextureAllocator::ApplyResidencyPin(FResidencyRequest& Request, const FResidencyEvaluation& Eval)
{
	FMaterialCacheResidencyTask& Task = *Request.Task;

	if (Eval.Result != EResidencyEval::Evaluated)
	{
		return true;
	}

	const FMaterialCacheVirtualTextureAllocation& Allocation = *Request.Allocation;

	// Already pinned against this producer at this level, nothing to do
	if (Request.bPinApplied
		&& Request.PinnedProducerHandle == Allocation.ProducerHandle
		&& Request.PinnedLevel == Eval.Level
		&& Request.PinnedTileRect == Eval.TileRect)
	{
		return true;
	}

	// Anything held against a previous producer or level has to go first
	ReleaseResidencyPin(Request);

	// Must have producer
	FVirtualTextureProducer* Producer = FVirtualTextureSystem::Get().FindProducer(Allocation.ProducerHandle);
	if (!Producer)
	{
		return true;
	}

	if (PinnedTileCount + Eval.TileCount > CVarMCVTA_ResidencyMaxPinnedTiles->GetInt())
	{
		return false;
	}

	LockResidencyTiles(*Producer, Allocation.ProducerHandle, Eval.TileRect, Eval.Level);

	Request.PinnedProducerHandle = Allocation.ProducerHandle;
	Request.PinnedTileRect       = Eval.TileRect;
	Request.PinnedLevel          = Eval.Level;
	Request.PinnedTileCount      = Eval.TileCount;
	Request.bPinApplied          = true;

	PinnedTileCount += Eval.TileCount;

	return true;
}

void FMaterialCacheVirtualTextureAllocator::ReleaseResidencyPin(FResidencyRequest& Request)
{
	if (!Request.bPinApplied)
	{
		return;
	}

	FVirtualTextureProducer* Producer = FVirtualTextureSystem::Get().FindProducer(Request.PinnedProducerHandle);
	if (Producer)
	{
		for (int32 TileY = Request.PinnedTileRect.Min.Y; TileY < Request.PinnedTileRect.Max.Y; TileY++)
		{
			for (int32 TileX = Request.PinnedTileRect.Min.X; TileX < Request.PinnedTileRect.Max.X; TileX++)
			{
				FVirtualTextureSystem::Get().UnlockTile(
					GetMaterialCacheLocalTile(*Producer, Request.PinnedProducerHandle, TileX, TileY, Request.PinnedLevel),
					Producer
				);
			}
		}
	}

	ForgetResidencyPin(Request);
}

void FMaterialCacheVirtualTextureAllocator::ForgetResidencyPin(FResidencyRequest& Request)
{
	if (!Request.bPinApplied)
	{
		return;
	}

	PinnedTileCount -= Request.PinnedTileCount;
	checkf(PinnedTileCount >= 0, TEXT("Residency pin double-release"));

	Request.PinnedProducerHandle = {};
	Request.PinnedTileRect       = FIntRect(0, 0, 0, 0);
	Request.PinnedLevel          = 0;
	Request.PinnedTileCount      = 0;
	Request.bPinApplied          = false;
}

void FMaterialCacheVirtualTextureAllocator::ReleaseResidencyPins(const FVirtualTextureProducerHandle& ProducerHandle, int32 FinestKeptLevel)
{
	for (FResidencyRequest& Request : ResidencyRequests)
	{
		if (Request.bPinApplied && Request.PinnedProducerHandle == ProducerHandle && Request.PinnedLevel < FinestKeptLevel)
		{
			ReleaseResidencyPin(Request);
		}
	}
}

void FMaterialCacheVirtualTextureAllocator::MigrateResidencyPins(
	const FVirtualTextureProducerHandle& OldProducerHandle,
	const FVirtualTextureProducerHandle& NewProducerHandle
)
{
	FVirtualTextureSystem& System = FVirtualTextureSystem::Get();

	FVirtualTextureProducer* OldProducer = System.FindProducer(OldProducerHandle);
	FVirtualTextureProducer* NewProducer = System.FindProducer(NewProducerHandle);
	check(OldProducer && NewProducer);

	// Lock records for the new producer, the pages are found already locked
	for (FResidencyRequest& Request : ResidencyRequests)
	{
		if (!Request.bPinApplied || Request.PinnedProducerHandle != OldProducerHandle)
		{
			continue;
		}

		LockResidencyTiles(*NewProducer, NewProducerHandle, Request.PinnedTileRect, Request.PinnedLevel);
		Request.PinnedProducerHandle = NewProducerHandle;
	}

	// Drop the old records, no page is found under the old producer anymore so none is unlocked
	System.ForceUnlockAllTiles(OldProducerHandle, OldProducer);
}

FMaterialCacheResidencyResult FMaterialCacheVirtualTextureAllocator::MakeResidencyResult(const FResidencyEvaluation& Eval)
{
	FMaterialCacheResidencyResult Out;

	if (Eval.Result != EResidencyEval::Evaluated)
	{
		return Out;
	}

	Out.TileCount         = Eval.TileCount;
	Out.ResidentTileCount = Eval.ResidentTileCount;

	if (Out.IsFullyResident())
	{
		Out.FinestResidentLevel = Eval.Level;
	}

	return Out;
}

int32 FMaterialCacheVirtualTextureAllocator::FindFinestResidentLevel(
	const FMaterialCacheVirtualTextureAllocation& Allocation,
	const FBox2f& UVRegion,
	int32 MipLevel
) const
{
	for (int32 Level = MipLevel; Level <= GMaterialCacheResidencyMaxLevel; Level++)
	{
		const FResidencyEvaluation Eval = EvaluateResidency(Allocation, UVRegion, Level);

		if (Eval.Result == EResidencyEval::LevelOutOfRange)
		{
			break;
		}

		if (Eval.Result == EResidencyEval::Evaluated && Eval.TileCount > 0 && Eval.ResidentTileCount == Eval.TileCount)
		{
			return Level;
		}
	}

	return INDEX_NONE;
}
