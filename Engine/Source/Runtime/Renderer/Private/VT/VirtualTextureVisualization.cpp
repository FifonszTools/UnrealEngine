// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VT/VirtualTextureVisualization.h"
#include "ShowFlags/VisualizeShowFlags.h"
#include "Visualization/RenderTargetViewModeCompositor.h"

#if UE_WITH_RENDER_VISUALIZATION

#include "Engine/Engine.h"
#include "GlobalShader.h"
#include "PixelShaderUtils.h"
#include "PostProcess/DisplayComposite.h"
#include "PostProcess/PostProcessEndpoints.h"
#include "RenderBroker.h"
#include "RenderGraphBuilder.h"
#include "SceneRendering.h"
#include "ScreenDebugCanvas.h"
#include "SystemTextures.h"
#include "VT/VirtualTextureFeedbackResource.h"
#include "VT/VirtualTextureVisualizationData.h"

#define LOCTEXT_NAMESPACE "VirtualTextureVisualization"

/** Draws the counts of VirtualTexture.Debug in color, transparent where there are none. */
class FVisualizeVirtualTexturePS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FVisualizeVirtualTexturePS);
	SHADER_USE_PARAMETER_STRUCT(FVisualizeVirtualTexturePS, FGlobalShader);

	static constexpr int32 MaxNumColors = 11;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D, SceneColorTexture)
		SHADER_PARAMETER_SAMPLER(SamplerState, SceneColorSampler)
		SHADER_PARAMETER(FVector4f, SceneColorUVScaleBias)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, DebugBuffer)
		SHADER_PARAMETER(FIntPoint, DebugViewSize)
		SHADER_PARAMETER(FIntPoint, DebugViewRectMin)
		SHADER_PARAMETER(FVector4f, OutputToViewUV)
		SHADER_PARAMETER(uint32, ViewMode)
		SHADER_PARAMETER_ARRAY(FLinearColor, Colors, [MaxNumColors])
		SHADER_PARAMETER(uint32, ColorCount)
		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("MAX_NUM_COLORS"), MaxNumColors);
		OutEnvironment.SetDefine(TEXT("VIEW_MODE_PENDING_MIPS"), uint32(EVirtualTextureVisualizationMode::PendingMips));
		OutEnvironment.SetDefine(TEXT("VIEW_MODE_STACK_COUNT"), uint32(EVirtualTextureVisualizationMode::StackCount));
	}
};

IMPLEMENT_GLOBAL_SHADER(FVisualizeVirtualTexturePS, "/Engine/Private/VisualizeVirtualTexture.usf", "MainPS", SF_Pixel);

namespace VirtualTexture
{
	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, TConstArrayView<FViewInfo> Views)
	{
		using namespace UE::Renderer::Requests;
		static const FText Description = INVTEXT(
			"Per pixel virtual texture sampling counts of the materials, at render resolution.\n"
			"Debug: StructuredBuffer<uint>, the pixel at (X, Y) of the view rect at index\n"
			"(Data.ViewRectMin.Y + Y) * Data.ViewSize.X + Data.ViewRectMin.X + X:\n"
			" bits 0-15: number of pending mips\n"
			" bits 16-31: number of virtual texture stacks sampled\n"
			"Only written in the VisualizeVirtualTexture view mode, which renders with the debug materials. Not in shipping builds.\n"
			"The buffer is shared by the view family's views, which can overlap in it.");

		const FEndpointOffer EndpointOffer{ .EndpointName = DebugEndpoint, .PrimaryOutput = DebugEndpointOutput, .Description = Description };

		// Resolved once a view has requests: resolving copies the debug region out of the feedback buffer.
		bool bIsResolved = false;
		FRDGBufferRef DebugBuffer = nullptr;

		for (const FViewInfo& View : Views)
		{
			FBroker& Broker = FBroker::Get(View);
			const TConstArrayView<const FRequest*> ViewRequests = Broker.Offer(View, EndpointOffer);
			if (ViewRequests.IsEmpty())
			{
				continue;
			}

			if (!bIsResolved)
			{
				DebugBuffer = ResolveExtendedDebugBuffer(GraphBuilder);
				bIsResolved = true;
			}

			FVirtualTextureDebugResponseData Data;
			Data.ViewSize = View.ViewRect.Size();
			Data.ViewRectMin = View.ViewRect.Min;

			for (const FRequest* Request : ViewRequests)
			{
				if (!DebugBuffer)
				{
					Broker.Fail(*Request, EResultCode::Unavailable, LOCTEXT("DebugUnavailable", "Requires the VisualizeVirtualTexture view mode, in a build that can compile debug materials on demand."));
					continue;
				}

				FResponseBuilder Response;
				// Not copied: the resolved buffer is a copy that nothing writes afterwards.
				Response.Buffers.Add({ .Name = DebugEndpointOutput, .Buffer = DebugBuffer, .Flags = EResourceExportFlags::None });
				Response.Data = FInstancedStruct::Make(Data);
				Broker.Respond(GraphBuilder, *Request, MoveTemp(Response));
			}
		}
	}
}

namespace VirtualTexture::ViewModes
{
	using namespace UE::Renderer::ViewModes;
	namespace PostProcess = UE::Renderer::PostProcess;
	namespace Requests = UE::Renderer::Requests;

	namespace
	{
		void AddLegendPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassRenderTarget& Output, const FText& ModeDesc, TConstArrayView<FLinearColor> Colors)
		{
			const FIntPoint OutputSize = Output.ViewRect.Size();

			AddDrawViewCanvasPass(GraphBuilder, RDG_EVENT_NAME("Legend"), View, Output, [ModeDesc, Colors, OutputSize](FScreenDebugCanvas& Canvas)
			{
				const FLinearColor TextColor(0.7f, 0.7f, 0.7f);

				int32 CoordX = 115;
				Canvas.DrawShadowedString(CoordX + 18, OutputSize.Y - 75, ModeDesc.ToString(), TextColor, FLinearColor::Black);

				for (int32 Index = 0; Index < Colors.Num(); ++Index)
				{
					const float PosY = OutputSize.Y - 25;
					Canvas.DrawTile(CoordX, PosY, 16, 16, FLinearColor::Black);
					Canvas.DrawTile(CoordX + 1, PosY + 1, 14, 14, Colors[Index]);
					Canvas.DrawShadowedString(CoordX + 18, PosY, FText::AsNumber(Index + 1).ToString(), TextColor, FLinearColor::Black);
					CoordX += 50;
				}
			});
		}

		class FVirtualTextureViewModeCompositor final : public IRenderTargetViewModeCompositor
		{
		public:
			virtual bool AddRequests(FSceneRenderer& Renderer) override
			{
				if (!Renderer.ViewFamily.EngineShowFlags.As<FVisualizeShowFlags>().VisualizeVirtualTexture)
				{
					return false;
				}

				bool bHasRequests = false;
				ViewRequests.SetNum(Renderer.Views.Num());
				for (int32 ViewIndex = 0; ViewIndex < Renderer.Views.Num(); ++ViewIndex)
				{
					const FViewInfo& View = Renderer.Views[ViewIndex];

					// Only the debug materials write the counts.
					if (!View.RequiresDebugMaterials())
					{
						continue;
					}

					FViewRequests& Requested = ViewRequests[ViewIndex];
					Requested.ModeName = GetVirtualTextureVisualizationData().GetActiveMode(View);
					Requested.Debug = AddViewRequest(Renderer, ViewIndex, DebugEndpoint);

					// The counts are drawn between the desaturated scene color and the authoring overlay.
					Requested.SceneColor = AddViewRequest(Renderer, ViewIndex, PostProcess::Endpoints::SceneColor);
					Requested.AuthoringOverlay = AddViewRequest(Renderer, ViewIndex, PostProcess::Endpoints::AuthoringOverlay);
					bHasRequests = true;
				}
				return bHasRequests;
			}

			virtual void Compose(FRDGBuilder& GraphBuilder, const FSceneRenderer& Renderer, int32 ViewIndex, const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding) const override
			{
				if (!ViewRequests.IsValidIndex(ViewIndex))
				{
					return;
				}

				const FViewRequests& Requested = ViewRequests[ViewIndex];
				const Requests::FPendingResponse* DebugResponse = GetResponse(Renderer, Requested.Debug);
				const FVirtualTextureDebugResponseData* Data = DebugResponse ? DebugResponse->Data.GetPtr<FVirtualTextureDebugResponseData>() : nullptr;
				if (!Data || DebugResponse->Buffers.IsEmpty())
				{
					return;
				}

				RDG_EVENT_SCOPE(GraphBuilder, "VirtualTextureVisualization");

				const FViewInfo& View = Renderer.Views[ViewIndex];
				const FScreenPassTexture SceneColor = GetTexture(GetResponse(Renderer, Requested.SceneColor));

				const TConstArrayView<FLinearColor> Colors = TConstArrayView<FLinearColor>(GEngine->ShaderComplexityColors).Left(FVisualizeVirtualTexturePS::MaxNumColors);

				// The output's view rect as presented, drawn at the output resolution, so each output pixel shows the count of the nearest
				// pixel, without filtering.
				const FIntPoint OverlaySize = Output.ViewRect.Size();
				const FBox2f CropUVRect = GetViewCropUVRect(View);
				const FRDGTextureDesc OverlayDesc = FRDGTextureDesc::Create2D(OverlaySize, PF_B8G8R8A8, FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_RenderTargetable);
				FRDGTextureRef Overlay = GraphBuilder.CreateTexture(OverlayDesc, TEXT("VirtualTexture.Visualization"));

				FVisualizeVirtualTexturePS::FParameters* PassParameters = GraphBuilder.AllocParameters<FVisualizeVirtualTexturePS::FParameters>();
				if (SceneColor.IsValid())
				{
					const FVector2f ExtentInverse(1.0f / SceneColor.Texture->Desc.Extent.X, 1.0f / SceneColor.Texture->Desc.Extent.Y);
					PassParameters->SceneColorTexture = SceneColor.Texture;
					PassParameters->SceneColorUVScaleBias = FVector4f(FVector2f(SceneColor.ViewRect.Size()) * ExtentInverse, FVector2f(SceneColor.ViewRect.Min) * ExtentInverse);
				}
				else
				{
					PassParameters->SceneColorTexture = GSystemTextures.GetWhiteDummy(GraphBuilder);
					PassParameters->SceneColorUVScaleBias = FVector4f(1.0f, 1.0f, 0.0f, 0.0f);
				}
				// Point sampled: bilinear taps at the view rect's edges would read neighboring views when magnified.
				PassParameters->SceneColorSampler = TStaticSamplerState<SF_Point, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
				PassParameters->DebugBuffer = GraphBuilder.CreateSRV(DebugResponse->Buffers[0].Buffer);
				PassParameters->DebugViewSize = Data->ViewSize;
				PassParameters->DebugViewRectMin = Data->ViewRectMin;
				PassParameters->OutputToViewUV = FVector4f(CropUVRect.GetSize() / FVector2f(OverlaySize), CropUVRect.Min);
				PassParameters->ViewMode = uint32(GetVirtualTextureVisualizationData().GetModeID(Requested.ModeName));
				for (int32 ColorIndex = 0; ColorIndex < Colors.Num(); ++ColorIndex)
				{
					PassParameters->Colors[ColorIndex] = Colors[ColorIndex];
				}
				if (Colors.IsEmpty())
				{
					PassParameters->Colors[0] = FLinearColor::Gray;
				}
				PassParameters->ColorCount = FMath::Max(Colors.Num(), 1);
				PassParameters->RenderTargets[0] = FRenderTargetBinding(Overlay, ERenderTargetLoadAction::ENoAction);

				TShaderMapRef<FVisualizeVirtualTexturePS> PixelShader(View.ShaderMap);
				FPixelShaderUtils::AddFullscreenPass(GraphBuilder, View.ShaderMap, RDG_EVENT_NAME("Colors"), PixelShader, PassParameters, FIntRect(FIntPoint::ZeroValue, OverlaySize));

				const FViewLayer Layers[] =
				{
					// The colors are display-referred, like the scene color they were drawn over.
					{ .Texture = FScreenPassTexture(Overlay), .Flags = EDisplayCompositeFlags::StraightAlpha | EDisplayCompositeFlags::SRGB, .bCroppedToOutput = true },
					{ .Texture = GetTexture(GetResponse(Renderer, Requested.AuthoringOverlay)) },
				};
				AddViewLayersPass(GraphBuilder, View, SceneColor, true, Layers, Output, OutputEncoding);

				AddLegendPass(GraphBuilder, View, Output, GetVirtualTextureVisualizationData().GetModeDisplayDesc(Requested.ModeName), Colors);
			}

		private:
			struct FViewRequests
			{
				FName ModeName;
				TSharedPtr<const Requests::FRequest> Debug;
				TSharedPtr<const Requests::FRequest> SceneColor;
				TSharedPtr<const Requests::FRequest> AuthoringOverlay;
			};

			/** Per view. */
			TArray<FViewRequests, TInlineAllocator<1>> ViewRequests;
		};
	}

	TUniquePtr<IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return MakeUnique<FVirtualTextureViewModeCompositor>();
	}
}

#undef LOCTEXT_NAMESPACE

#else // UE_WITH_RENDER_VISUALIZATION

namespace VirtualTexture
{
	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, TConstArrayView<FViewInfo> Views)
	{
	}
}

namespace VirtualTexture::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return nullptr;
	}
}

#endif // UE_WITH_RENDER_VISUALIZATION
