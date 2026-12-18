// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CSMOverlayVisualization.h"
#include "ShowFlags/LightingShowFlags.h"
#include "RenderTargetViewModeCompositor.h"

#if UE_WITH_RENDER_VISUALIZATION

#include "DataDrivenShaderPlatformInfo.h"
#include "PixelShaderUtils.h"
#include "PostProcess/DisplayComposite.h"
#include "PostProcess/PostProcessEndpoints.h"
#include "RenderBroker.h"
#include "ScenePrivate.h"
#include "SceneRendering.h"
#include "ScreenDebugCanvas.h"
#include "ShadowRendering.h"
#include "Shadows/ShadowSceneExtension.h"

static TAutoConsoleVariable<int32> CVarVisualizeCSMOverlay(
	TEXT("r.Shadow.VisualizeCSMOverlay"),
	0,
	TEXT("Visualizes CSM + far shadow cascades with a color overlay per cascade.\n")
	TEXT(" 0: Off (default)\n")
	TEXT(" 1: On  - CSM 0..3 = Red/Yellow/Green/Blue, Far 0..3 = Cyan/Orange/Violet/White, Pink = Beyond all cascades\n"),
	ECVF_RenderThreadSafe);

namespace UE::Renderer::CSMOverlay
{
	namespace
	{
		bool ShouldCompileShaders(EShaderPlatform Platform)
		{
			// Never compiled for mobile devices (Android/iOS).
			return AllowDebugViewmodes(Platform) && (!IsMobilePlatform(Platform) || FDataDrivenShaderPlatformInfo::GetIsPreviewPlatform(Platform));
		}

		class FCSMCascadesClassifyPS : public FGlobalShader
		{
			DECLARE_GLOBAL_SHADER(FCSMCascadesClassifyPS);
			SHADER_USE_PARAMETER_STRUCT(FCSMCascadesClassifyPS, FGlobalShader);

			BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
				SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, ViewUniformBuffer)
				SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FForwardDirectionalLightShadowMapParameters, ForwardDirLightShadowStruct)
				SHADER_PARAMETER_RDG_TEXTURE(Texture2D, SceneDepthTexture)
				SHADER_PARAMETER_SAMPLER(SamplerState, SceneDepthSampler)
				SHADER_PARAMETER(FScreenTransform, PassSvPositionToViewportUV)
				SHADER_PARAMETER(FScreenTransform, ViewportUVToDepthUV)
				SHADER_PARAMETER_ARRAY(FMatrix44f, FarTranslatedWorldToShadowMatrix, [4])
				SHADER_PARAMETER_ARRAY(FVector4f, FarShadowmapMinMax, [4])
				RENDER_TARGET_BINDING_SLOTS()
			END_SHADER_PARAMETER_STRUCT()

			static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
			{
				return ShouldCompileShaders(Parameters.Platform);
			}

			static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
			{
				FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
				OutEnvironment.SetRenderTargetOutputFormat(0, PF_R8_UINT);
			}
		};

		IMPLEMENT_GLOBAL_SHADER(FCSMCascadesClassifyPS, "/Engine/Private/CSMOverlayVisualization.usf", "ClassifyPS", SF_Pixel);

		/** The whole scene CSM shadows the light grid selected for the view, compacted the same way it numbers them. */
		struct FViewCascades
		{
			const FProjectedShadowInfo* Near[GMaxForwardShadowCascades] = {};
			const FProjectedShadowInfo* Far[GMaxForwardFarShadowCascades] = {};
		};

		FViewCascades GatherCascades(const FViewInfo& View, const FScene* Scene, const FVisibleLightInfoArray& VisibleLightInfos)
		{
			// LightGridInjection compacts populated slots down (CompactNearCascadeSlots / CompactFarCascadeSlots), so freshness, matrices and
			// end depths must all agree on that same numbering. Bounds must stay tied to the same constants that compaction walks.
			static_assert(GMaxForwardShadowCascades <= 4 && GMaxForwardFarShadowCascades <= 4, "Cascade slots are packed into FVector4f / [4] shader arrays");
			FViewCascades Cascades;

			// Must be the light the light grid picked, not DirectionalLights[0]: the shader classifies against that light's ForwardDirLightShadowStruct.
			const FLightSceneProxy* SelectedProxy = View.ForwardLightingResources.SelectedForwardDirectionalLightProxy;
			const FLightSceneInfo* SelectedLightInfo = SelectedProxy ? SelectedProxy->GetLightSceneInfo() : nullptr;
			if (!Scene || !SelectedLightInfo || !VisibleLightInfos.IsValidIndex(SelectedLightInfo->Id))
			{
				return Cascades;
			}

			const FViewInfo* DependentSceneView = IStereoRendering::IsAPrimaryView(View) ? &View : View.GetPrimaryView();
			auto ViewMatches = [DependentSceneView, &View](const FProjectedShadowInfo* ShadowInfo)
			{
				return !ShadowInfo->DependentView || ShadowInfo->DependentView == DependentSceneView || ShadowInfo->DependentView == &View;
			};

			const FVisibleLightInfo& VisibleLightInfo = VisibleLightInfos[SelectedLightInfo->Id];
			int32 FarShadowSplitIndexBase = MAX_int32;
			for (const FProjectedShadowInfo* ShadowInfo : VisibleLightInfo.AllProjectedShadows)
			{
				if (ShadowInfo->IsSampledFarShadowCascade() && ViewMatches(ShadowInfo))
				{
					FarShadowSplitIndexBase = FMath::Min(FarShadowSplitIndexBase, ShadowInfo->CascadeSettings.ShadowSplitIndex);
				}
			}

			FViewCascades CascadesBySlot;
			for (const FProjectedShadowInfo* ShadowInfo : VisibleLightInfo.AllProjectedShadows)
			{
				if (!ViewMatches(ShadowInfo) || !ShadowInfo->IsWholeSceneDirectionalShadow() || ShadowInfo->HasVirtualShadowMap()
					|| !ShadowInfo->bAllocated || ShadowInfo->bIsDynamicOnly)
				{
					continue;
				}
				const bool bFar = ShadowInfo->CascadeSettings.bFarShadowCascade;
				if (bFar && FarShadowSplitIndexBase == MAX_int32)
				{
					continue;
				}

				const int32 Slot = bFar ? (ShadowInfo->CascadeSettings.ShadowSplitIndex - FarShadowSplitIndexBase) : ShadowInfo->CascadeSettings.ShadowSplitIndex;
				const int32 SlotCount = bFar ? GMaxForwardFarShadowCascades : GMaxForwardShadowCascades;
				if (Slot >= 0 && Slot < SlotCount)
				{
					(bFar ? CascadesBySlot.Far : CascadesBySlot.Near)[Slot] = ShadowInfo;
				}
			}

			int32 OutSlot = 0;
			for (const FProjectedShadowInfo* ShadowInfo : CascadesBySlot.Near)
			{
				if (ShadowInfo)
				{
					Cascades.Near[OutSlot++] = ShadowInfo;
				}
			}
			OutSlot = 0;
			for (const FProjectedShadowInfo* ShadowInfo : CascadesBySlot.Far)
			{
				if (ShadowInfo)
				{
					Cascades.Far[OutSlot++] = ShadowInfo;
				}
			}
			return Cascades;
		}

		/** See FCSMCascadesResponseData::CascadeFreshness. */
		void ComputeFreshness(const FScene* Scene, const FViewCascades& Cascades, FVector4f& OutNear, FVector4f& OutFar)
		{
			OutNear = FVector4f(1.0f, 1.0f, 1.0f, 1.0f);
			OutFar = FVector4f(1.0f, 1.0f, 1.0f, 1.0f);
			if (!Scene || !CVarCSMShadowDepthReuse.GetValueOnRenderThread())
			{
				return;
			}

			const uint32 CurrentFrame = Scene->GetFrameNumberRenderThread();
			const int32 NearInterval = FMath::Max(1, CVarCSMShadowDepthReuseInterval.GetValueOnRenderThread());
			// The interval of the far cascades' static pass: FarInterval when set (>= 0), otherwise the near Interval.
			const int32 FarIntervalCVar = CVarCSMShadowDepthReuseFarInterval.GetValueOnRenderThread();
			const int32 FarInterval = FarIntervalCVar >= 0 ? FMath::Max(1, FarIntervalCVar) : NearInterval;
			const FShadowSceneExtension& ShadowSceneExtension = Scene->GetExtension<FShadowSceneExtension>();

			auto ComputeCascadeFreshness = [&ShadowSceneExtension, CurrentFrame](const FProjectedShadowInfo* ShadowInfo, int32 Interval, float& OutFreshness)
			{
				const TArray<FCSMDepthReuse>* DepthReuseArray = ShadowSceneExtension.GetCSMDepthReuseData(ShadowInfo->GetLightSceneInfo().Id);
				const int32 ReuseIndex = ShadowInfo->GetCSMShadowDepthReuseIndex();
				if (!DepthReuseArray || !DepthReuseArray->IsValidIndex(ReuseIndex))
				{
					return;
				}
				const FCSMDepthReuse& DepthReuse = (*DepthReuseArray)[ReuseIndex];
				if (!DepthReuse.PreviousAtlas.IsValid() || DepthReuse.FrozenSplitFar <= 0.0f)
				{
					return;
				}
				if (ShadowInfo->IsCSMValidityReuseEligible())
				{
					OutFreshness = (DepthReuse.PreviousRenderDepthFrameNumber == CurrentFrame) ? 1.0f : 0.5f;
				}
				else if (Interval > 1)
				{
					const uint32 FramesUsed = (CurrentFrame - DepthReuse.PreviousRenderDepthFrameNumber) % uint32(Interval);
					const uint32 FramesRemaining = uint32(Interval) - FramesUsed;
					OutFreshness = float(FramesRemaining - 1) / float(Interval - 1);
				}
			};

			for (int32 Slot = 0; Slot < GMaxForwardShadowCascades; ++Slot)
			{
				if (Cascades.Near[Slot])
				{
					ComputeCascadeFreshness(Cascades.Near[Slot], NearInterval, OutNear[Slot]);
				}
			}
			for (int32 Slot = 0; Slot < GMaxForwardFarShadowCascades; ++Slot)
			{
				if (Cascades.Far[Slot])
				{
					ComputeCascadeFreshness(Cascades.Far[Slot], FarInterval, OutFar[Slot]);
				}
			}
		}

		FRDGTextureRef AddClassifyPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FMinimalSceneTextures& SceneTextures, const FViewCascades& Cascades)
		{
			FRDGTextureRef CascadeTexture = GraphBuilder.CreateTexture(
				FRDGTextureDesc::Create2D(SceneTextures.Depth.Resolve->Desc.Extent, PF_R8_UINT, FClearValueBinding::None, TexCreate_RenderTargetable | TexCreate_ShaderResource),
				TEXT("CSMOverlay.Cascades"));

			FCSMCascadesClassifyPS::FParameters* PassParameters = GraphBuilder.AllocParameters<FCSMCascadesClassifyPS::FParameters>();
			PassParameters->ViewUniformBuffer = View.ViewUniformBuffer;
			PassParameters->ForwardDirLightShadowStruct = View.ForwardLightingResources.ForwardDirLightShadowUniformBuffer
				? View.ForwardLightingResources.ForwardDirLightShadowUniformBuffer
				: CreateDummyForwardDirLightShadowUniformBuffer(GraphBuilder);
			PassParameters->SceneDepthTexture = SceneTextures.Depth.Resolve;
			PassParameters->SceneDepthSampler = TStaticSamplerState<SF_Point>::GetRHI();
			PassParameters->PassSvPositionToViewportUV = FScreenTransform::SvPositionToViewportUV(View.ViewRect);
			PassParameters->ViewportUVToDepthUV = FScreenTransform::ChangeTextureBasisFromTo(
				FScreenPassTextureViewport(SceneTextures.Depth.Resolve, View.ViewRect),
				FScreenTransform::ETextureBasis::ViewportUV,
				FScreenTransform::ETextureBasis::TextureUV);

			// The desktop forward uniform buffer only carries the near cascades' matrices, so the far ones are bound here.
			const FMatrix TranslatedWorldToWorld = FTranslationMatrix(-View.ViewMatrices.GetPreViewTranslation());
			for (int32 Slot = 0; Slot < GMaxForwardFarShadowCascades; ++Slot)
			{
				PassParameters->FarTranslatedWorldToShadowMatrix[Slot] = FMatrix44f::Identity;
				PassParameters->FarShadowmapMinMax[Slot] = FVector4f(0.0f);
				if (const FProjectedShadowInfo* ShadowInfo = Cascades.Far[Slot])
				{
					FVector4f MinMax(0.0f);
					const FMatrix WorldToShadow = ShadowInfo->GetWorldToShadowMatrix(MinMax);
					PassParameters->FarTranslatedWorldToShadowMatrix[Slot] = FMatrix44f(TranslatedWorldToWorld * WorldToShadow);
					PassParameters->FarShadowmapMinMax[Slot] = MinMax;
				}
			}
			PassParameters->RenderTargets[0] = FRenderTargetBinding(CascadeTexture, ERenderTargetLoadAction::ENoAction);

			TShaderMapRef<FCSMCascadesClassifyPS> PixelShader(View.ShaderMap);
			FPixelShaderUtils::AddFullscreenPass(GraphBuilder, View.ShaderMap, RDG_EVENT_NAME("Classify"), PixelShader, PassParameters, View.ViewRect);
			return CascadeTexture;
		}

		void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FMinimalSceneTextures& SceneTextures, const FScene* Scene,
			const FVisibleLightInfoArray& VisibleLightInfos)
		{
			using namespace UE::Renderer::Requests;
			static const FText Description = INVTEXT(
				"The shadow cascade of the selected forward directional light each pixel falls into, classified like forward shading does.\n"
				"Cascades: the view's resolution, PF_R8_UINT. 0-3: near cascade, 4-7: far cascade 0-3, 8: outside all cascades, so unshadowed.\n"
				"Data: the view depths at which the near and far cascades end, in cm, and per cascade its freshness: 1 when rendered this frame,\n"
				"going down to 0 over the r.Shadow.CSMShadowDepthReuse interval, or 0.5 while reused in validity mode.");

			FBroker& Broker = FBroker::Get(View);
			const TConstArrayView<const FRequest*> Requests = Broker.Offer(View, { .EndpointName = Endpoint, .PrimaryOutput = CascadesOutput, .Description = Description });
			if (Requests.IsEmpty())
			{
				return;
			}

			if (!ShouldCompileShaders(View.GetShaderPlatform()))
			{
				for (const FRequest* Request : Requests)
				{
					Broker.Fail(*Request, EResultCode::Unavailable, NSLOCTEXT("CSMOverlay", "Unsupported", "The platform doesn't compile the CSM cascade classification shaders."));
				}
				return;
			}

			RDG_GPU_MASK_SCOPE(GraphBuilder, View.GPUMask);

			const FViewCascades Cascades = GatherCascades(View, Scene, VisibleLightInfos);
			FCSMCascadesResponseData Data;
			if (const FForwardDirectionalLightShadowMapParameters* ShadowParameters = View.ForwardLightingResources.ForwardDirLightShadowParameters)
			{
				const int32 NumCascades = FMath::Min<int32>(ShadowParameters->NumDirectionalLightCascades, GMaxForwardShadowCascades);
				const int32 NumFarCascades = FMath::Min<int32>(ShadowParameters->NumFarShadowCascades, GMaxForwardFarShadowCascades);
				for (int32 Slot = 0; Slot < NumCascades; ++Slot)
				{
					Data.CascadeEndDepths.Add(ShadowParameters->CascadeEndDepths[Slot]);
				}
				for (int32 Slot = 0; Slot < NumFarCascades; ++Slot)
				{
					Data.FarCascadeEndDepths.Add(ShadowParameters->FarShadowEndDepths[Slot]);
				}
			}
			FVector4f NearFreshness;
			FVector4f FarFreshness;
			ComputeFreshness(Scene, Cascades, NearFreshness, FarFreshness);
			for (int32 Slot = 0; Slot < Data.CascadeEndDepths.Num(); ++Slot)
			{
				Data.CascadeFreshness.Add(NearFreshness[Slot]);
			}
			for (int32 Slot = 0; Slot < Data.FarCascadeEndDepths.Num(); ++Slot)
			{
				Data.FarCascadeFreshness.Add(FarFreshness[Slot]);
			}

			const FRDGTextureRef CascadeTexture = AddClassifyPass(GraphBuilder, View, SceneTextures, Cascades);
			for (const FRequest* Request : Requests)
			{
				FResponseBuilder Response;
				Response.Textures.Add({ .Name = CascadesOutput, .Texture = FScreenPassTexture(CascadeTexture, View.ViewRect), .Flags = EResourceExportFlags::None });
				Response.Data = FInstancedStruct::Make(Data);
				Broker.Respond(GraphBuilder, *Request, MoveTemp(Response));
			}
		}
	}

	bool HasEndpointRequest(const FViewInfo& View)
	{
		return ShouldCompileShaders(View.GetShaderPlatform()) && Requests::FBroker::Get(View).HasRequestForEndpointStartingWith(FNameBuilder(Endpoint.Resolve()));
	}

	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FSceneRenderer& SceneRenderer, const FMinimalSceneTextures& SceneTextures)
	{
		RDG_EVENT_SCOPE(GraphBuilder, "CSMOverlayVisualization");
		for (const FViewInfo& View : SceneRenderer.Views)
		{
			RespondToEndpointRequests(GraphBuilder, View, SceneTextures, SceneRenderer.Scene, SceneRenderer.VisibleLightInfos);
		}
	}
}

namespace UE::Renderer::CSMOverlay::ViewModes
{
	using namespace UE::Renderer::ViewModes;

	namespace
	{
		class FCSMCascadesColorizePS : public FGlobalShader
		{
			DECLARE_GLOBAL_SHADER(FCSMCascadesColorizePS);
			SHADER_USE_PARAMETER_STRUCT(FCSMCascadesColorizePS, FGlobalShader);

			BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
				SHADER_PARAMETER_RDG_TEXTURE(Texture2D<uint>, CascadeTexture)
				SHADER_PARAMETER(FVector4f, CascadeFreshness)
				SHADER_PARAMETER(FVector4f, FarCascadeFreshness)
				RENDER_TARGET_BINDING_SLOTS()
			END_SHADER_PARAMETER_STRUCT()

			static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
			{
				return ShouldCompileShaders(Parameters.Platform);
			}
		};

		IMPLEMENT_GLOBAL_SHADER(FCSMCascadesColorizePS, "/Engine/Private/CSMOverlayVisualization.usf", "ColorizePS", SF_Pixel);

		FVector4f ToVector(TConstArrayView<float> Values)
		{
			FVector4f Vector(1.0f);
			for (int32 Index = 0; Index < FMath::Min(Values.Num(), 4); ++Index)
			{
				Vector[Index] = Values[Index];
			}
			return Vector;
		}

		/** Straight alpha colors of the cascades, in the texels of Cascades. */
		FScreenPassTexture AddColorizePass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassTexture& Cascades, const FCSMCascadesResponseData& Data)
		{
			FRDGTextureRef ColorTexture = GraphBuilder.CreateTexture(
				FRDGTextureDesc::Create2D(Cascades.Texture->Desc.Extent, PF_B8G8R8A8, FClearValueBinding::None, TexCreate_RenderTargetable | TexCreate_ShaderResource),
				TEXT("CSMOverlay.Colors"));

			FCSMCascadesColorizePS::FParameters* PassParameters = GraphBuilder.AllocParameters<FCSMCascadesColorizePS::FParameters>();
			PassParameters->CascadeTexture = Cascades.Texture;
			PassParameters->CascadeFreshness = ToVector(Data.CascadeFreshness);
			PassParameters->FarCascadeFreshness = ToVector(Data.FarCascadeFreshness);
			PassParameters->RenderTargets[0] = FRenderTargetBinding(ColorTexture, ERenderTargetLoadAction::ENoAction);

			TShaderMapRef<FCSMCascadesColorizePS> PixelShader(View.ShaderMap);
			FPixelShaderUtils::AddFullscreenPass(GraphBuilder, View.ShaderMap, RDG_EVENT_NAME("Colorize"), PixelShader, PassParameters, Cascades.ViewRect);
			return FScreenPassTexture(ColorTexture, Cascades.ViewRect);
		}

		void AddLegendPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassRenderTarget& Output, const FCSMCascadesResponseData& Data)
		{
			AddDrawViewCanvasPass(GraphBuilder, RDG_EVENT_NAME("Legend"), View, Output, [Data](FScreenDebugCanvas& Canvas)
			{
				static const FLinearColor Colors[9] =
				{
					FLinearColor(1, 0, 0), FLinearColor(1, 1, 0), FLinearColor(0, 1, 0), FLinearColor(0, 0, 1),
					FLinearColor(0, 1, 1), FLinearColor(1, 0.5, 0), FLinearColor(0.5, 0, 1), FLinearColor(1, 1, 1),
					FLinearColor(1, 0, 1)
				};
				static const TCHAR* Labels[9] =
				{
					TEXT("CSM Cascade 0"), TEXT("CSM Cascade 1"), TEXT("CSM Cascade 2"), TEXT("CSM Cascade 3"),
					TEXT("Far Cascade 0"), TEXT("Far Cascade 1"), TEXT("Far Cascade 2"), TEXT("Far Cascade 3"),
					TEXT("Beyond Cascades")
				};

				const int32 LineHeight = 16;
				for (int32 Index = 0; Index < UE_ARRAY_COUNT(Labels); ++Index)
				{
					Canvas.DrawShadowedString(20, 20 + Index * LineHeight, Labels[Index], Colors[Index]);
				}

				auto ToText = [](TConstArrayView<float> EndDepths)
				{
					return FString::JoinBy(EndDepths, TEXT(", "), [](float EndDepth)
					{
						return FString::Printf(TEXT("%.1f"), EndDepth);
					});
				};
				const FString NumCascadesLine = FString::Printf(TEXT("NumDirCascades=%d  NumFarCascades=%d"), Data.CascadeEndDepths.Num(), Data.FarCascadeEndDepths.Num());
				const FString CascadeEndDepthsLine = FString::Printf(TEXT("CSMEndDepths=[%s]"), *ToText(Data.CascadeEndDepths));
				const FString FarCascadeEndDepthsLine = FString::Printf(TEXT("FarShadowEndDepths=[%s]"), *ToText(Data.FarCascadeEndDepths));
				Canvas.DrawShadowedString(20, 20 + 9 * LineHeight + 8, *NumCascadesLine, FLinearColor::White);
				Canvas.DrawShadowedString(20, 20 + 10 * LineHeight + 8, *CascadeEndDepthsLine, FLinearColor::White);
				Canvas.DrawShadowedString(20, 20 + 11 * LineHeight + 8, *FarCascadeEndDepthsLine, FLinearColor::White);
			});
		}

		class FCSMOverlayViewModeCompositor final : public IRenderTargetViewModeCompositor
		{
		public:
			virtual bool AddRequests(FSceneRenderer& Renderer) override
			{
				if (CVarVisualizeCSMOverlay.GetValueOnRenderThread() == 0 || !Renderer.ViewFamily.EngineShowFlags.As<FLightingShowFlags>().DynamicShadows)
				{
					return false;
				}

				ViewRequests.SetNum(Renderer.Views.Num());
				for (int32 ViewIndex = 0; ViewIndex < Renderer.Views.Num(); ++ViewIndex)
				{
					FViewRequests& Requested = ViewRequests[ViewIndex];
					Requested.Cascades = AddViewRequest(Renderer, ViewIndex, Endpoint);
					Requested.SceneColor = AddViewRequest(Renderer, ViewIndex, PostProcess::Endpoints::SceneColor);
					Requested.AuthoringOverlay = AddViewRequest(Renderer, ViewIndex, PostProcess::Endpoints::AuthoringOverlay);
				}
				return true;
			}

			virtual void Compose(FRDGBuilder& GraphBuilder, const FSceneRenderer& Renderer, int32 ViewIndex, const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding) const override
			{
				if (!ViewRequests.IsValidIndex(ViewIndex))
				{
					return;
				}

				const FViewRequests& Requested = ViewRequests[ViewIndex];
				const Requests::FPendingResponse* Response = GetResponse(Renderer, Requested.Cascades);
				const FCSMCascadesResponseData* Data = Response ? Response->Data.GetPtr<FCSMCascadesResponseData>() : nullptr;
				const FScreenPassTexture Cascades = GetTexture(Response);
				if (!Data || !Cascades.IsValid())
				{
					return;
				}

				RDG_EVENT_SCOPE(GraphBuilder, "CSMOverlayVisualization");

				const FViewInfo& View = Renderer.Views[ViewIndex];
				const FScreenPassTexture Colors = AddColorizePass(GraphBuilder, View, Cascades, *Data);
				const FViewLayer Layers[] =
				{
					{ .Texture = Colors, .Flags = EDisplayCompositeFlags::StraightAlpha | EDisplayCompositeFlags::SRGB },
					{ .Texture = GetTexture(GetResponse(Renderer, Requested.AuthoringOverlay)) },
				};
				AddViewLayersPass(GraphBuilder, View, GetTexture(GetResponse(Renderer, Requested.SceneColor)), false, Layers, Output, OutputEncoding);
				AddLegendPass(GraphBuilder, View, Output, *Data);
			}

		private:
			struct FViewRequests
			{
				TSharedPtr<const Requests::FRequest> Cascades;
				TSharedPtr<const Requests::FRequest> SceneColor;
				TSharedPtr<const Requests::FRequest> AuthoringOverlay;
			};

			/** Per view. */
			TArray<FViewRequests, TInlineAllocator<1>> ViewRequests;
		};
	}

	TUniquePtr<IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return MakeUnique<FCSMOverlayViewModeCompositor>();
	}
}

#else // UE_WITH_RENDER_VISUALIZATION

namespace UE::Renderer::CSMOverlay
{
	bool HasEndpointRequest(const FViewInfo& View)
	{
		return false;
	}

	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FSceneRenderer& SceneRenderer, const FMinimalSceneTextures& SceneTextures)
	{
	}
}

namespace UE::Renderer::CSMOverlay::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return nullptr;
	}
}

#endif // UE_WITH_RENDER_VISUALIZATION
