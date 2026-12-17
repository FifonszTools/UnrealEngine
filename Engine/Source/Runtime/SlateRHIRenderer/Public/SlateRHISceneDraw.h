// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "GameTime.h"
#include "Math/IntRect.h"
#include "Math/Matrix.h"
#include "RenderGraphFwd.h"
#include "Rendering/RenderingCommon.h"

class FSlateRenderBatch;
class ISlate3DRenderer;

namespace UE::SlateRHI
{
	/** One group of consecutive batches in a scene draw, typically one widget, drawn with its own projection into its own rect. */
	struct FSceneDrawItem
	{
		/** One past the item's last index in FSceneDrawBatches::Batches. Items cover consecutive ranges in batch order, starting at the first batch. */
		int32 BatchEnd = 0;

		/** Element (Slate pixel) space to clip space, for the item's batches and clip zones. */
		FMatrix44f ElementsMatrix = FMatrix44f::Identity;

		/** The only pixels of the color target the item writes, clip zones included. Clamped to the target; an item left empty draws nothing. */
		FIntRect ScissorRect;

		/**
		 * The pixels of the color target the item's UI materials see as their view,
		 * so screen-space nodes (ScreenPosition, PixelPosition, ViewSize) measure the item instead of the whole target.
		 * Empty keeps the whole target as their view.
		 * Either way the view projects with the item's ElementsMatrix.
		 */
		FIntRect MaterialViewRect;
	};

	/** Slate render batches, the vertex and index data they index (with the layout FSlateBatchData gives final batches), and the items they make up. */
	struct FSceneDrawBatches
	{
		TConstArrayView<FSlateRenderBatch> Batches;
		int32 FirstBatchIndex = INDEX_NONE;
		TConstArrayView<FSlateVertex> Vertices;
		TConstArrayView<SlateIndex> Indices;
		TConstArrayView<FSceneDrawItem> Items;
	};

	struct FSceneDrawInputs
	{
		/** Color target. Batches blend into it with Slate's own blend states. */
		FRDGTexture* ColorTexture = nullptr;

		/** Time the batches' materials see. */
		FGameTime Time;
	};

	struct FFlatDrawInputs
	{
		/** Color target, of which the batches only write TargetRect. */
		FRDGTexture* ColorTexture = nullptr;

		/** Where the batches' element space lands, one element pixel per texel, with its origin at the rect's top left. */
		FIntRect TargetRect;

		/**
		 * The element-space pixels the batches' UI materials see as their view,
		 * so screen-space nodes the pixel shader evaluates (ScreenPosition, PixelPosition, ViewSize) measure that rect instead of all of TargetRect.
		 * It may reach past TargetRect, as when the rect holds only part of a widget. A rect with no area keeps TargetRect as their view.
		 */
		FIntRect MaterialViewRect;

		/** Time the batches' materials see. */
		FGameTime Time;
	};

	/**
	 * Whether a scene draw can draw the batch.
	 * Custom drawer, post-process, custom shader and instanced batches only draw in element space, and virtual texture batches only outside a scene's render (AddFlatDrawPass).
	 */
	SLATERHIRENDERER_API bool CanSceneDrawBatch(const FSlateRenderBatch& Batch);

	/**
	 * Draws Slate render batches projected into a 3D view, with Slate's own element and material shaders, gamma correction off.
	 * Every clip zone is a stencil quad projected through its item's matrix; of a zone crossing the eye plane, the part in front of it clips.
	 * The stencil is a transient target, created only when a batch is clipped.
	 * All batches share one vertex and index upload and as few passes as clipping allows.
	 * A batch that fails CanSceneDrawBatch is left out, with an ensure unless only its virtual textures stop it. The batch chain must visit batches in index order.
	 * Renderer must come from ISlateRHIRendererModule::CreateSlate3DRenderer, since the pass draws with that implementation's rendering policy.
	 * Call on the render thread; the batch data must outlive the graph's execution.
	 */
	SLATERHIRENDERER_API void AddSceneDrawPass(FRDGBuilder& GraphBuilder, const ISlate3DRenderer& Renderer, const FSceneDrawInputs& Inputs, const FSceneDrawBatches& Batches);

	/**
	 * Draws Slate render batches flat, in element space, as FSlate3DRenderer draws a widget render target, into a rect of a shared target.
	 * Every kind of batch draws, custom drawers, post-process and instancing included, and the rect bounds them as a render target's edges do.
	 * The rect is cleared first. The batches' Items aren't used. A rect that isn't inside ColorTexture draws nothing, with an ensure.
	 * Renderer must come from ISlateRHIRendererModule::CreateSlate3DRenderer, as for AddSceneDrawPass.
	 * Call on the render thread; the batch data, and the custom drawers and instance buffers it points at, must outlive the graph's execution.
	 */
	SLATERHIRENDERER_API void AddFlatDrawPass(FRDGBuilder& GraphBuilder, const ISlate3DRenderer& Renderer, const FFlatDrawInputs& Inputs, const FSceneDrawBatches& Batches);
}
