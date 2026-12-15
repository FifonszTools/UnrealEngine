// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PostProcess/PostProcessMaterialEndpoints.h"
#include "Algo/AnyOf.h"
#include "BufferVisualizationData.h"
#include "Materials/MaterialRenderProxy.h"
#include "PostProcess/PostProcessCombineLUTs.h"
#include "PostProcess/PostProcessEndpoints.h"
#include "PostProcess/PostProcessMaterial.h"
#include "PostProcess/PostProcessMaterialInputs.h"
#include "PostProcess/PostProcessTonemap.h"
#include "RenderBroker.h"
#include "SceneExtensions.h"
#include "SceneRendering.h"

static bool IsMaterialEndpointRequested(const UE::Renderer::Requests::FBroker& Broker, const FRequestedPostProcessMaterial& RequestedMaterial)
{
	return !RequestedMaterial.Requests.IsEmpty() || RequestedMaterial.BufferVisualizationEndpoints.ContainsByPredicate([&Broker](FName Endpoint)
	{
		return Broker.HasRequestForEndpoint(Endpoint);
	});
}

bool IsPostProcessMaterialEndpointRequested(const FViewInfo& View)
{
	using namespace UE::Renderer;

	const TArray<FRequestedPostProcessMaterial>& RequestedMaterials = View.GetPostProcessRenderInputs().RequestedMaterials;
	if (RequestedMaterials.IsEmpty())
	{
		return false;
	}

	const Requests::FBroker& Broker = Requests::FBroker::Get(View);
	return RequestedMaterials.ContainsByPredicate([&Broker](const FRequestedPostProcessMaterial& RequestedMaterial)
	{
		return IsMaterialEndpointRequested(Broker, RequestedMaterial);
	});
}

static bool RunsBeforeTonemapping(const FPostProcessMaterialRenderInput& Material)
{
	EBlendableLocation BlendableLocation = Material.Location;

	bool bMaterialRunsBeforeTonemapping = false;
	switch (BlendableLocation)
	{
		case BL_SceneColorBeforeFog:
		case BL_SceneColorBeforeDOF:
		case BL_SceneColorAfterDOF:
		case BL_TranslucencyAfterDOF:
		case BL_SSRInput:
		case BL_SceneColorBeforeBloom:
			bMaterialRunsBeforeTonemapping = true;
			break;
		case BL_ReplacingTonemapper:
		case BL_SceneColorAfterTonemapping:
			bMaterialRunsBeforeTonemapping = false;
			break;
		default: ensure(0);
	}

	return bMaterialRunsBeforeTonemapping;
}

static const FText LocationDoesNotRunReason = INVTEXT("The material's blendable location doesn't run in this render.");

static TConstArrayView<const UE::Renderer::Requests::FRequest*> OfferPostProcessMaterialEndpoint(UE::Renderer::Requests::FBroker& Broker, const FViewInfo& View)
{
	using namespace UE::Renderer;

	static const FText Description = INVTEXT(
		"The post process material named by the parameters, evaluated at its blendable location, at the resolution of the post\n"
		"processing chain there.\n"
		"Color: RGBA, PF_FloatRGBA, or PF_A32B32G32R32F with Precision Float32.\n"
		"Data: FPostProcessMaterialResponseData. Before tonemapping (bBeforeTonemapping), linear values as the material outputs them;\n"
		"after, display-referred color encoded like PostProcess.SceneColor, or SDR-referred with paper white at 1.0 when the\n"
		"material's output is SDR color that's converted to HDR output after it (SDRReferredEncoding): extended sRGB\n"
		"(r.HDR.SDRReferredAfterTonemapMaterials, after-tonemapping materials) or BT.1886, gamma 2.4, clipped to [0, 1]\n"
		"(r.HDR.Display.SDRScene, replacing-tonemapper and after-tonemapping materials).\n"
		"Transfer and Gamma: the transfer function of Color (linear, sRGB, BT.709, a power of Gamma, PQ, or Other), to decode it.\n"
		"At TranslucencyAfterDOF, the scene color input already holds the translucency when depth of field composes it.\n"
		"Unavailable when the location doesn't run in this render, e.g. TranslucencyAfterDOF on mobile, or SceneColorBeforeFog in\n"
		"scene captures, with MSAA or with forward shading.\n"
		"Not implemented for materials reading the GBuffer with mobile deferred shading in pixel local storage (OpenGL ES).");

	return Broker.Offer(View, {
		.EndpointName = PostProcess::Endpoints::PostProcessMaterialEndpoint,
		.ParametersType = FPostProcessMaterialEndpointParameters::StaticStruct(),
		.PrimaryOutput = PostProcess::Endpoints::PostProcessMaterialOutput,
		.Description = Description });
}

static TConstArrayView<const UE::Renderer::Requests::FRequest*> OfferBufferMaterialsEndpoint(UE::Renderer::Requests::FBroker& Broker, const FViewInfo& View, FName Endpoint)
{
	using namespace UE::Renderer;

	static const FText Description = INVTEXT(
		"A buffer visualization material of [Engine.BufferVisualizationMaterials], named by the endpoint, e.g. BufferMaterials.BaseColor:\n"
		"PostProcess.Material with that material and Precision Default. Output Color and Data are as for PostProcess.Material.\n"
		"Unavailable when the location doesn't run in this render, e.g. TranslucencyAfterDOF on mobile, or SceneColorBeforeFog in\n"
		"scene captures, with MSAA or with forward shading.");

	return Broker.Offer(View, {
		.EndpointName = Endpoint,
		.PrimaryOutput = BufferMaterials::Endpoints::Output,
		.Description = Description });
}

/** Sets Data's Transfer from how the material's output is encoded, which Data's other fields describe. */
static void SetTransfer(FPostProcessMaterialResponseData& Data, const FViewInfo& View, EDisplayColorEncoding SceneColorEncoding)
{
	if (Data.bBeforeTonemapping)
	{
		Data.Transfer = EPostProcessMaterialTransfer::Linear;
		return;
	}

	switch (Data.SDRReferredEncoding)
	{
	case ESDRReferredEncoding::ExtendedSRGB:
		Data.Transfer = EPostProcessMaterialTransfer::SRGB;
		return;
	case ESDRReferredEncoding::BT1886:
		Data.Transfer = EPostProcessMaterialTransfer::Gamma;
		Data.Gamma = 2.4f;
		return;
	case ESDRReferredEncoding::None:
		break;
	}

	const FTonemapperOutputDeviceParameters OutputDevice = GetTonemapperOutputDeviceParameters(*View.Family);
	if (SceneColorEncoding == EDisplayColorEncoding::Linear)
	{
		Data.Transfer = EPostProcessMaterialTransfer::Linear;
		return;
	}
	if (SceneColorEncoding == EDisplayColorEncoding::DisplayGamma)
	{
		Data.Transfer = EPostProcessMaterialTransfer::Gamma;
		Data.Gamma = 1.0f / OutputDevice.InverseGamma.X;
		return;
	}

	// The tonemapper raises its output to this power before encoding it, see DecodeOutputDeviceColor.
	const float DisplayGammaAdjustment = DoesTonemapperApplyDisplayGammaAdjustment(View.FinalPostProcessSettings) ? OutputDevice.InverseGamma.Y : 1.0f;
	const bool bDisplayGammaAdjusted = !FMath::IsNearlyEqual(DisplayGammaAdjustment, 1.0f);

	switch (static_cast<EDisplayOutputFormat>(OutputDevice.OutputDevice))
	{
	case EDisplayOutputFormat::SDR_sRGB:
		// TONEMAPPING_SDR_INVEOTF_BT1886 in TonemapCommon.ush.
		if (GetTonemappingSDRInvEOTF(View.FinalPostProcessSettings) == 1)
		{
			Data.Transfer = EPostProcessMaterialTransfer::Gamma;
			Data.Gamma = 2.4f / DisplayGammaAdjustment;
		}
		else
		{
			Data.Transfer = bDisplayGammaAdjusted ? EPostProcessMaterialTransfer::Other : EPostProcessMaterialTransfer::SRGB;
		}
		break;
	case EDisplayOutputFormat::SDR_Rec709:
		Data.Transfer = bDisplayGammaAdjusted ? EPostProcessMaterialTransfer::Other : EPostProcessMaterialTransfer::Rec709;
		break;
	case EDisplayOutputFormat::SDR_ExplicitGammaMapping:
		Data.Transfer = EPostProcessMaterialTransfer::Gamma;
		// The tonemapper's gamma (r.TonemapperGamma), unlike the display gamma of the gamma-only tonemapper above.
		Data.Gamma = 1.0f / (DisplayGammaAdjustment * OutputDevice.InverseGamma.Z);
		break;
	case EDisplayOutputFormat::HDR_ST2084:
	case EDisplayOutputFormat::HDR_ACES_2000nit_ST2084_DEPRECATED:
		Data.Transfer = EPostProcessMaterialTransfer::PQ;
		break;
	default:
		// scRGB and the linear outputs, e.g. of HDR scene captures.
		Data.Transfer = EPostProcessMaterialTransfer::Linear;
		break;
	}
}

ESDRReferredEncoding GetSDRReferredEncoding(bool bAfterTonemapMaterialsToHDR, bool bSDRSceneToHDR)
{
	if (bAfterTonemapMaterialsToHDR)
	{
		return ESDRReferredEncoding::ExtendedSRGB;
	}
	if (bSDRSceneToHDR)
	{
		return ESDRReferredEncoding::BT1886;
	}
	return ESDRReferredEncoding::None;
}

bool HasPostProcessMaterialEndpointsAt(const FViewInfo& View, EBlendableLocation Location)
{
	return View.GetPostProcessRenderInputs().RequestedMaterials.ContainsByPredicate([Location](const FRequestedPostProcessMaterial& RequestedMaterial)
	{
		return RequestedMaterial.Material.Location == Location;
	});
}

bool IsSceneTextureReadByPostProcessMaterialEndpoints(const FViewInfo& View, ESceneTextureId SceneTexture)
{
	return View.GetPostProcessRenderInputs().RequestedMaterials.ContainsByPredicate([&View, SceneTexture](const FRequestedPostProcessMaterial& RequestedMaterial)
	{
		return UsesSceneTexture(View, RequestedMaterial.Material, SceneTexture);
	});
}

static bool ReadsGBuffer(const FViewInfo& View, const FPostProcessMaterialRenderInput& Material)
{
	static constexpr ESceneTextureId GBufferSceneTextures[] =
	{
		PPI_DiffuseColor, PPI_SpecularColor, PPI_SubsurfaceColor, PPI_BaseColor, PPI_Specular, PPI_Metallic, PPI_WorldNormal, PPI_Opacity,
		PPI_Roughness, PPI_MaterialAO, PPI_ShadingModelColor, PPI_ShadingModelID, PPI_StoredBaseColor, PPI_StoredSpecular, PPI_WorldTangent,
		PPI_Anisotropy,
	};

	return Algo::AnyOf(GBufferSceneTextures, [&View, &Material](ESceneTextureId SceneTexture)
	{
		return UsesSceneTexture(View, Material, SceneTexture);
	});
}

bool IsGBufferReadByPostProcessMaterialEndpoints(const FViewInfo& View)
{
	return View.GetPostProcessRenderInputs().RequestedMaterials.ContainsByPredicate([&View](const FRequestedPostProcessMaterial& RequestedMaterial)
	{
		return ReadsGBuffer(View, RequestedMaterial.Material);
	});
}

FPostProcessMaterialInputs PreserveInputForPostProcessMaterialEndpoints(const FViewInfo& View, EBlendableLocation Location, FPostProcessMaterialInputs Inputs)
{
	if (HasPostProcessMaterialEndpointsAt(View, Location))
	{
		Inputs.bAllowSceneColorInputAsOutput = false;
	}
	return Inputs;
}

static FPostProcessMaterialEndpointState BeginPostProcessMaterialEndpoints(const FViewInfo& View)
{
	using namespace UE::Renderer::Requests;

	FPostProcessMaterialEndpointState State;

	FBroker& Broker = FBroker::Get(View);
	const TArray<FRequestedPostProcessMaterial>& RequestedMaterials = View.GetPostProcessRenderInputs().RequestedMaterials;
	for (const FRequest* Request : OfferPostProcessMaterialEndpoint(Broker, View))
	{
		const bool bCaptured = RequestedMaterials.ContainsByPredicate([Request](const FRequestedPostProcessMaterial& RequestedMaterial)
		{
			return RequestedMaterial.Requests.Contains(Request);
		});
		if (bCaptured)
		{
			State.PendingMaterialRequests.Add(Request);
		}
		else
		{
			Broker.Fail(*Request, EResultCode::BadRequest, INVTEXT("The request names no loaded post process material."));
		}
	}

	return State;
}

void AddPostProcessMaterialEndpointPasses(
	FRDGBuilder& GraphBuilder,
	const FViewInfo& View,
	int32 ViewIndex,
	const EBlendableLocation Location,
	const FPostProcessMaterialInputs& PostProcessMaterialInputs,
	FPostProcessMaterialEndpointState& State)
{
	using namespace UE::Renderer;
	using namespace UE::Renderer::Requests;

	// Without the location's input, e.g. separate translucency at TranslucencyAfterDOF, the requests stay pending and fail at the
	// end of post processing.
	// Mobile LDR doesn't compile post process material shaders, so the requests also fail there.
	const TArray<FRequestedPostProcessMaterial>& RequestedMaterials = View.GetPostProcessRenderInputs().RequestedMaterials;
	if (RequestedMaterials.IsEmpty() || !PostProcessMaterialInputs.GetSceneColorOutput(Location).IsValid()
		|| (IsMobilePlatform(View.GetShaderPlatform()) && !IsMobileHDR()))
	{
		return;
	}

	FPostProcessMaterialInputs MaterialInputs = PostProcessMaterialInputs;
	// The materials write their own targets, never the view family output or the TSR outline side output that the passes they run
	// beside may write.
	MaterialInputs.OverrideOutput = FScreenPassRenderTarget();
	MaterialInputs.OutlineLerpSideOutput = nullptr;
	MaterialInputs.OutlineLerpMaterialProxy = nullptr;

	FBroker& Broker = FBroker::Get(View);
	for (const FRequestedPostProcessMaterial& RequestedMaterial : RequestedMaterials)
	{
		const FPostProcessMaterialRenderInput& Material = RequestedMaterial.Material;
		if (Material.Location != Location)
		{
			continue;
		}

		TArray<const FRequest*, TInlineAllocator<1>> Requests;
		for (const FRequest* Request : RequestedMaterial.Requests)
		{
			if (State.PendingMaterialRequests.Remove(Request) > 0)
			{
				Requests.Add(Request);
			}
		}

		// Copied, as later offers can invalidate the broker's views.
		for (const FName Endpoint : RequestedMaterial.BufferVisualizationEndpoints)
		{
			Requests.Append(OfferBufferMaterialsEndpoint(Broker, View, Endpoint));
		}

		if (Requests.IsEmpty())
		{
			continue;
		}

		// The chain skips these materials too.
		if (Location == BL_SceneColorBeforeFog && ReadsInputUnavailableBeforeFog(View, Material))
		{
			for (const FRequest* Request : Requests)
			{
				Broker.Fail(*Request, EResultCode::BadRequest, INVTEXT("The material reads PostProcessInput1, which isn't available at location Scene Color Before Fog."));
			}
			continue;
		}

		// Pixel local storage keeps the GBuffer on chip, so its textures are never written.
		const EShaderPlatform ShaderPlatform = View.GetShaderPlatform();
		if (IsMobilePlatform(ShaderPlatform) && IsMobileDeferredShadingEnabled(ShaderPlatform) && UsingPixelLocalStorage(ShaderPlatform)
			&& ReadsGBuffer(View, Material))
		{
			for (const FRequest* Request : Requests)
			{
				Broker.Fail(*Request, EResultCode::NotImplemented, INVTEXT("The material reads the GBuffer, which mobile deferred shading with pixel local storage doesn't write."));
			}
			continue;
		}

		// The pass would draw a fallback material in its place, e.g. while the material's shaders compile.
		const FMaterial* MaterialResource = Material.MaterialProxy->GetMaterialNoFallback(View.FeatureLevel);
		if (!MaterialResource || GetPostProcessMaterialToRender(View, MaterialInputs.bManualStencilTest, Material.MaterialProxy) != MaterialResource)
		{
			for (const FRequest* Request : Requests)
			{
				Broker.Fail(*Request, EResultCode::Unavailable, INVTEXT("The material's shaders aren't ready, e.g. they're still compiling."));
			}
			continue;
		}

		// A fixed format, not the chain's: that one varies with settings (e.g. PF_FloatR11G11B10, no alpha), which readers can't all decode.
		MaterialInputs.OutputFormat = RequestedMaterial.Precision == EPostProcessMaterialEndpointPrecision::Float32 ? PF_A32B32G32R32F : PF_FloatRGBA;
		const FScreenPassTexture Buffer = AddStandalonePostProcessMaterialPass(GraphBuilder, View, ViewIndex, MaterialInputs, Material);

		FPostProcessMaterialResponseData Data;
		Data.bBeforeTonemapping = RunsBeforeTonemapping(Material);
		if (Location == BL_SceneColorAfterTonemapping)
		{
			Data.SDRReferredEncoding = State.SDRReferredEncodingAfterTonemapping;
		}
		else if (Location == BL_ReplacingTonemapper)
		{
			// Replaces the tonemapper's output, which is SDR when SDRSceneToHDR converts it to HDR afterwards.
			Data.SDRReferredEncoding = IsSDRSceneInHDROutput(*View.Family) ? ESDRReferredEncoding::BT1886 : ESDRReferredEncoding::None;
		}
		SetTransfer(Data, View, State.SceneColorEncodingAfterTonemapping);

		for (const FRequest* Request : Requests)
		{
			FResponseBuilder Response;
			// Nothing writes the material's output after it ran.
			Response.Textures.Add({ .Name = PostProcess::Endpoints::PostProcessMaterialOutput, .Texture = Buffer, .Flags = EResourceExportFlags::None });
			Response.Data = FInstancedStruct::Make(Data);
			Broker.Respond(GraphBuilder, *Request, MoveTemp(Response));
		}
	}
}

static void FinishPostProcessMaterialEndpoints(const FViewInfo& View, FPostProcessMaterialEndpointState& State)
{
	using namespace UE::Renderer;
	using namespace UE::Renderer::Requests;

	FBroker& Broker = FBroker::Get(View);
	for (const FRequest* Request : State.PendingMaterialRequests)
	{
		Broker.Fail(*Request, EResultCode::Unavailable, LocationDoesNotRunReason);
	}
	State.PendingMaterialRequests.Reset();

	// The locations that ran answered their requests, leaving only those of the locations that didn't run.
	const TArray<FRequestedPostProcessMaterial>& RequestedMaterials = View.GetPostProcessRenderInputs().RequestedMaterials;
	for (const FRequestedPostProcessMaterial& RequestedMaterial : RequestedMaterials)
	{
		for (const FName Endpoint : RequestedMaterial.BufferVisualizationEndpoints)
		{
			for (const FRequest* Request : OfferBufferMaterialsEndpoint(Broker, View, Endpoint))
			{
				Broker.Fail(*Request, EResultCode::Unavailable, LocationDoesNotRunReason);
			}
		}
	}

#if UE_WITH_RENDER_ENDPOINT_DISCOVERY
	// Only requested and shown targets are captured with their materials; list the others without rendering them.
	if (Broker.IsGatheringEndpoints() && GetBufferVisualizationData().IsInitialized())
	{
		TArray<FName, TInlineAllocator<16>> Endpoints;
		GetBufferVisualizationData().ForEachMaterial([&Endpoints](FName MaterialEntryName, const UMaterialInterface* Material)
		{
			Endpoints.Add(BufferMaterials::Endpoints::GetEndpointName(MaterialEntryName));
		});
		for (const FName Endpoint : Endpoints)
		{
			const bool bCaptured = RequestedMaterials.ContainsByPredicate([Endpoint](const FRequestedPostProcessMaterial& RequestedMaterial)
			{
				return RequestedMaterial.BufferVisualizationEndpoints.Contains(Endpoint);
			});
			if (Endpoint.IsNone() || bCaptured)
			{
				continue;
			}

			// A request for it would have been captured, unless its material isn't a post process material.
			for (const FRequest* Request : OfferBufferMaterialsEndpoint(Broker, View, Endpoint))
			{
				Broker.Fail(*Request, EResultCode::Unavailable, INVTEXT("The buffer visualization material isn't a post process material."));
			}
		}
	}
#endif
}

namespace UE::Renderer::PostProcess
{
	/** Owns the views' endpoint states for the render: offers PostProcess.Material before it and fails what's left after it. */
	class FPostProcessMaterialEndpointsExtension : public ISceneExtension
	{
		DECLARE_SCENE_EXTENSION(, FPostProcessMaterialEndpointsExtension);

	public:
		class FRenderer : public ISceneExtensionRenderer
		{
			DECLARE_SCENE_EXTENSION_RENDERER(FRenderer, FPostProcessMaterialEndpointsExtension);

		public:
			using ISceneExtensionRenderer::ISceneExtensionRenderer;

			virtual void PreRender(FRDGBuilder& GraphBuilder) override
			{
				ViewStates.Reset(Views.Num());
				for (const FViewInfo& View : Views)
				{
					ViewStates.Add(BeginPostProcessMaterialEndpoints(View));
				}
			}

			virtual void PostRender(FRDGBuilder& GraphBuilder) override
			{
				for (int32 ViewIndex = 0; ViewIndex < ViewStates.Num(); ++ViewIndex)
				{
					FinishPostProcessMaterialEndpoints(Views[ViewIndex], ViewStates[ViewIndex]);
				}
			}

			FPostProcessMaterialEndpointState& GetViewState(int32 ViewIndex) const
			{
				return ViewStates[ViewIndex];
			}

		private:
			// Post processing gets the scene renderer as const, but answers the requests as it runs.
			mutable TArray<FPostProcessMaterialEndpointState, TInlineAllocator<1>> ViewStates;
		};

		using ISceneExtension::ISceneExtension;

		virtual ISceneExtensionRenderer* CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags) override
		{
			return InSceneRenderer.Views.IsEmpty() ? nullptr : new FRenderer(InSceneRenderer);
		}
	};

	IMPLEMENT_SCENE_EXTENSION(FPostProcessMaterialEndpointsExtension);
}

FPostProcessMaterialEndpointState& GetPostProcessMaterialEndpointState(const FSceneRendererBase& SceneRenderer, int32 ViewIndex)
{
	using UE::Renderer::PostProcess::FPostProcessMaterialEndpointsExtension;
	return SceneRenderer.GetSceneExtensionsRenderers().GetRenderer<FPostProcessMaterialEndpointsExtension::FRenderer>().GetViewState(ViewIndex);
}