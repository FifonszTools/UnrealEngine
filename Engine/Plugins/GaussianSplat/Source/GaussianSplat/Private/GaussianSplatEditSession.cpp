// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GaussianSplatEditSession.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(GaussianSplatEditSession)

#if WITH_EDITORONLY_DATA

#include "GaussianSplat.h"
#include "GaussianSplatCluster.h"
#include "GaussianSplatCommon.h"
#include "GaussianSplatComponent.h"
#include "GaussianSplatFormats.h"

#include "Algo/AnyOf.h"
#include "Algo/Sort.h"
#include "Async/ParallelFor.h"
#include "ConvexVolume.h"
#include "HAL/PlatformAtomics.h"
#include "Math/Box.h"
#include "Templates/UnrealTemplate.h"

namespace GaussianSplatEditSessionPrivate
{
	using namespace GaussianSplat::EditMasks;

	/** Data of an editable asset used by the selection queries; all positions are in component local space. */
	struct FEditData
	{
		/** LOD0 clusters of the source preview */
		TConstArrayView<FGaussianSplatCluster> Clusters;

		/** Editor splats of the source asset; LOD0 runtime splat N of the source preview is editor splat N */
		TConstArrayView<FGaussianSplatFormatFloat::FBaseData> Splats;

		uint32 LOD0SplatOffset = 0;

		uint32 GetFirstSplat(int32 ClusterIndex) const
		{
			return Clusters[ClusterIndex].SplatOffset - LOD0SplatOffset;
		}
	};

	/**
	 * Fills OutData from Asset, SourcePreview and its editable Clusters. Returns false if either asset is null, Clusters is
	 * empty, or Asset's editor splat count differs from SourcePreview's.
	 */
	bool GetEditData(const UGaussianSplat* Asset, const UGaussianSplat* SourcePreview, TConstArrayView<FGaussianSplatCluster> Clusters, FEditData& OutData)
	{
		if (!Asset || !SourcePreview)
		{
			return false;
		}

		OutData.Clusters = Clusters;
		OutData.Splats = Asset->GetEditorData().BaseData;
		if (OutData.Clusters.IsEmpty() || OutData.Splats.Num() != SourcePreview->GetNumSplats())
		{
			return false;
		}

		OutData.LOD0SplatOffset = OutData.Clusters[0].SplatOffset;
		return true;
	}

	/** Sizes Selected to NumMasks. Replace mode, or a selection made for a different splat count, starts empty. */
	void PrepareSelection(TArray<uint64>& Selected, int32 NumMasks, EGaussianSplatSelectionMode Mode)
	{
		if (Mode == EGaussianSplatSelectionMode::Replace || Selected.Num() != NumMasks)
		{
			Selected.Reset();
			Selected.SetNumZeroed(NumMasks);
		}
	}

	//** Empties Masks if no bit is set, so an empty array always means no bit is set. */
	void EmptyIfZero(TArray<uint64>& Masks)
	{
		if (!Algo::AnyOf(Masks, [](uint64 Mask) { return Mask != 0; }))
		{
			Masks.Empty();
		}
	}

	uint64 GetMask(TConstArrayView<uint64> Masks, int32 MaskIndex)
	{
		return Masks.IsValidIndex(MaskIndex) ? Masks[MaskIndex] : 0;
	}

	/** Returns true if A and B have the same bits set; missing words read as 0 */
	bool AreMasksEqual(TConstArrayView<uint64> A, TConstArrayView<uint64> B)
	{
		const int32 NumMasks = FMath::Max(A.Num(), B.Num());
		for (int32 MaskIndex = 0; MaskIndex < NumMasks; ++MaskIndex)
		{
			if (GetMask(A, MaskIndex) != GetMask(B, MaskIndex))
			{
				return false;
			}
		}
		return true;
	}

	enum class EClusterOverlap : uint8
	{
		None,
		Partial,
		Full
	};

	/**
	 * Combines the splats picked by the tests into Selected according to Mode, skipping splats set in Unselectable. ClusterTest
	 * takes a local cluster box and returns EClusterOverlap; SplatTest takes a local splat position and is only called for
	 * partial overlaps. Selected must hold one word per 64 editor splats.
	 */
	template <typename ClusterTestType, typename SplatTestType>
	void UpdateSelection(const FEditData& Data, TConstArrayView<uint64> Unselectable, EGaussianSplatSelectionMode Mode, TArray<uint64>& Selected,
		const ClusterTestType& ClusterTest, const SplatTestType& SplatTest)
	{
		TArray<uint64> Hits;
		Hits.SetNumZeroed(Selected.Num());

		ParallelFor(Data.Clusters.Num(), [&Data, &Hits, &ClusterTest, &SplatTest](int32 ClusterIndex)
		{
			const FGaussianSplatCluster& Cluster = Data.Clusters[ClusterIndex];
			const EClusterOverlap Overlap = ClusterTest(FBox(FVector(Cluster.BoundsMin), FVector(Cluster.BoundsMax)));
			if (Overlap == EClusterOverlap::None)
			{
				return;
			}

			// Neighboring clusters can share a word, so words are merged atomically
			auto MergeMask = [&Hits](uint32 MaskIndex, uint64 Bits)
			{
				if (Bits != 0)
				{
					FPlatformAtomics::InterlockedOr(reinterpret_cast<volatile int64*>(&Hits[MaskIndex]), int64(Bits));
				}
			};

			const uint32 FirstSplat = Data.GetFirstSplat(ClusterIndex);
			uint32 MaskIndex = FirstSplat / SplatsPerMask;
			uint64 MaskBits = 0;
			for (uint32 SplatIndex = FirstSplat; SplatIndex < FirstSplat + Cluster.SplatCount; ++SplatIndex)
			{
				if (SplatIndex / SplatsPerMask != MaskIndex)
				{
					MergeMask(MaskIndex, MaskBits);
					MaskIndex = SplatIndex / SplatsPerMask;
					MaskBits = 0;
				}

				const FVector3f& Position = Data.Splats[SplatIndex].Position;
				if (!Position.ContainsNaN() && (Overlap == EClusterOverlap::Full || SplatTest(FVector(Position))))
				{
					MaskBits |= uint64(1) << (SplatIndex % SplatsPerMask);
				}
			}
			MergeMask(MaskIndex, MaskBits);
		});

		for (int32 MaskIndex = 0; MaskIndex < Selected.Num(); ++MaskIndex)
		{
			const uint64 MaskHits = Hits[MaskIndex] & ~GetMask(Unselectable, MaskIndex);
			Selected[MaskIndex] = (Mode == EGaussianSplatSelectionMode::Subtract) ? (Selected[MaskIndex] & ~MaskHits) : (Selected[MaskIndex] | MaskHits);
		}
	}

	/**
	 * Returns the distance along the ray to where it enters Box, or a negative value if it misses.
	 * A ray starting inside Box enters at 0.
	 */
	double GetRayBoxEntry(const FBox& Box, const FVector& Origin, const FVector& InverseDirection)
	{
		const FVector T0 = (Box.Min - Origin) * InverseDirection;
		const FVector T1 = (Box.Max - Origin) * InverseDirection;
		const double Entry = FMath::Max3(FMath::Min(T0.X, T1.X), FMath::Min(T0.Y, T1.Y), FMath::Min(T0.Z, T1.Z));
		const double Exit = FMath::Min3(FMath::Max(T0.X, T1.X), FMath::Max(T0.Y, T1.Y), FMath::Max(T0.Z, T1.Z));
		return (Exit >= FMath::Max(Entry, 0.0)) ? FMath::Max(Entry, 0.0) : -1.0;
	}
}

void UGaussianSplatEditSession::Initialize(UGaussianSplat* InSourceAsset, UGaussianSplatComponent* InComponent)
{
	Shutdown();

	SetFlags(RF_Transactional);
	SourceAsset = InSourceAsset;
	Component = InComponent;
	NumEditorSplats = InSourceAsset ? InSourceAsset->GetNumSplats() : 0;
	if (InSourceAsset)
	{
		CommittedHiddenMask = InSourceAsset->GetHiddenSplatMask();
		WorkingHiddenMask = CommittedHiddenMask;
	}

	OnDataChangedHandle = UGaussianSplat::GetOnDataChanged().AddUObject(this, &UGaussianSplatEditSession::OnSplatDataChanged);
	if (InComponent)
	{
		InComponent->SetEditSession(this);
	}
}

void UGaussianSplatEditSession::Shutdown()
{
	UGaussianSplat::GetOnDataChanged().Remove(OnDataChangedHandle);
	OnDataChangedHandle.Reset();

	if (UGaussianSplatComponent* OldComponent = Component.Get(); OldComponent && OldComponent->GetEditSession() == this)
	{
		OldComponent->SetEditSession(nullptr);
	}

	SourceAsset.Reset();
	Component.Reset();
	SourcePreview.Reset();
	EditableClusters = {};
	WorkingHiddenMask.Empty();
	CommittedHiddenMask.Empty();
	SelectedMask.Empty();
	NumEditorSplats = 0;
	NotifyEditsChanged();
}

void UGaussianSplatEditSession::SetSourcePreview(const UGaussianSplat* InSourcePreview)
{
	if (SourcePreview.Get() != InSourcePreview)
	{
		SourcePreview = InSourcePreview;
		EditableClusters = InSourcePreview ? GaussianSplat::EditMasks::GetEditableLOD0Clusters(*InSourcePreview) : TConstArrayView<FGaussianSplatCluster>();
		NotifyEditsChanged();
	}
}

TConstArrayView<FGaussianSplatCluster> UGaussianSplatEditSession::GetEditableClusters() const
{
	// The view points into the source preview's runtime data, so it is only valid while the preview is
	return SourcePreview.IsValid() ? EditableClusters : TConstArrayView<FGaussianSplatCluster>();
}

void UGaussianSplatEditSession::SelectByConvexVolume(const FConvexVolume& WorldVolume, EGaussianSplatSelectionMode Mode)
{
	using namespace GaussianSplatEditSessionPrivate;

	const UGaussianSplatComponent* TargetComponent = Component.Get();
	FEditData Data;
	if (!TargetComponent || !GetEditData(SourceAsset.Get(), SourcePreview.Get(), GetEditableClusters(), Data))
	{
		return;
	}

	const FMatrix WorldToLocal = TargetComponent->GetComponentTransform().ToInverseMatrixWithScale();
	FConvexVolume LocalVolume;
	LocalVolume.Planes.Reserve(WorldVolume.Planes.Num());
	for (const FPlane& Plane : WorldVolume.Planes)
	{
		LocalVolume.Planes.Add(Plane.TransformBy(WorldToLocal));
	}
	LocalVolume.Init();

	PrepareSelection(SelectedMask, GetNumMasks(), Mode);
	UpdateSelection(Data, WorkingHiddenMask, Mode, SelectedMask,
		[&LocalVolume](const FBox& Box)
		{
			bool bFullyContained = false;
			if (!LocalVolume.IntersectBox(Box.GetCenter(), Box.GetExtent(), bFullyContained))
			{
				return EClusterOverlap::None;
			}
			return bFullyContained ? EClusterOverlap::Full : EClusterOverlap::Partial;
		},
		[&LocalVolume](const FVector& Position)
		{
			return LocalVolume.IntersectPoint(Position);
		});
	EmptyIfZero(SelectedMask);

	NotifyEditsChanged();
}

void UGaussianSplatEditSession::SelectBySphere(const FSphere& WorldSphere, EGaussianSplatSelectionMode Mode)
{
	using namespace GaussianSplatEditSessionPrivate;

	const UGaussianSplatComponent* TargetComponent = Component.Get();
	FEditData Data;
	if (!TargetComponent || !GetEditData(SourceAsset.Get(), SourcePreview.Get(), GetEditableClusters(), Data))
	{
		return;
	}

	// Tested in world space, since a non-uniform scale makes the sphere an ellipsoid in local space
	const FTransform& LocalToWorld = TargetComponent->GetComponentTransform();

	PrepareSelection(SelectedMask, GetNumMasks(), Mode);
	UpdateSelection(Data, WorkingHiddenMask, Mode, SelectedMask,
		[&WorldSphere, &LocalToWorld](const FBox& Box)
		{
			FVector Corners[8];
			Box.GetVertices(Corners);

			FBox WorldBox(ForceInit);
			bool bAllInside = true;
			for (FVector& Corner : Corners)
			{
				Corner = LocalToWorld.TransformPosition(Corner);
				WorldBox += Corner;
				bAllInside &= WorldSphere.IsInside(Corner, 0.0);
			}

			if (bAllInside)
			{
				return EClusterOverlap::Full;
			}
			return FMath::SphereAABBIntersection(WorldSphere, WorldBox) ? EClusterOverlap::Partial : EClusterOverlap::None;
		},
		[&WorldSphere, &LocalToWorld](const FVector& Position)
		{
			return WorldSphere.IsInside(LocalToWorld.TransformPosition(Position), 0.0);
		});
	EmptyIfZero(SelectedMask);

	NotifyEditsChanged();
}

void UGaussianSplatEditSession::ClearSelection()
{
	if (!SelectedMask.IsEmpty())
	{
		SelectedMask.Empty();
		NotifyEditsChanged();
	}
}

void UGaussianSplatEditSession::InvertSelection()
{
	using namespace GaussianSplatEditSessionPrivate;

	FEditData Data;
	if (!GetEditData(SourceAsset.Get(), SourcePreview.Get(), GetEditableClusters(), Data))
	{
		return;
	}

	const int32 NumMasks = GetNumMasks();
	PrepareSelection(SelectedMask, NumMasks, EGaussianSplatSelectionMode::Add);
	for (int32 MaskIndex = 0; MaskIndex < NumMasks; ++MaskIndex)
	{
		const uint64 Unselectable = GetMask(WorkingHiddenMask, MaskIndex);
		const uint64 Valid = CreateBitMask(uint32(NumEditorSplats) - uint32(MaskIndex) * SplatsPerMask);
		SelectedMask[MaskIndex] = ~SelectedMask[MaskIndex] & ~Unselectable & Valid;
	}
	EmptyIfZero(SelectedMask);

	NotifyEditsChanged();
}

int64 UGaussianSplatEditSession::GetNumSelectedSplats() const
{
	return GetMaskCounts().NumSelected;
}

bool UGaussianSplatEditSession::HasSelectedVisibleSplats() const
{
	const FMaskCounts& Counts = GetMaskCounts();
	return Counts.NumSelected > Counts.NumSelectedHidden;
}

void UGaussianSplatEditSession::HideSelected()
{
	using namespace GaussianSplatEditSessionPrivate;

	if (SelectedMask.IsEmpty())
	{
		return;
	}

	Modify();

	WorkingHiddenMask.SetNumZeroed(FMath::Max(WorkingHiddenMask.Num(), SelectedMask.Num()));
	for (int32 MaskIndex = 0; MaskIndex < SelectedMask.Num(); ++MaskIndex)
	{
		WorkingHiddenMask[MaskIndex] |= SelectedMask[MaskIndex];
	}
	EmptyIfZero(WorkingHiddenMask);

	SelectedMask.Empty();
	NotifyEditsChanged();
}

void UGaussianSplatEditSession::ResetVisibility()
{
	if (WorkingHiddenMask.IsEmpty())
	{
		return;
	}

	Modify();

	WorkingHiddenMask.Empty();
	NotifyEditsChanged();
}

bool UGaussianSplatEditSession::HasPendingChanges() const
{
	const FMaskCounts& Counts = GetMaskCounts();
	return Counts.NumPendingHides > 0 || Counts.NumPendingUnhides > 0;
}

int64 UGaussianSplatEditSession::GetNumPendingHides() const
{
	return GetMaskCounts().NumPendingHides;
}

int64 UGaussianSplatEditSession::GetNumPendingUnhides() const
{
	return GetMaskCounts().NumPendingUnhides;
}

void UGaussianSplatEditSession::Apply()
{
	UGaussianSplat* Asset = SourceAsset.Get();
	if (!Asset || !HasPendingChanges())
	{
		return;
	}

	Modify();

	CommittedHiddenMask = WorkingHiddenMask;
	SelectedMask.Empty();
	NotifyEditsChanged();

	TGuardValue<bool> ApplyingGuard(bIsApplying, true);
	Asset->SetHiddenSplatMask(TArray<uint64>(WorkingHiddenMask));
}

void UGaussianSplatEditSession::Revert()
{
	const UGaussianSplat* Asset = SourceAsset.Get();
	if (!Asset || !HasPendingChanges())
	{
		return;
	}

	Modify();

	WorkingHiddenMask = Asset->GetHiddenSplatMask();
	NotifyEditsChanged();
}

bool UGaussianSplatEditSession::LineTraceSplat(const FRay& WorldRay, float RadiusScale, FVector& OutHit) const
{
	using namespace GaussianSplatEditSessionPrivate;

	const UGaussianSplatComponent* TargetComponent = Component.Get();
	FEditData Data;
	if (!TargetComponent || !GetEditData(SourceAsset.Get(), SourcePreview.Get(), GetEditableClusters(), Data) || RadiusScale <= 0.0f)
	{
		return false;
	}

	// Distances along the ray keep their order under the affine local transform, so the nearest local hit is the nearest world hit
	const FTransform& LocalToWorld = TargetComponent->GetComponentTransform();
	const FVector Origin = LocalToWorld.InverseTransformPosition(WorldRay.Origin);
	const FVector Direction = LocalToWorld.InverseTransformVector(WorldRay.Direction).GetSafeNormal();
	if (Direction.IsZero())
	{
		return false;
	}

	auto SafeInverse = [](double Value)
	{
		return Value != 0.0 ? 1.0 / Value : UE_BIG_NUMBER;
	};
	const FVector InverseDirection(SafeInverse(Direction.X), SafeInverse(Direction.Y), SafeInverse(Direction.Z));

	// Cluster bounds are padded by SplatBoundsScale times each splat's largest scale axis, so that padding is at most the
	// box's smallest half extent. Growing the box by the remaining factor of that extent keeps every hit sphere inside it.
	const double BoxGrowth = FMath::Max(double(RadiusScale) / GaussianSplatCommon::SplatBoundsScale - 1.0, 0.0);

	struct FClusterEntry
	{
		double Entry;
		int32 ClusterIndex;
	};
	TArray<FClusterEntry> Entries;
	for (int32 ClusterIndex = 0; ClusterIndex < Data.Clusters.Num(); ++ClusterIndex)
	{
		const FGaussianSplatCluster& Cluster = Data.Clusters[ClusterIndex];
		const FBox Box(FVector(Cluster.BoundsMin), FVector(Cluster.BoundsMax));
		const double Entry = GetRayBoxEntry(Box.ExpandBy(Box.GetExtent().GetMin() * BoxGrowth), Origin, InverseDirection);
		if (Entry >= 0.0)
		{
			Entries.Add({ Entry, ClusterIndex });
		}
	}
	Algo::SortBy(Entries, &FClusterEntry::Entry);

	const TConstArrayView<uint64> Unselectable = WorkingHiddenMask;
	double BestDistance = TNumericLimits<double>::Max();
	FVector BestPosition = FVector::ZeroVector;
	for (const FClusterEntry& Entry : Entries)
	{
		// Every hit in this or a later cluster lies past its entry distance
		if (Entry.Entry > BestDistance)
		{
			break;
		}

		const uint32 FirstSplat = Data.GetFirstSplat(Entry.ClusterIndex);
		const uint32 SplatCount = Data.Clusters[Entry.ClusterIndex].SplatCount;
		for (uint32 SplatIndex = FirstSplat; SplatIndex < FirstSplat + SplatCount; ++SplatIndex)
		{
			const FGaussianSplatFormatFloat::FBaseData& Splat = Data.Splats[SplatIndex];
			if (TestBit(Unselectable, SplatIndex) || Splat.Opacity <= 0.0f || Splat.Position.ContainsNaN() || Splat.Scale.ContainsNaN())
			{
				continue;
			}

			const double Radius = double(RadiusScale) * Splat.Scale.GetAbsMax();
			const FVector Position(Splat.Position);
			const double Distance = FVector::DotProduct(Position - Origin, Direction);
			if (Radius <= 0.0 || Distance < 0.0 || Distance >= BestDistance)
			{
				continue;
			}

			if (FVector::DistSquared(Position, Origin + Direction * Distance) <= FMath::Square(Radius))
			{
				BestDistance = Distance;
				BestPosition = Position;
			}
		}
	}

	if (BestDistance == TNumericLimits<double>::Max())
	{
		return false;
	}

	OutHit = LocalToWorld.TransformPosition(BestPosition);
	return true;
}

void UGaussianSplatEditSession::SetPreviewResult(bool bInPreviewResult)
{
	if (bPreviewResult != bInPreviewResult)
	{
		bPreviewResult = bInPreviewResult;
		NotifyEditsChanged();
	}
}

void UGaussianSplatEditSession::BeginDestroy()
{
	// Detaches from the component, so it stops drawing these edits
	Shutdown();

	Super::BeginDestroy();
}

#if WITH_EDITOR
void UGaussianSplatEditSession::PostEditUndo()
{
	Super::PostEditUndo();

	NotifyEditsChanged();
}
#endif

void UGaussianSplatEditSession::NotifyEditsChanged()
{
	bMaskCountsStale = true;
	if (const UGaussianSplatComponent* TargetComponent = Component.Get())
	{
		TargetComponent->MarkEditPreviewChanged();
	}
}

const UGaussianSplatEditSession::FMaskCounts& UGaussianSplatEditSession::GetMaskCounts() const
{
	using namespace GaussianSplatEditSessionPrivate;

	if (!bMaskCountsStale)
	{
		return CachedMaskCounts;
	}

	const UGaussianSplat* Asset = SourceAsset.Get();
	const TConstArrayView<uint64> Committed = Asset ? Asset->GetHiddenSplatMask() : TConstArrayView<uint64>();

	CachedMaskCounts = FMaskCounts();
	const int32 NumMasks = FMath::Max3(SelectedMask.Num(), WorkingHiddenMask.Num(), Committed.Num());
	for (int32 MaskIndex = 0; MaskIndex < NumMasks; ++MaskIndex)
	{
		const uint64 Selected = GetMask(SelectedMask, MaskIndex);
		const uint64 Working = GetMask(WorkingHiddenMask, MaskIndex);
		const uint64 CommittedMask = GetMask(Committed, MaskIndex);
		CachedMaskCounts.NumSelected += FMath::CountBits64(Selected);
		CachedMaskCounts.NumSelectedHidden += FMath::CountBits64(Selected & Working);
		CachedMaskCounts.NumPendingHides += FMath::CountBits64(Working & ~CommittedMask);
		CachedMaskCounts.NumPendingUnhides += FMath::CountBits64(CommittedMask & ~Working);
	}
	bMaskCountsStale = false;
	return CachedMaskCounts;
}

void UGaussianSplatEditSession::OnSplatDataChanged(UGaussianSplat* ChangedAsset)
{
	using namespace GaussianSplatEditSessionPrivate;

	if (ChangedAsset == nullptr || ChangedAsset != SourceAsset.Get())
	{
		return;
	}

	// Masks keep their editor splat indices across rebuilds, unless the editor splats were replaced
	const int32 NewNumEditorSplats = ChangedAsset->GetNumSplats();
	if (NewNumEditorSplats != NumEditorSplats)
	{
		NumEditorSplats = NewNumEditorSplats;
		SelectedMask.Empty();
	}

	// A committed mask changed outside this session invalidates the pending changes made against the old one. Undoing an
	// Apply restores CommittedHiddenMask with the asset's mask, so it does not count as an outside change.
	if (!bIsApplying && !AreMasksEqual(CommittedHiddenMask, ChangedAsset->GetHiddenSplatMask()))
	{
		CommittedHiddenMask = ChangedAsset->GetHiddenSplatMask();
		WorkingHiddenMask = CommittedHiddenMask;
	}

	NotifyEditsChanged();
}

int32 UGaussianSplatEditSession::GetNumMasks() const
{
	return FMath::DivideAndRoundUp(NumEditorSplats, int32(GaussianSplat::EditMasks::SplatsPerMask));
}

#endif // WITH_EDITORONLY_DATA
