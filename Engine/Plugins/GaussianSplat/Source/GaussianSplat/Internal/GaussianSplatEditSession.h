// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "GaussianSplatEditMasks.h"
#include "Math/Color.h"
#include "Math/Ray.h"
#include "Math/Sphere.h"
#include "UObject/Object.h"
#include "UObject/WeakObjectPtr.h"

#include "GaussianSplatEditSession.generated.h"

#define UE_API GAUSSIANSPLAT_API

class UGaussianSplat;
class UGaussianSplatComponent;
struct FConvexVolume;
struct FGaussianSplatCluster;

/**
 * Selection and visibility edits on one splat asset, drawn by one component. Visibility edits are made on a working mask,
 * which Apply writes into the asset's hidden mask. Masks use editor splat index: bit N of word W is editor splat W * 64 + N.
 */
UCLASS(Transient, MinimalAPI)
class UGaussianSplatEditSession : public UObject
{
	GENERATED_BODY()

#if WITH_EDITORONLY_DATA
public:
	/** Begins an edit session for SourceAsset, owned by InComponent. The working mask starts as the asset's hidden mask. */
	UE_API void Initialize(UGaussianSplat* InSourceAsset, UGaussianSplatComponent* InComponent);

	/** Discards the selection and pending changes and detaches from the component. */
	UE_API void Shutdown();

	/** Gets the splat asset being edited */
	UGaussianSplat* GetSourceAsset() const { return SourceAsset.Get(); }

	/**
	 * Sets the source preview of the source asset that selection queries use for cluster bounds and
	 * the component draws edits on. Queries do nothing while it is null.
	 */
	UE_API void SetSourcePreview(const UGaussianSplat* InSourcePreview);
	
	/** Gets the source preview of the asset being edited */
	const UGaussianSplat* GetSourcePreview() const { return SourcePreview.Get(); }

	/** Gets the LOD0 clusters of the source preview, or an empty view if it is null or cannot be edited. */
	UE_API TConstArrayView<FGaussianSplatCluster> GetEditableClusters() const;

	/**
	 * Selects any selectable splats whose center is inside WorldVolume, combined with the current selection by Mode.
	 * Selectable splats are those not hidden by the working mask.
	 * Does nothing if the source preview is null or cannot be edited.
	 */
	UE_API void SelectByConvexVolume(const FConvexVolume& WorldVolume, EGaussianSplatSelectionMode Mode);

	/**
	 * Selects any selectable splats whose center is inside WorldSphere, combined with the current selection by Mode.
	 * Does nothing if the source preview is null or cannot be edited.
	 */
	UE_API void SelectBySphere(const FSphere& WorldSphere, EGaussianSplatSelectionMode Mode);

	/** Clears the current selection */
	UE_API void ClearSelection();

	/** Selects every selectable splat that is not selected and deselects the rest. */
	UE_API void InvertSelection();

	/** Gets whether any splats are currently selected */
	bool HasSelectedSplats() const { return !SelectedMask.IsEmpty(); }

	/** Gets the number of splats that are currently selected */
	UE_API int64 GetNumSelectedSplats() const;

	/** Returns true if any selected splat is not hidden by the working mask. */
	UE_API bool HasSelectedVisibleSplats() const;

	/** Hides the selected splats in the working mask, then clears the selection. Records undo if a transaction is open. */
	UE_API void HideSelected();

	/** Shows every splat in the working mask. Records undo if a transaction is open. */
	UE_API void ResetVisibility();

	/** Returns true if there are pending hidden splats */
	bool HasWorkingHiddenSplats() const { return !WorkingHiddenMask.IsEmpty(); }

	/** Returns true if the working mask differs from the source asset's hidden mask. */
	UE_API bool HasPendingChanges() const;

	/** Number of splats hidden by the working mask but not by the source asset's hidden mask. */
	UE_API int64 GetNumPendingHides() const;

	/** Number of splats hidden by the source asset's hidden mask but not by the working mask. */
	UE_API int64 GetNumPendingUnhides() const;

	/**
	 * Replaces the source asset's hidden mask with the working mask, which rebuilds its runtime data, and clears the selection.
	 * Records undo if a transaction is open; undoing it restores the asset's mask and leaves the changes pending.
	 */
	UE_API void Apply();

	/** Resets the working mask to the source asset's hidden mask. Records undo if a transaction is open. */
	UE_API void Revert();

	/**
	 * Finds the selectable splat nearest to WorldRay's origin whose center lies within RadiusScale times its largest scale axis
	 * of the ray. Splats with zero opacity or zero scale are skipped. Returns false if none is found or the source preview is
	 * null. OutHit is the world-space center of that splat.
	 */
	UE_API bool LineTraceSplat(const FRay& WorldRay, float RadiusScale, FVector& OutHit) const;

	TConstArrayView<uint64> GetSelectedMask() const { return SelectedMask; }
	TConstArrayView<uint64> GetWorkingHiddenMask() const { return WorkingHiddenMask; }

	/** When set, the component draws the source asset's runtime data instead of the source preview, and the tools are disabled. */
	UE_API void SetPreviewResult(bool bInPreviewResult);
	bool IsPreviewingResult() const { return bPreviewResult; }

	/** When set, the component draws only the finest resident LOD. */
	void SetForceFinestLOD(bool bInForceFinestLOD) { bForceFinestLOD = bInForceFinestLOD; }
	bool IsForcingFinestLOD() const { return bForceFinestLOD; }

	void SetSelectionColor(const FLinearColor& InSelectionColor) { SelectionColor = InSelectionColor; }
	const FLinearColor& GetSelectionColor() const { return SelectionColor; }

	//~ Begin UObject interface
#if WITH_EDITOR
	UE_API virtual void PostEditUndo() override;
#endif
protected:
	UE_API virtual void BeginDestroy() override;
	//~ End UObject interface

private:
	struct FMaskCounts
	{
		int64 NumSelected = 0;
		int64 NumSelectedHidden = 0;
		int64 NumPendingHides = 0;
		int64 NumPendingUnhides = 0;
	};

	/** Returns the bit counts of the current masks */
	const FMaskCounts& GetMaskCounts() const;

	/** Marks the cached mask counts stale and tells the component its edits changed */
	void NotifyEditsChanged();

	void OnSplatDataChanged(UGaussianSplat* ChangedAsset);

	int32 GetNumMasks() const;

	TWeakObjectPtr<UGaussianSplat> SourceAsset;
	TWeakObjectPtr<UGaussianSplatComponent> Component;
	TWeakObjectPtr<const UGaussianSplat> SourcePreview;

	/** Cached clusters of the source preview being edited */
	TConstArrayView<FGaussianSplatCluster> EditableClusters;

	UPROPERTY()
	TArray<uint64> WorkingHiddenMask;

	UPROPERTY()
	TArray<uint64> CommittedHiddenMask;

	TArray<uint64> SelectedMask;

	/** Editor splat count the masks were sized for; a different count means the source data was replaced */
	int32 NumEditorSplats = 0;

	mutable FMaskCounts CachedMaskCounts;
	mutable bool bMaskCountsStale = true;

	FLinearColor SelectionColor = FLinearColor::Transparent;

	bool bPreviewResult = false;
	bool bForceFinestLOD = false;

	/** Set while Apply writes the asset's hidden mask */
	bool bIsApplying = false;

	FDelegateHandle OnDataChangedHandle;
#endif
};

#undef UE_API
