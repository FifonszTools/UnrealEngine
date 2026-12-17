// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SlateRHISceneDraw.h"

#include "Engine/Texture.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "Rendering/SlateRenderBatch.h"
#include "Slate3DRenderer.h"
#include "SlatePostProcessor.h"
#include "SlateRHIRenderer.h"
#include "SlateRHIRenderingPolicy.h"
#include "SlateRHIShaderResourceUtils.h"

namespace UE::SlateRHI
{
	namespace
	{
		/** Custom drawer, post-process and instanced batches would draw in element space, not through their item's projection. */
		bool DrawsThroughProjection(const FSlateRenderBatch& Batch)
		{
			return !Batch.CustomDrawer
				&& !Batch.InstanceData
				&& Batch.InstanceCount <= 0
				&& Batch.ShaderType != ESlateShader::PostProcess
				&& Batch.ShaderType != ESlateShader::Custom;
		}

		/**
		 * A virtual texture allocates its pages when first drawn, and a UI material's uniform expressions allocate its virtual textures when first evaluated,
		 * both of which the scene's virtual texture system forbids while it updates during the render.
		 */
		bool UsesVirtualTextures(const FSlateRenderBatch& Batch)
		{
			const UTexture* Texture = GetShaderResourceTextureObject(Batch.ShaderResource);
			return (Texture && Texture->IsCurrentlyVirtualTextured())
				|| (Batch.ShaderResource && Batch.ShaderResource->GetType() == ESlateShaderResource::Material && Batch.ShaderResource->RequiresVirtualTextureFeedback());
		}

		bool ItemsCoverBatches(TConstArrayView<FSceneDrawItem> Items, int32 NumBatches)
		{
			int32 PreviousBatchEnd = 0;
			for (const FSceneDrawItem& Item : Items)
			{
				if (Item.BatchEnd < PreviousBatchEnd)
				{
					return false;
				}
				PreviousBatchEnd = Item.BatchEnd;
			}
			return PreviousBatchEnd == NumBatches;
		}

		struct FBatchChain
		{
			bool bValid = false;
			bool bAnyClipped = false;
			bool bAnyStencilClipped = false;
		};

		/**
		 * Checks that every batch of the chain exists and reads only its own vertex and index data.
		 * Scene draws find each batch's item by walking the items along the chain, which only works when the chain visits batches in index order.
		 */
		FBatchChain WalkBatchChain(const FSceneDrawBatches& Batches, bool bSceneDraw)
		{
			const TCHAR* DrawName = bSceneDraw ? TEXT("Scene") : TEXT("Flat");
			FBatchChain Chain;
			int32 PreviousBatchIndex = INDEX_NONE;
			int32 NumVisited = 0;
			for (int32 BatchIndex = Batches.FirstBatchIndex; BatchIndex != INDEX_NONE; BatchIndex = Batches.Batches[BatchIndex].NextBatchIndex)
			{
				// Flat draws have no order to check, so the visit count is what catches a chain that loops
				const bool bInOrder = (bSceneDraw ? BatchIndex > PreviousBatchIndex : true) && ++NumVisited <= Batches.Batches.Num();
				if (!ensureMsgf(bInOrder && Batches.Batches.IsValidIndex(BatchIndex), TEXT("%s draw batch %d isn't a batch of the chain in its order"), DrawName, BatchIndex))
				{
					return {};
				}
				PreviousBatchIndex = BatchIndex;

				const FSlateRenderBatch& Batch = Batches.Batches[BatchIndex];
				const bool bVerticesInRange = Batch.VertexOffset >= 0 && Batch.NumVertices >= 0 && Batch.VertexOffset + Batch.NumVertices <= Batches.Vertices.Num();
				const bool bIndicesInRange = Batch.IndexOffset >= 0 && Batch.NumIndices >= 0 && Batch.IndexOffset + Batch.NumIndices <= Batches.Indices.Num();
				if (!ensureMsgf(bVerticesInRange && bIndicesInRange, TEXT("%s draw batch %d reads past the vertex or index data"), DrawName, BatchIndex))
				{
					return {};
				}

				// Not fatal: the rendering policy leaves out batches that fail CanSceneDrawBatch
				ensureMsgf(!bSceneDraw || DrawsThroughProjection(Batch), TEXT("Scene draws can't draw custom drawer, post-process, custom shader or instanced batches"));

				Chain.bAnyClipped |= Batch.ClippingState != nullptr;
				Chain.bAnyStencilClipped |= Batch.ClippingState && Batch.ClippingState->GetClippingMethod() == EClippingMethod::Stencil;
			}
			Chain.bValid = true;
			return Chain;
		}

		/**
		 * The caller keeps the data alive until the graph executes, so the uploads don't copy it.
		 * Batches without geometry, such as custom drawers, need no buffers.
		 */
		FSlateElementsBuffers UploadElementsBuffers(FRDGBuilder& GraphBuilder, const FSceneDrawBatches& Batches)
		{
			FSlateElementsBuffers ElementsBuffers;
			if (!Batches.Vertices.IsEmpty())
			{
				FRDGBufferDesc Desc;
				Desc.Usage = EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::Volatile;
				Desc.BytesPerElement = sizeof(FSlateVertex);
				Desc.NumElements = Batches.Vertices.Num();
				ElementsBuffers.VertexBuffer = GraphBuilder.CreateBuffer(Desc, TEXT("SlateSceneVertexBuffer"));
				GraphBuilder.QueueBufferUpload(ElementsBuffers.VertexBuffer, Batches.Vertices.GetData(), Batches.Vertices.NumBytes(), ERDGInitialDataFlags::NoCopy);
			}
			if (!Batches.Indices.IsEmpty())
			{
				FRDGBufferDesc Desc;
				Desc.Usage = EBufferUsageFlags::IndexBuffer | EBufferUsageFlags::Volatile;
				Desc.BytesPerElement = sizeof(SlateIndex);
				Desc.NumElements = Batches.Indices.Num();
				ElementsBuffers.IndexBuffer = GraphBuilder.CreateBuffer(Desc, TEXT("SlateSceneIndexBuffer"));
				GraphBuilder.QueueBufferUpload(ElementsBuffers.IndexBuffer, Batches.Indices.GetData(), Batches.Indices.NumBytes(), ERDGInitialDataFlags::NoCopy);
			}
			return ElementsBuffers;
		}

		/** Inputs both passes share. Slate clears the stencil before its first clip, so it is only created when a batch needs it. */
		FSlateDrawElementsPassInputs MakePassInputs(FRDGBuilder& GraphBuilder, FRDGTexture* Target, FIntPoint Size, bool bNeedsStencil,
			const FSceneDrawBatches& Batches, const FGameTime& Time, const TCHAR* StencilName)
		{
			FSlateDrawElementsPassInputs PassInputs;
			PassInputs.ElementsTexture = Target;
			PassInputs.ElementsLoadAction = ERenderTargetLoadAction::ELoad;
			PassInputs.ElementsBuffers = UploadElementsBuffers(GraphBuilder, Batches);
			PassInputs.StencilTexture = bNeedsStencil
				? GraphBuilder.CreateTexture(FRDGTextureDesc::Create2D(Size, PF_DepthStencil, FClearValueBinding::DepthZero, GetSlateTransientDepthStencilFlags()), StencilName)
				: nullptr;
			PassInputs.Time = Time;
			PassInputs.bAllowGammaCorrection = false;
			PassInputs.bAllowColorDeficiencyCorrection = false;
			return PassInputs;
		}

		void AddDrawElementsPass(FRDGBuilder& GraphBuilder, const ISlate3DRenderer& Renderer, const FSlateDrawElementsPassInputs& PassInputs, const FSceneDrawBatches& Batches)
		{
			// Every ISlate3DRenderer comes from FSlateRHIRendererModule::CreateSlate3DRenderer
			const FSlate3DRenderer& SlateRenderer = static_cast<const FSlate3DRenderer&>(Renderer);
			AddSlateDrawElementsPass(GraphBuilder, SlateRenderer.GetRenderingPolicy(), PassInputs, Batches.Batches, Batches.FirstBatchIndex);
		}
	}

	bool CanSceneDrawBatch(const FSlateRenderBatch& Batch)
	{
		return DrawsThroughProjection(Batch) && !UsesVirtualTextures(Batch);
	}

	void AddSceneDrawPass(FRDGBuilder& GraphBuilder, const ISlate3DRenderer& Renderer, const FSceneDrawInputs& Inputs, const FSceneDrawBatches& Batches)
	{
		check(IsInRenderingThread());

		if (!Inputs.ColorTexture || Batches.FirstBatchIndex == INDEX_NONE || Batches.Items.IsEmpty() || Batches.Vertices.IsEmpty() || Batches.Indices.IsEmpty())
		{
			return;
		}
		if (!ensureMsgf(ItemsCoverBatches(Batches.Items, Batches.Batches.Num()), TEXT("Scene draw items must cover consecutive batch ranges, ending at the last batch")))
		{
			return;
		}
		const FBatchChain Chain = WalkBatchChain(Batches, /*bSceneDraw*/ true);
		if (!Chain.bValid)
		{
			return;
		}

		// Items write only inside the target, and the rendering policy leaves out the batches of an item left empty
		const FIntRect TargetRect(FIntPoint::ZeroValue, Inputs.ColorTexture->Desc.Extent);
		TArray<FSceneDrawItem, FRDGArrayAllocator>& Items = *GraphBuilder.AllocObject<TArray<FSceneDrawItem, FRDGArrayAllocator>>(Batches.Items);
		for (FSceneDrawItem& Item : Items)
		{
			Item.ScissorRect.Clip(TargetRect);
		}

		RDG_EVENT_SCOPE(GraphBuilder, "SlateSceneDraw");

		// Projected into a 3D view, every clip zone is a stencil quad
		FSlateDrawElementsPassInputs PassInputs = MakePassInputs(GraphBuilder, Inputs.ColorTexture, TargetRect.Size(), Chain.bAnyClipped, Batches, Inputs.Time, TEXT("SlateSceneDrawStencil"));
		PassInputs.ElementsMatrix = Items[0].ElementsMatrix;
		PassInputs.SceneItems = Items;
		// The items draw every frame, so a material batch whose shader code is still loading only misses the frames until it is ready
		PassInputs.bAllowSkipDrawWhileShadersLoad = true;

		AddDrawElementsPass(GraphBuilder, Renderer, PassInputs, Batches);
	}

	void AddFlatDrawPass(FRDGBuilder& GraphBuilder, const ISlate3DRenderer& Renderer, const FFlatDrawInputs& Inputs, const FSceneDrawBatches& Batches)
	{
		check(IsInRenderingThread());

		const FIntPoint Size = Inputs.TargetRect.Size();
		if (!Inputs.ColorTexture || Size.X <= 0 || Size.Y <= 0)
		{
			return;
		}

		// The copy into the target would write past its edges
		const FIntRect ColorRect(FIntPoint::ZeroValue, Inputs.ColorTexture->Desc.Extent);
		const bool bInsideColor = ColorRect.Contains(Inputs.TargetRect.Min) && Inputs.TargetRect.Max.X <= ColorRect.Max.X && Inputs.TargetRect.Max.Y <= ColorRect.Max.Y;
		if (!ensureMsgf(bInsideColor, TEXT("Flat draw rect (%d,%d)-(%d,%d) isn't inside its %dx%d target"),
			Inputs.TargetRect.Min.X, Inputs.TargetRect.Min.Y, Inputs.TargetRect.Max.X, Inputs.TargetRect.Max.Y, ColorRect.Max.X, ColorRect.Max.Y))
		{
			return;
		}
		const FBatchChain Chain = WalkBatchChain(Batches, /*bSceneDraw*/ false);
		if (!Chain.bValid)
		{
			return;
		}

		RDG_EVENT_SCOPE(GraphBuilder, "SlateFlatDraw %dx%d", Size.X, Size.Y);

		// A target of the rect's own size, so content past the rect is cut off and post-processing clamps at its edges, as in a widget render target
		const FRDGTextureDesc& ColorDesc = Inputs.ColorTexture->Desc;
		const ETextureCreateFlags TargetFlags = ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | (ColorDesc.Flags & ETextureCreateFlags::SRGB);
		FRDGTexture* Target = GraphBuilder.CreateTexture(FRDGTextureDesc::Create2D(Size, ColorDesc.Format, FClearValueBinding::Transparent, TargetFlags), TEXT("SlateFlatDrawTarget"));

		// Cleared first, as UWidgetComponent clears its render target, since a background blur can read the target before anything has drawn into it
		AddClearRenderTargetPass(GraphBuilder, Target, FLinearColor::Transparent);

		if (Batches.FirstBatchIndex != INDEX_NONE)
		{
			FSlateDrawElementsPassInputs PassInputs = MakePassInputs(GraphBuilder, Target, Size, Chain.bAnyStencilClipped, Batches, Inputs.Time, TEXT("SlateFlatDrawStencil"));
			PassInputs.ElementsMatrix = FMatrix44f(CreateSlateProjectionMatrix(Size.X, Size.Y));
			PassInputs.MaterialViewRect = Inputs.MaterialViewRect;
			// The target is kept across frames, so this waits for a material batch's shader code rather than drop the batch.
			// A batch whose pipeline state is still compiling (bSkipSlateMaterialDrawOnPSOStillCompiling) is dropped until the widget paints again,
			// as it is from a widget render target.
			PassInputs.bAllowSkipDrawWhileShadersLoad = false;

			AddDrawElementsPass(GraphBuilder, Renderer, PassInputs, Batches);
		}

		FRHICopyTextureInfo CopyInfo;
		CopyInfo.Size = FIntVector(Size.X, Size.Y, 1);
		CopyInfo.DestPosition = FIntVector(Inputs.TargetRect.Min.X, Inputs.TargetRect.Min.Y, 0);
		AddCopyTexturePass(GraphBuilder, Target, Inputs.ColorTexture, CopyInfo);
	}
}
