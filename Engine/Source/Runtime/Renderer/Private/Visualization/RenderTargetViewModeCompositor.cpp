// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RenderTargetViewModeCompositor.h"
#include "ShowFlags/DebugShowFlags.h"
#include "ShowFlags/EditorShowFlags.h"
#include "AmbientLightingVolumeVisualization.h"
#include "CanvasTypes.h"
#include "ColorScopesVisualization.h"
#include "CSMDepthBuffersVisualization.h"
#include "CSMOverlayVisualization.h"
#include "DebugViewModeVisualization.h"
#include "DepthOfFieldVisualization.h"
#include "DistanceFieldVisualization.h"
#include "GBufferHintsVisualization.h"
#include "GlobalShader.h"
#include "HDRVisualization.h"
#include "IESAtlasVisualization.h"
#include "IlluminanceMeterVisualization.h"
#include "LightFunctionAtlasVisualization.h"
#include "LocalExposureVisualization.h"
#include "LocalFogVolumeVisualization.h"
#include "LogRenderer.h"
#include "MotionVectorsVisualization.h"
#include "PixelShaderUtils.h"
#include "PostProcess/DisplayComposite.h"
#include "PostProcessStackVisualization.h"
#include "RectLightAtlasVisualization.h"
#include "RenderGraphBuilder.h"
#include "SceneRendering.h"
#include "ShadingModelVisualization.h"
#include "SkyAtmosphereVisualization.h"
#include "SparseVolumeTextureStreamingVisualization.h"
#include "StationaryLightOverlapVisualization.h"
#include "SubsurfaceVisualization.h"
#include "TemporalUpscalerVisualization.h"
#include "ToonProfileVisualization.h"
#include "VirtualShadowMaps/VirtualShadowMapVisualization.h"
#include "VisualizeTexture.h"
#include "VT/VirtualTextureVisualization.h"

class FDesaturatePS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FDesaturatePS);
	SHADER_USE_PARAMETER_STRUCT(FDesaturatePS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D, InputTexture)
		SHADER_PARAMETER_SAMPLER(SamplerState, InputSampler)
		SHADER_PARAMETER(FScreenTransform, SvPositionToInputTextureUV)
		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()
};
IMPLEMENT_GLOBAL_SHADER(FDesaturatePS, "/Engine/Private/Desaturate.usf", "DesaturatePS", SF_Pixel);

namespace UE::Renderer::ViewModes
{
	namespace
	{
		TSharedRef<Requests::FRequest> MakeViewRequest(const FSceneRenderer& Renderer, int32 ViewIndex, FName Endpoint, FInstancedStruct&& Parameters)
		{
			TSharedRef<Requests::FRequest> Request = MakeShared<Requests::FRequest>();
			Request->Endpoint = Endpoint;
			Request->Parameters = MoveTemp(Parameters);
			Request->Context = Renderer.ViewFamily.RenderContext;
			Request->ViewIndex = ViewIndex;
			Request->AcceptedAccess = ERenderEndpointAccess::Internal;
			Request->CreateDefaultResponsePool(0);
			return Request;
		}
	}

	FIntRect GetOutputRect(const FViewInfo& View)
	{
		// See FScreenPassRenderTarget::CreateViewFamilyOutput
		return View.PrimaryScreenPercentageMethod == EPrimaryScreenPercentageMethod::RawOutput ? View.ViewRect : View.UnscaledViewRect;
	}

	FIntRect GetUncroppedViewRect(const FViewInfo& View, const FIntRect& Rect)
	{
		// See the SecondaryToOutput stage of AddUpscalePass, which stretches the crop rect of the view over the output.
		const FIntPoint ViewSize = View.GetSecondaryViewRectSize();
		const FIntRect CropRect = View.GetSecondaryViewCropRect();
		if (!IsSecondaryViewCropApplied(View) || CropRect == FIntRect(FIntPoint::ZeroValue, ViewSize) || CropRect.Area() <= 0)
		{
			return Rect;
		}

		const FVector2f Scale = FVector2f(Rect.Size()) / FVector2f(CropRect.Size());
		const FVector2f Min = FVector2f(Rect.Min) - FVector2f(CropRect.Min) * Scale;
		const FVector2f Max = Min + FVector2f(ViewSize) * Scale;
		return FIntRect(FMath::RoundToInt(Min.X), FMath::RoundToInt(Min.Y), FMath::RoundToInt(Max.X), FMath::RoundToInt(Max.Y));
	}

	FBox2f GetViewCropUVRect(const FViewInfo& View)
	{
		const FIntPoint ViewSize = View.GetSecondaryViewRectSize();
		const FIntRect CropRect = View.GetSecondaryViewCropRect();
		if (!IsSecondaryViewCropApplied(View) || CropRect.Area() <= 0 || ViewSize.X <= 0 || ViewSize.Y <= 0)
		{
			return FBox2f(FVector2f::ZeroVector, FVector2f::UnitVector);
		}
		return FBox2f(FVector2f(CropRect.Min) / FVector2f(ViewSize), FVector2f(CropRect.Max) / FVector2f(ViewSize));
	}

	TSharedRef<const Requests::FRequest> AddViewRequest(FSceneRenderer& Renderer, int32 ViewIndex, FName Endpoint, float Scale, FInstancedStruct Parameters)
	{
		TSharedRef<Requests::FRequest> Request = MakeViewRequest(Renderer, ViewIndex, Endpoint, MoveTemp(Parameters));
		if (Scale != 1.0f)
		{
			Request->OutputTransforms.Add(NAME_None, Requests::FOutputTransform{ .MaxScale = Scale });
		}
		Renderer.RenderBroker->AddRequest(Request);
		return Request;
	}

	TSharedRef<const Requests::FRequest> AddViewRequest(FSceneRenderer& Renderer, int32 ViewIndex, FName Endpoint, const Requests::FOutputTransform& DefaultOutputTransform,
		FInstancedStruct Parameters)
	{
		TSharedRef<Requests::FRequest> Request = MakeViewRequest(Renderer, ViewIndex, Endpoint, MoveTemp(Parameters));
		Request->DefaultOutputTransform = DefaultOutputTransform;
		Renderer.RenderBroker->AddRequest(Request);
		return Request;
	}

	namespace
	{
		// Limited responses hold the outputs of another request, e.g. a client's crop of the endpoint.
		bool IsServed(const Requests::FPendingResponse& Response)
		{
			return !Requests::IsError(Response.ResultCode) && Response.ResultCode != Requests::EResultCode::Limited;
		}
	}

	const Requests::FPendingResponse* GetResponse(const FSceneRenderer& Renderer, const TSharedPtr<const Requests::FRequest>& Request)
	{
		if (!Request)
		{
			return nullptr;
		}

		const Requests::FPendingResponse* Response = Renderer.RenderBroker->GetPendingResponse(*Request);
		return Response && IsServed(*Response) ? Response : nullptr;
	}

	FString GetResponseFailure(const FSceneRenderer& Renderer, const TSharedPtr<const Requests::FRequest>& Request)
	{
		if (!Request)
		{
			return FString();
		}

		const Requests::FPendingResponse* Response = Renderer.RenderBroker->GetPendingResponse(*Request);
		FString Reason;
		if (!Response)
		{
			// Requests still pending once the render is done weren't offered.
			Reason = TEXT("This render doesn't offer the endpoint.");
		}
		else if (IsServed(*Response))
		{
			return FString();
		}
		else
		{
			Reason = Response->Reason.IsEmpty()
				? StaticEnum<ERenderRequestResult>()->GetNameStringByValue(int64(Response->ResultCode))
				: Response->Reason.ToString();
		}
		return FString::Printf(TEXT("%s: %s"), *Request->Endpoint.ToString(), *Reason);
	}

	FScreenPassTexture GetTexture(const Requests::FPendingResponse* Response)
	{
		if (!Response || Response->Textures.IsEmpty())
		{
			return FScreenPassTexture();
		}

		const Requests::FPendingResponseTexture& Texture = Response->Textures[0];
		return FScreenPassTexture(Texture.Texture, Texture.Transform.Viewport);
	}

	FScreenPassTexture GetTexture(const Requests::FPendingResponse* Response, FName Output)
	{
		const Requests::FPendingResponseTexture* Texture = Response ? Response->Textures.FindByPredicate([Output](const Requests::FPendingResponseTexture& Candidate)
		{
			return Candidate.Name == Output;
		}) : nullptr;
		return Texture ? FScreenPassTexture(Texture->Texture, Texture->Transform.Viewport) : FScreenPassTexture();
	}

	FRDGBufferRef GetBuffer(const Requests::FPendingResponse* Response, FName Output)
	{
		const Requests::FPendingResponseBuffer* Buffer = Response ? Response->Buffers.FindByPredicate([Output](const Requests::FPendingResponseBuffer& Candidate)
		{
			return Candidate.Name == Output;
		}) : nullptr;
		return Buffer ? Buffer->Buffer : nullptr;
	}

	void AddDesaturatePass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassTexture& Input, const FScreenPassRenderTarget& Output)
	{
		TShaderMapRef<FDesaturatePS> PixelShader(View.ShaderMap);

		// Input is mapped to the uncropped rect, of which only Output's view rect is drawn.
		const FScreenPassTextureViewport DestViewport(Output.Texture, GetUncroppedViewRect(View, Output.ViewRect));
		FDesaturatePS::FParameters* Parameters = GraphBuilder.AllocParameters<FDesaturatePS::FParameters>();
		Parameters->InputTexture = Input.Texture;
		Parameters->InputSampler = TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
		Parameters->SvPositionToInputTextureUV =
			FScreenTransform::ChangeTextureBasisFromTo(DestViewport, FScreenTransform::ETextureBasis::TexelPosition, FScreenTransform::ETextureBasis::ViewportUV) *
			FScreenTransform::ChangeTextureBasisFromTo(FScreenPassTextureViewport(Input), FScreenTransform::ETextureBasis::ViewportUV, FScreenTransform::ETextureBasis::TextureUV);
		Parameters->RenderTargets[0] = Output.GetRenderTargetBinding();
		FPixelShaderUtils::AddFullscreenPass(GraphBuilder, View.ShaderMap, RDG_EVENT_NAME("Desaturate"), PixelShader, Parameters, Output.ViewRect);
	}

	void AddClippedDisplayCompositePass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassTexture& Source, const FIntRect& DestRect,
		const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding, EDisplayCompositeFlags Flags, float PreExposure)
	{
		FIntRect ClippedRect = DestRect;
		ClippedRect.Clip(Output.ViewRect);
		// IsEmpty only checks for zero width and height.
		if (Source.ViewRect.Area() <= 0 || DestRect.Area() <= 0 || ClippedRect.Area() <= 0)
		{
			return;
		}

		FScreenPassRenderTarget ClippedOutput = Output;
		ClippedOutput.ViewRect = ClippedRect;
		ClippedOutput.LoadAction = ERenderTargetLoadAction::ELoad;
		// Source stays mapped to the whole DestRect: only the clipped part of it is drawn.
		AddDisplayCompositePass(GraphBuilder, View, Source, ClippedOutput, OutputEncoding, Flags, DestRect, FScreenPassTexture(), PreExposure);
	}

	EDisplayCompositeFlags GetDisplayCompositeFlags(EDisplayColorEncoding Encoding)
	{
		return Encoding == EDisplayColorEncoding::Linear ? EDisplayCompositeFlags::None
			: Encoding == EDisplayColorEncoding::DisplayGamma ? EDisplayCompositeFlags::DisplayGamma
			: EDisplayCompositeFlags::OutputDevice;
	}

	void AddDrawDisplayTexturePass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassTexture& Source, EDisplayColorEncoding SourceEncoding,
		const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding)
	{
		// A copy is exact, but can't filter.
		const FIntRect DestRect = GetUncroppedViewRect(View, Output.ViewRect);
		if (SourceEncoding == OutputEncoding && DestRect == Output.ViewRect && Source.ViewRect.Size() == Output.ViewRect.Size())
		{
			AddDrawTexturePass(GraphBuilder, View, Source, Output);
		}
		else
		{
			AddDisplayCompositePass(GraphBuilder, View, Source, Output, OutputEncoding, EDisplayCompositeFlags::Opaque | GetDisplayCompositeFlags(SourceEncoding), DestRect);
		}
	}

	void AddViewLayersPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassTexture& SceneColor, bool bDesaturateSceneColor,
		TConstArrayView<FViewLayer> Layers, const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding)
	{
		const bool bHasLayer = Layers.ContainsByPredicate([](const FViewLayer& Layer) { return Layer.Texture.IsValid(); });
		if (!bHasLayer || Output.ViewRect.Area() <= 0)
		{
			return;
		}

		// The layers are blended in Output's view rect moved to the origin, in Output's format.
		const FIntRect LayerRect(FIntPoint::ZeroValue, Output.ViewRect.Size());
		const FIntRect UncroppedRect = GetUncroppedViewRect(View, LayerRect);
		const FRDGTextureDesc LayerDesc = FRDGTextureDesc::Create2D(LayerRect.Size(), Output.Texture->Desc.Format, FClearValueBinding::None,
			TexCreate_ShaderResource | TexCreate_RenderTargetable | (Output.Texture->Desc.Flags & TexCreate_SRGB));
		const auto CreateLayerTarget = [&GraphBuilder, &LayerDesc, &LayerRect]()
		{
			return FScreenPassRenderTarget(GraphBuilder.CreateTexture(LayerDesc, TEXT("ViewLayers")), LayerRect, ERenderTargetLoadAction::ENoAction);
		};

		FScreenPassTexture Composite;
		if (SceneColor.IsValid())
		{
			// Scene color that maps to the layers texel for texel is composited over as is.
			if (!bDesaturateSceneColor && UncroppedRect == LayerRect && SceneColor.ViewRect.Size() == LayerRect.Size())
			{
				Composite = SceneColor;
			}
			else
			{
				const FScreenPassRenderTarget Background = CreateLayerTarget();
				if (bDesaturateSceneColor)
				{
					AddDesaturatePass(GraphBuilder, View, SceneColor, Background);
				}
				else
				{
					AddDrawDisplayTexturePass(GraphBuilder, View, SceneColor, OutputEncoding, Background, OutputEncoding);
				}
				Composite = Background;
			}
		}

		for (const FViewLayer& Layer : Layers)
		{
			if (Layer.Texture.IsValid())
			{
				const FScreenPassRenderTarget LayerOutput = CreateLayerTarget();
				AddDisplayCompositePass(GraphBuilder, View, Layer.Texture, LayerOutput, OutputEncoding, Layer.Flags, Layer.bCroppedToOutput ? LayerRect : UncroppedRect, Composite);
				Composite = LayerOutput;
			}
		}

		AddDrawTexturePass(GraphBuilder, View, Composite, Output);
	}

	void AddDrawViewCanvasPass(FRDGBuilder& GraphBuilder, FRDGEventName&& PassName, const FViewInfo& View, const FScreenPassRenderTarget& Output,
		TFunction<void(FCanvas&)> Function)
	{
		AddDrawCanvasPass(GraphBuilder, MoveTemp(PassName), View, Output, [Function = MoveTemp(Function)](FCanvas& Canvas)
		{
			Canvas.SetBaseTransform(FCanvas::CalcBaseTransform2D(Canvas.GetViewRect().Width(), Canvas.GetViewRect().Height()));
			Function(Canvas);
		});
	}

	FRenderTargetViewModeCompositor::FViewOutput* FRenderTargetViewModeCompositor::FindViewOutput(const FViewInfo& View)
	{
		check(View.Family && View.Family->bIsViewFamilyInfo);
		const FSceneRenderer& Renderer = *static_cast<const FSceneRenderer*>(View.Family->GetSceneRenderer());
		if (!Renderer.ViewModeCompositor)
		{
			return nullptr;
		}
		const int32 ViewIndex = UE_PTRDIFF_TO_INT32(&View - Renderer.Views.GetData());
		TArray<FViewOutput, TInlineAllocator<1>>& ViewOutputs = Renderer.ViewModeCompositor->ViewOutputs;
		return ViewOutputs.IsValidIndex(ViewIndex) ? &ViewOutputs[ViewIndex] : nullptr;
	}

	void SetPostProcessingOutput(const FViewInfo& View, EDisplayColorEncoding Encoding, bool bSecondaryUpscale)
	{
		if (FRenderTargetViewModeCompositor::FViewOutput* ViewOutput = FRenderTargetViewModeCompositor::FindViewOutput(View))
		{
			ViewOutput->Encoding = Encoding;
			ViewOutput->bSecondaryUpscale = bSecondaryUpscale;
		}
	}

	bool IsSecondaryViewCropApplied(const FViewInfo& View)
	{
		const FRenderTargetViewModeCompositor::FViewOutput* ViewOutput = FRenderTargetViewModeCompositor::FindViewOutput(View);
		return ViewOutput && ViewOutput->bSecondaryUpscale;
	}

	bool FRenderTargetViewModeCompositor::ShouldCompose(const FSceneViewFamily& ViewFamily)
	{
		return ViewFamily.EngineShowFlags.As<FDebugShowFlags>().OnScreenDebug && !ViewFamily.EngineShowFlags.As<FEditorShowFlags>().HitProxies && ViewFamily.bResolveScene;
	}

	void FRenderTargetViewModeCompositor::DisableViewModesWithoutCompositor(FSceneViewFamily& ViewFamily)
	{
		// The compositor draws the main view family only.
		const bool bIsMainViewFamily = static_cast<FSceneRendererBase*>(ViewFamily.GetSceneRenderer())->GetViewFamily() == &ViewFamily;
		if (bIsMainViewFamily && ShouldCompose(ViewFamily))
		{
			return;
		}

		// Viewports in such a view mode without on-screen debug are rendered as lit by EngineShowFlagOverride. This catches the other
		// families, whose show flags turn on a view mode or visualization the compositor won't draw for them.
		const bool bAnyEnabled = DisableOnScreenDebugVisualizations(ViewFamily.EngineShowFlags);

		static bool bWarned = false;
		if (bAnyEnabled && bIsMainViewFamily && !ViewFamily.EngineShowFlags.As<FEditorShowFlags>().HitProxies && !bWarned)
		{
			bWarned = true;
			UE_LOGF(LogRenderer, Warning, "A view family's show flags turn on a view mode or visualization that is only drawn on screen, with on-screen debug, "
				"into a resolved view family target. It renders without it. The visualization endpoints can still be requested.");
		}
	}

	bool FRenderTargetViewModeCompositor::AddRequests(FSceneRenderer& Renderer)
	{
		if (!ShouldCompose(Renderer.ViewFamily))
		{
			return false;
		}

		// Composed in this order.
		TUniquePtr<IRenderTargetViewModeCompositor> AllCompositors[] =
		{
			// Replace the view: drawn first.
			DebugViewModes::ViewModes::CreateRenderTargetCompositor(),
			StationaryLightOverlap::ViewModes::CreateRenderTargetCompositor(),
			DistanceField::ViewModes::CreateRenderTargetCompositor(),
			LocalExposure::ViewModes::CreateRenderTargetCompositor(),
			MotionVectors::ViewModes::CreateRenderTargetCompositor(),
			TemporalUpscaler::ViewModes::CreateRenderTargetCompositor(),
			EyeAdaptation::ViewModes::CreateRenderTargetCompositor(),
			ColorScopes::ViewModes::CreateRenderTargetCompositor(),
			DepthOfField::ViewModes::CreateRenderTargetCompositor(),
			ShadingModels::ViewModes::CreateRenderTargetCompositor(),
			GBufferHints::ViewModes::CreateRenderTargetCompositor(),
			IlluminanceMeter::ViewModes::CreateRenderTargetCompositor(),
			Subsurface::ViewModes::CreateRenderTargetCompositor(),
			VirtualTexture::ViewModes::CreateRenderTargetCompositor(),
			ToonProfile::ViewModes::CreateRenderTargetCompositor(),
			LightFunctionAtlas::ViewModes::CreateRenderTargetCompositor(),
			RectLightAtlas::ViewModes::CreateRenderTargetCompositor(),
			IESAtlas::ViewModes::CreateRenderTargetCompositor(),
			LocalFogVolume::ViewModes::CreateRenderTargetCompositor(),
			SkyAtmosphere::ViewModes::CreateRenderTargetCompositor(),
			CSMOverlay::ViewModes::CreateRenderTargetCompositor(),
			CSMDepthBuffers::ViewModes::CreateRenderTargetCompositor(),
			SparseVolumeTextureStreaming::ViewModes::CreateRenderTargetCompositor(),
			PostProcessStack::ViewModes::CreateRenderTargetCompositor(),
			AmbientLightingVolume::ViewModes::CreateRenderTargetCompositor(),
			VirtualShadowMap::ViewModes::CreateRenderTargetCompositor(),
			VisualizeTexture::CreateRenderTargetCompositor(),
		};

		for (TUniquePtr<IRenderTargetViewModeCompositor>& Compositor : AllCompositors)
		{
			if (Compositor && Compositor->AddRequests(Renderer))
			{
				Compositors.Add(MoveTemp(Compositor));
			}
		}
		ViewOutputs.SetNum(Renderer.Views.Num());
		return !Compositors.IsEmpty();
	}

	void FRenderTargetViewModeCompositor::Compose(FRDGBuilder& GraphBuilder, const FSceneRenderer& Renderer, int32 ViewIndex, const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding) const
	{
		for (const TUniquePtr<IRenderTargetViewModeCompositor>& Compositor : Compositors)
		{
			Compositor->Compose(GraphBuilder, Renderer, ViewIndex, Output, OutputEncoding);
		}
	}

	void FRenderTargetViewModeCompositor::ComposeViewFamily(FRDGBuilder& GraphBuilder, const FSceneRenderer& Renderer, FRDGTextureRef ViewFamilyTexture) const
	{
		if (!ViewFamilyTexture)
		{
			return;
		}

		RDG_EVENT_SCOPE(GraphBuilder, "RenderTargetViewModeCompositor");

		RDG_GPU_MASK_SCOPE(GraphBuilder, Renderer.RenderTargetGPUMask);

		for (int32 ViewIndex = 0; ViewIndex < Renderer.Views.Num(); ++ViewIndex)
		{
			const FViewInfo& View = Renderer.Views[ViewIndex];

			// In a multi-GPU context, this transfers resources to GPU0, where compositing occurs.
			Renderer.RenderBroker->TransferPendingResponses(GraphBuilder, ViewIndex, Renderer.RenderTargetGPUMask);

			Compose(GraphBuilder, Renderer, ViewIndex, FScreenPassRenderTarget(ViewFamilyTexture, GetOutputRect(View), ERenderTargetLoadAction::ELoad), ViewOutputs[ViewIndex].Encoding);
		}
	}
}
