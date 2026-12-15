// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Math/Box.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "PrimitiveOcclusionVisualization.generated.h"

class FElementDrawer;
class FSceneRenderer;
class FSceneRendererBase;
class FViewInfo;
struct FEngineShowFlags;

/** Which bounds of the primitives found occluded PrimitiveOcclusion.Bounds draws. */
UENUM(meta = (PythonType))
enum class EOcclusionBoundsOccluded : uint8
{
	None,
	/** The primitive bounds. */
	Unexpanded,
	/** The primitive bounds expanded per r.Expand*BBoxes*, as an occlusion query tests them. Only for primitives considered for a test this frame. */
	Expanded,
};

/** Which bounds of the primitives tested for occlusion PrimitiveOcclusion.Bounds draws. */
UENUM(meta = (PythonType))
enum class EOcclusionBoundsQueried : uint8
{
	None,
	/** The bounds the occlusion query tests, expanded per r.Expand*BBoxes*. */
	Expanded,
	/** The primitive bounds, and the expanded bounds. */
	UnexpandedAndExpanded,
};

/** FRequest::Parameters of PrimitiveOcclusion.Bounds. */
USTRUCT(meta = (PythonType))
struct FOcclusionBoundsParameters
{
	GENERATED_BODY()

	UPROPERTY(meta = (PythonReadWrite))
	EOcclusionBoundsOccluded Occluded = EOcclusionBoundsOccluded::Unexpanded;

	UPROPERTY(meta = (PythonReadWrite))
	EOcclusionBoundsQueried Queried = EOcclusionBoundsQueried::None;
};

/** FResponse::Data of PrimitiveOcclusion.Bounds. */
USTRUCT(meta = (PythonType))
struct FOcclusionBoundsResponseData
{
	GENERATED_BODY()

	/** The boxes drawn. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 BoxCount = 0;
};

/** FRequest::Parameters of PrimitiveOcclusion.PrecomputedVisibilityCells. */
USTRUCT(meta = (PythonType))
struct FPrecomputedVisibilityCellsParameters
{
	GENERATED_BODY()

	/** Draws only the cells of the hash bucket the view is in, instead of all cells in the view frustum. */
	UPROPERTY(meta = (PythonReadWrite))
	bool bRelevantOnly = false;
};

/** FResponse::Data of PrimitiveOcclusion.PrecomputedVisibilityCells. */
USTRUCT(meta = (PythonType))
struct FPrecomputedVisibilityCellsResponseData
{
	GENERATED_BODY()

	/** The cells drawn. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 CellCount = 0;

	/** Whether the view is in a cell, so precomputed visibility can cull primitives for it. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bViewInCell = false;
};

namespace UE::Renderer::PrimitiveOcclusion
{
	inline const FLazyName BoundsEndpoint(TEXT("PrimitiveOcclusion.Bounds"));
	inline const FLazyName PrecomputedVisibilityCellsEndpoint(TEXT("PrimitiveOcclusion.PrecomputedVisibilityCells"));

	/** The output of both endpoints. */
	inline const FLazyName WireframesOutput(TEXT("Wireframes"));

	enum class EBoundsRecordKind : uint8
	{
		/** The unexpanded bounds of a primitive found occluded. */
		Occluded,
		/** The expanded bounds of a primitive found occluded, whether or not it is tested again this frame. */
		OccludedExpanded,
		/** The unexpanded bounds of a primitive tested for occlusion. */
		QueriedUnexpanded,
		/** The expanded bounds an occlusion query tests. */
		QueriedExpanded,
		/** The bounds of a primitive culled by precomputed visibility. */
		PrecomputedOccluded,
	};

	/** Bounds the occlusion culling worked with, recorded for PrimitiveOcclusion.Bounds. */
	struct FBoundsRecord
	{
		FBox Box;
		EBoundsRecordKind Kind;
		bool bOccluded;
	};

	/** The records of the bounds an occlusion test is issued for: unexpanded and expanded. */
	using FTestedBoundsRecords = TArray<FBoundsRecord, TInlineAllocator<2>>;

	/** The bounds the occlusion culling of a view records, limited to the kinds the requests for PrimitiveOcclusion.Bounds draw. */
	struct FBoundsRecords
	{
		TArray<FBoundsRecord> Records;

		/** Bits indexed by EBoundsRecordKind. */
		uint8 Kinds = 0;

		bool ShouldRecord(EBoundsRecordKind Kind) const
		{
			return (Kinds & (1u << uint8(Kind))) != 0;
		}
	};

	/** Whether the occlusion culling records its bounds, so PrimitiveOcclusion.Bounds can be answered. */
	bool ShouldRecordBounds(FSceneRenderer& SceneRenderer);

	/** The records the occlusion culling of a view records its bounds into, or null when it doesn't record them. */
	FBoundsRecords* GetBoundsRecords(FSceneRenderer& SceneRenderer, const FViewInfo& View);

	/**
	 * Whether the view modes draw into the authoring overlay: r.VisualizeOccludedPrimitives and r.VisualizePrimitiveBBoxes draw what PrimitiveOcclusion.Bounds
	 * does, and the PrecomputedVisibilityCells show flag, r.ShowPrecomputedVisibilityCells and r.ShowRelevantPrecomputedVisibilityCells draw what
	 * PrimitiveOcclusion.PrecomputedVisibilityCells does.
	 */
	bool IsOverlayEnabled(const FEngineShowFlags& EngineShowFlags);

	/** The wireframes the view modes draw into the authoring overlay of the view, or null when there is nothing to draw. */
	const FElementDrawer* GetOverlayElementDrawer(const FSceneRendererBase& SceneRenderer, int32 ViewIndex);
}

