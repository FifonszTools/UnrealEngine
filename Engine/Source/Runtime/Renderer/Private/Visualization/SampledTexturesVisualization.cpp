// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SampledTexturesVisualization.h"
#include "DebugViewModeVisualizationInternal.h"

#if UE_WITH_RENDER_VISUALIZATION && WITH_DEBUG_VIEW_MODES

#include "Engine/Texture.h"
#include "Engine/TextureStreamingTypes.h"
#include "Materials/MaterialRenderProxy.h"
#include "MaterialShared.h"
#include "Misc/ScopeLock.h"
#include "RenderGraphUtils.h"
#include "SceneRendering.h"

namespace UE::Renderer::DebugViewModes::SampledTextures
{
	using Private::FEndpointMode;

	int32 RegisterMaterial(const FSceneViewFamily& ViewFamily, const FMaterialRenderProxy& MaterialRenderProxy, const FMaterial& Material)
	{
		FMaterialRegistry* MaterialRegistry = FindMaterialRegistry(ViewFamily);
		return MaterialRegistry ? MaterialRegistry->Register(MaterialRenderProxy, Material) : INDEX_NONE;
	}

	namespace
	{
		/** The pixel DVSM_SampledTextures picks, in the view family's texture. */
		FIntPoint GetPickPosition(const FViewInfo& View, const FInstancedStruct& Parameters)
		{
			const FSampledTexturesParameters* SampledTexturesParameters = Parameters.GetPtr<FSampledTexturesParameters>();
			const FIntPoint PickPosition = SampledTexturesParameters ? SampledTexturesParameters->PickPosition : FIntPoint(-1, -1);
			if (PickPosition.X < 0 || PickPosition.Y < 0)
			{
				return View.ViewRect.Min + View.ViewRect.Size() / 2;
			}
			return View.ViewRect.Min + PickPosition.ComponentMin(View.ViewRect.Size() - 1);
		}
	}

	TConstArrayView<FEndpointMode> GetEndpointModes()
	{
		static const FEndpointMode EndpointModes[] =
		{
			{
				.Mode = DVSM_SampledTextures,
				.Endpoint = SampledTexturesEndpoint,
				.Output = ColorEndpointOutput,
				.Description = INVTEXT(
					"The materials as drawn, and which of its textures the material of the nearest draw at a picked pixel samples there.\n"
					"Parameters: FSampledTexturesParameters. PickPosition, relative to the view rect; negative (default) picks the view's center.\n"
					"Color: RGBA16F at render resolution:\n"
					" RGB: linear base color + emissive of the material, times 0.7 + 0.3 x |N.V|\n"
					" A: unspecified\n"
					"Feedback: structured buffer of 10 uint32, of the nearest draw at the picked pixel, all 0 where nothing is drawn:\n"
					" [0]: device Z (asuint), reverse-Z\n"
					" [1]: index + 1 in the data's Materials\n"
					" [2..9]: 256-bit mask: bit N set if the material sampled its texture N, see FSampledTexturesTexture::Register\n"
					"Data: FSampledTexturesResponseData, the materials drawn and their textures, the picked pixel and the GPU that drew it.\n"
					"Not Nanite geometry, which is black and hides the draws behind it from the pick.\n"
					"Not with ray traced overlays or mobile multi-view, not for the secondary view of instanced stereo, not in shipping builds."),
			},
		};
		return EndpointModes;
	}

	int32 FMaterialRegistry::Register(const FMaterialRenderProxy& MaterialRenderProxy, const FMaterial& Material)
	{
		UE::TScopeLock Lock(Mutex);

		// Per render, so a material at the address of a destroyed one can't pick up its entry.
		if (const int32* Existing = MaterialIndices.Find(&Material))
		{
			return *Existing;
		}

		FSampledTexturesMaterial& Entry = Materials.AddDefaulted_GetRef();
		Entry.MaterialName = FName(*Material.GetFriendlyName());

		const FMaterialRenderContext MaterialContext(&MaterialRenderProxy, Material, false);
		const FMaterialUniformView UniformExpressions = Material.GetUniforms();
		for (EMaterialTextureParameterType TextureType : { EMaterialTextureParameterType::Standard2D, EMaterialTextureParameterType::Virtual })
		{
			for (int32 ParameterIndex = 0; ParameterIndex < UniformExpressions.GetNumTextures(TextureType); ++ParameterIndex)
			{
				const FMaterialTextureParameterInfo& Parameter = UniformExpressions.GetTextureParameter(TextureType, ParameterIndex);
				if (Parameter.TextureIndex < 0 || Parameter.TextureIndex >= TEXSTREAM_MAX_NUM_TEXTURES_PER_MATERIAL)
				{
					continue;
				}

				const UTexture* Texture = nullptr;
				UniformExpressions.GetTextureValue(TextureType, ParameterIndex, MaterialContext, Material, Texture);
				if (Texture)
				{
					// The index the material shader passes to StoreTexCoordScale.
					Entry.Textures.Add({ .Texture = const_cast<UTexture*>(Texture), .Register = Parameter.TextureIndex });
				}
			}
		}

		const int32 Index = Materials.Num() - 1;
		MaterialIndices.Add(&Material, Index);
		return Index;
	}

	FSampledTexturesResponseData FMaterialRegistry::GetResponseData(FIntPoint PickPosition)
	{
		UE::TScopeLock Lock(Mutex);
		return { .Materials = Materials, .PickPosition = PickPosition };
	}

	void AddPassOutputs(FRDGBuilder& GraphBuilder, TConstArrayView<FViewInfo> Views, const FInstancedStruct& Parameters, Private::FDebugViewPassOutputs& Outputs)
	{
		const FRDGBufferDesc FeedbackDesc = FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), UE::DebugViewModes::SampledTextures::FeedbackNumWords);
		for (const FViewInfo& View : Views)
		{
			FSampledTexturesPick& Pick = Outputs.SampledTexturesPicks.AddDefaulted_GetRef();
			Pick.Feedback = GraphBuilder.CreateBuffer(FeedbackDesc, TEXT("MetaPass.SampledTexturesFeedback"));
			Pick.PickPosition = GetPickPosition(View, Parameters);
			AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(Pick.Feedback), 0u);
		}
	}

	void AddResponseOutputs(Requests::FResponseBuilder& Response, const FViewInfo& View, const FSampledTexturesPick& Pick, FMaterialRegistry& MaterialRegistry)
	{
		Response.Buffers.Add({ .Name = SampledTexturesFeedbackEndpointOutput, .Buffer = Pick.Feedback, .Flags = Requests::EResourceExportFlags::None });
		FSampledTexturesResponseData Data = MaterialRegistry.GetResponseData(Pick.PickPosition - View.ViewRect.Min);
		Data.GPUIndex = View.GPUMask.GetFirstIndex();
		Response.Data = FInstancedStruct::Make(MoveTemp(Data));
	}

	void Compose(FRDGBuilder& GraphBuilder, const FSceneRenderer& Renderer, int32 ViewIndex, const FEndpointMode& EndpointMode,
		const FScreenPassTexture& DebugView, const FScreenPassTexture& AuthoringOverlay, const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding)
	{
		// The picked textures are drawn by the engine's debug drawer, from the response.
		Private::AddColorLayersPass(GraphBuilder, Renderer.Views[ViewIndex], DebugView, AuthoringOverlay, Output, OutputEncoding);
	}
}

#else // UE_WITH_RENDER_VISUALIZATION && WITH_DEBUG_VIEW_MODES

namespace UE::Renderer::DebugViewModes::SampledTextures
{
	int32 RegisterMaterial(const FSceneViewFamily& ViewFamily, const FMaterialRenderProxy& MaterialRenderProxy, const FMaterial& Material)
	{
		return INDEX_NONE;
	}
}

#endif // UE_WITH_RENDER_VISUALIZATION && WITH_DEBUG_VIEW_MODES