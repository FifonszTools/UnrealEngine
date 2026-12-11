// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MeshEdgesRendering.h"
#include "ShowFlags/DebugShowFlags.h"
#include "ShowFlags/LightingShowFlags.h"
#include "ShowFlags/PrimitiveShowFlags.h"
#include "ShowFlags/ViewModeShowFlags.h"
#include "ShowFlags/VisualizeShowFlags.h"
#include "ShowFlags/EditorShowFlags.h"
#include "ShowFlags/PostProcessShowFlags.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "Engine/Scene.h"
#include "SceneInterface.h"
#include "RenderingThread.h"
#include "RHIStaticStates.h"
#include "RendererInterface.h"
#include "Camera/CameraTypes.h"
#include "Shader.h"
#include "TextureResource.h"
#include "StaticBoundShaderState.h"
#include "ScenePrivateBase.h"
#include "PostProcess/SceneRenderTargets.h"
#include "GlobalShader.h"
#include "SceneRenderTargetParameters.h"
#include "SceneRendering.h"
#include "DeferredShadingRenderer.h"
#include "PostProcess/SceneFilterRendering.h"
#include "PostProcess/PostProcessing.h"
#include "LightRendering.h"
#include "Materials/MaterialRenderProxy.h"
#include "Components/SceneCaptureComponent.h"
#include "Components/PlanarReflectionComponent.h"
#include "Containers/ArrayView.h"
#include "PipelineStateCache.h"
#include "ClearQuad.h"
#include "SceneTextureParameters.h"
#include "SceneViewExtension.h"
#include "PixelShaderUtils.h"
#include "LegacyScreenPercentageDriver.h"
#include "ScreenPass.h"
#include "PostProcess/TemporalAA.h"
#include "SceneRenderBuilder.h"
#include "ViewFamilyRenderInputs.h"
#include "SceneCaptureShowFlags.h"

class FComposeMeshEdgesPS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FComposeMeshEdgesPS);
	SHADER_USE_PARAMETER_STRUCT(FComposeMeshEdgesPS, FGlobalShader)

	static const uint32 kMSAASampleCountMaxLog2 = 3; // = log2(MSAASampleCountMax)
	static const uint32 kMSAASampleCountMax = 1 << kMSAASampleCountMaxLog2;
	class FSampleCountDimension : SHADER_PERMUTATION_RANGE_INT("MSAA_SAMPLE_COUNT_LOG2", 0, kMSAASampleCountMaxLog2 + 1);
	using FPermutationDomain = TShaderPermutationDomain<FSampleCountDimension>;

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return FDataDrivenShaderPlatformInfo::GetSupportsDebugViewShaders(Parameters.Platform);
	}
	
	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		const FPermutationDomain PermutationVector(Parameters.PermutationId);
		const int32 SampleCount = 1 << PermutationVector.Get<FSampleCountDimension>();
		OutEnvironment.SetDefine(TEXT("MSAA_SAMPLE_COUNT"), SampleCount);
	}

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D, WireframeColorTexture)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D, WireframeDepthTexture)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D, WireframeBackfaceDepthTexture)
		SHADER_PARAMETER_STRUCT(FScreenPassTextureViewportParameters, Wireframe)

		SHADER_PARAMETER_RDG_TEXTURE(Texture2D, DepthTexture)
		SHADER_PARAMETER_SAMPLER(SamplerState, DepthSampler)
		SHADER_PARAMETER_STRUCT(FScreenPassTextureViewportParameters, Depth)
		SHADER_PARAMETER(FVector2f, DepthTextureJitter)
		SHADER_PARAMETER_ARRAY(FVector4f, SampleOffsetArray, [FComposeMeshEdgesPS::kMSAASampleCountMax])

		SHADER_PARAMETER_STRUCT(FScreenPassTextureViewportParameters, Output)
		
		SHADER_PARAMETER(float, Gamma)
		SHADER_PARAMETER(float, Opacity)
		SHADER_PARAMETER(uint32, bShowBackfaceEdges)
		
		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()
};

IMPLEMENT_GLOBAL_SHADER(FComposeMeshEdgesPS, "/Engine/Private/MeshEdges.usf", "ComposeMeshEdgesPS", SF_Pixel);

class FRenderTargetTexture : public FTexture, public FRenderTarget
{
public:

	FRenderTargetTexture(FRHITextureCreateDesc InDesc)
	: Desc(InDesc)
	{}

	virtual void InitRHI(FRHICommandListBase& RHICmdList) override
	{
		// Create the sampler state RHI resource.
		FSamplerStateInitializerRHI SamplerStateInitializer
		(
			SF_Bilinear,
			AM_Clamp,
			AM_Clamp,
			AM_Clamp
		);
		SamplerStateRHI = GetOrCreateSamplerState(SamplerStateInitializer);

		RenderTargetTextureRHI = TextureRHI = RHICmdList.CreateTexture(Desc);
	}

	virtual uint32 GetSizeX() const override
	{
		return Desc.GetSize().X;
	}

	virtual uint32 GetSizeY() const override
	{
		return Desc.GetSize().Y;
	}

	virtual FIntPoint GetSizeXY() const override { return FIntPoint(GetSizeX(), GetSizeY()); }

	virtual float GetDisplayGamma() const override { return 1.0f; }

	virtual FString GetFriendlyName() const override { return Desc.DebugName; }

private:
	FRHITextureCreateDesc Desc;
};

class FMeshEdgesViewFamilyData : public ISceneViewFamilyExtentionData
{
public:
	~FMeshEdgesViewFamilyData()
	{
		if (WireframeColor)
		{
			WireframeColor->ReleaseResource();
		}

		if (WireframeDepth)
		{
			WireframeDepth->ReleaseResource();
		}

		if (WireframeBackfaceDepth)
		{
			WireframeBackfaceDepth->ReleaseResource();
		}
	}

	inline static const TCHAR* const GSubclassIdentifier = TEXT("FMeshEdgesViewFamilyData");
	virtual const TCHAR* GetSubclassIdentifier() const override
	{
		return GSubclassIdentifier;
	}

	void CreateRenderTargets(ERHIFeatureLevel::Type FeatureLevel, FIntPoint DesiredBufferSize, bool bCreateBackfaceTarget)
	{
		int NumMSAASamples = FSceneTexturesConfig::GetEditorPrimitiveNumSamples(FeatureLevel);

		FRHITextureCreateDesc ColorDesc = FRHITextureCreateDesc::Create2D(TEXT("MeshEdgesRenderTarget"))
			.SetExtent(DesiredBufferSize)
			.SetFormat(PF_B8G8R8A8)
			.SetClearValue(FClearValueBinding::Transparent)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource)
			.SetInitialState(ERHIAccess::SRVMask)
			.SetNumSamples(NumMSAASamples);

		FRHITextureCreateDesc DepthDesc = FRHITextureCreateDesc::Create2D(TEXT("MeshEdgesDepthRenderTarget"))
			.SetExtent(DesiredBufferSize)
			.SetFormat(PF_DepthStencil)
			.SetClearValue(FClearValueBinding::DepthFar)
			.SetFlags(ETextureCreateFlags::DepthStencilTargetable | ETextureCreateFlags::ShaderResource)
			.SetInitialState(ERHIAccess::SRVMask)
			.SetNumSamples(NumMSAASamples);

		WireframeColor = MakeUnique<FRenderTargetTexture>(ColorDesc);
		WireframeDepth = MakeUnique<FRenderTargetTexture>(DepthDesc);

		if (bCreateBackfaceTarget)
		{
			FRHITextureCreateDesc BackfaceDepthDesc = FRHITextureCreateDesc::Create2D(TEXT("MeshEdgesBackfaceDepthRenderTarget"))
				.SetExtent(DesiredBufferSize)
				.SetFormat(PF_DepthStencil)
				.SetClearValue(FClearValueBinding::DepthFar)
				.SetFlags(ETextureCreateFlags::DepthStencilTargetable | ETextureCreateFlags::ShaderResource)
				.SetInitialState(ERHIAccess::SRVMask)
				.SetNumSamples(NumMSAASamples);

			WireframeBackfaceDepth = MakeUnique<FRenderTargetTexture>(BackfaceDepthDesc);
		}
		else
		{
			WireframeBackfaceDepth.Reset();
		}
	}

	TUniquePtr<FRenderTargetTexture> WireframeColor;
	TUniquePtr<FRenderTargetTexture> WireframeDepth;
	TUniquePtr<FRenderTargetTexture> WireframeBackfaceDepth;
	TArray<FIntRect> ViewRects;
	TArray<FMeshEdgesViewSettings> ViewSettings;
	FMeshEdgesViewFamilySettings ViewFamilySettings = {};
};

const FMeshEdgesViewSettings& GetMeshEdgesViewSettings(const FSceneViewFamily& ViewFamily, int ViewIndex)
{
	FMeshEdgesViewFamilyData* FamilyData = const_cast<FSceneViewFamily&>(ViewFamily).GetOrCreateExtentionData<FMeshEdgesViewFamilyData>();

	// Init on first access, and handles edge-case where viewcount has changed since last access.
	if (ViewIndex >= FamilyData->ViewSettings.Num())
	{
		FamilyData->ViewSettings.SetNum(ViewFamily.Views.Num());
	}

	return FamilyData->ViewSettings[ViewIndex];
}

static int FindViewIndex(const FSceneView& View)
{
	if (!View.Family)
	{
		return INDEX_NONE;
	}

	for (int ViewIndex = 0; ViewIndex < View.Family->Views.Num(); ViewIndex++)
	{
		if (View.Family->Views[ViewIndex] == &View)
		{
			return ViewIndex;
		}
	}
	return INDEX_NONE;
}

const FMeshEdgesViewSettings& GetMeshEdgesViewSettings(const FSceneView& View)
{
	check(View.Family);

	int ViewIndex = FindViewIndex(View);
	if (ViewIndex == INDEX_NONE) { ViewIndex = 0; }

	return GetMeshEdgesViewSettings(*View.Family, ViewIndex);
}

FMeshEdgesViewSettings& GetMeshEdgesViewSettings(FSceneView& View)
{
	return const_cast<FMeshEdgesViewSettings&>(GetMeshEdgesViewSettings(AsConst(View)));
}

const FMeshEdgesViewFamilySettings& GetMeshEdgesViewFamilySettings(const FSceneViewFamily& ViewFamily)
{
	FMeshEdgesViewFamilyData* FamilyData = const_cast<FSceneViewFamily&>(ViewFamily).GetOrCreateExtentionData<FMeshEdgesViewFamilyData>();
	return FamilyData->ViewFamilySettings;
}

FMeshEdgesViewFamilySettings& GetMeshEdgesViewFamilySettings(FSceneViewFamily& ViewFamily)
{
	return const_cast<FMeshEdgesViewFamilySettings&>(GetMeshEdgesViewFamilySettings(AsConst(ViewFamily)));
}

void RenderMeshEdges(FSceneViewFamily& InViewFamily);

class FMeshEdgesExtension : public FSceneViewExtensionBase
{
public:
	FMeshEdgesExtension( const FAutoRegister& AutoRegister)
	: FSceneViewExtensionBase( AutoRegister )
	{
		FCoreDelegates::OnEnginePreExit.AddLambda([]()
			{ 
				Instance = nullptr;
			});
	}

	virtual void PostCaptureViewFamily(FSceneViewFamily& InViewFamily) override
	{
		RenderMeshEdges(InViewFamily);
	}

	inline static TSharedPtr<FMeshEdgesExtension,ESPMode::ThreadSafe> Instance = nullptr;
};

void InitMeshEdgesViewExtension()
{
	FMeshEdgesExtension::Instance = FSceneViewExtensions::NewExtension<FMeshEdgesExtension>(); 
}

void CopyViewFamily(const FSceneViewFamily& SrcViewFamily, FSceneViewFamily& ViewFamily)
{
	ViewFamily.FrameNumber = SrcViewFamily.FrameNumber;
	ViewFamily.FrameCounter = SrcViewFamily.FrameCounter;
	ViewFamily.ViewExtensions = GEngine->ViewExtensions->GatherActiveExtensions(FSceneViewExtensionContext(SrcViewFamily.Scene));

	for (int32 ViewIndex = 0; ViewIndex < SrcViewFamily.Views.Num(); ++ViewIndex)
	{
		const FSceneView* SrcSceneView = SrcViewFamily.Views[ViewIndex];
		if (ensure(SrcSceneView))
		{
			FSceneViewInitOptions ViewInitOptions = SrcSceneView->SceneViewInitOptions;
			ViewInitOptions.ViewFamily = &ViewFamily;
			ViewInitOptions.ViewLocation = SrcSceneView->ViewLocation;
			ViewInitOptions.ViewRotation = SrcSceneView->ViewRotation;

			// Reset to avoid incorrect culling problems
			ViewInitOptions.SceneViewStateInterface = FSceneViewInitOptions{}.SceneViewStateInterface;
		
			FSceneView* View = new FSceneView(ViewInitOptions);
			ViewFamily.Views.Emplace(View);
		}
	}
}

static void SetupCaptureViewFamily(const FSceneViewFamily& ViewFamily, const FMeshEdgesViewFamilySettings& Settings, FSceneViewFamilyContext& Context)
{
	CopyViewFamily(ViewFamily, Context);
	Context.SceneCaptureSource = SCS_SceneColorSceneDepth;

	// Use the same resolution scale as main view, so the buffers align pixel-perfect.
	// If the main view is low-res this affects the wireframe quality, so the main view should be 100% ideally
	Context.SetScreenPercentageInterface(ViewFamily.GetScreenPercentageInterface()->Fork_AnyThread(Context));

	Settings.OnBeforeWireframeRender(Context);
}

static FViewFamilyRenderInputs* CreateRenderInputs(FSceneRenderBuilder& SceneRenderBuilder, FSceneViewFamilyContext& CaptureViewFamily,	bool bReverseCulling)
{
	FViewFamilyRenderInputs* RenderInputs = SceneRenderBuilder.CreateRenderInputs(&CaptureViewFamily);

	for (const FSceneViewExtensionRef& Extension : CaptureViewFamily.ViewExtensions)
	{
		Extension->SetupViewFamily(CaptureViewFamily);
	}

	for (FViewRenderInputs& ViewInputs : RenderInputs->Views)
	{
		FSceneView& View = *ViewInputs.View;
		View.bAllowTemporalJitter = false;
		View.PrimaryScreenPercentageMethod = EPrimaryScreenPercentageMethod::RawOutput;

		if (bReverseCulling)
		{
			View.bReverseCulling = !View.bReverseCulling;
		}

		for (const FSceneViewExtensionRef& Extension : CaptureViewFamily.ViewExtensions)
		{
			Extension->SetupView(CaptureViewFamily, View);
		}
	}

	return RenderInputs;
}

static FSceneRenderFunction MakeSceneRenderFunction(FMeshEdgesViewFamilyData* ViewFamilyData, 
	FRenderTargetTexture* ColorTarget, FRenderTargetTexture* DepthTarget)
{
	return [ViewFamilyData, ColorTarget, DepthTarget] (FRDGBuilder& GraphBuilder, const FSceneRenderFunctionInputs& Inputs)
	{
		ColorTarget->InitResource(GraphBuilder.RHICmdList);
		DepthTarget->InitResource(GraphBuilder.RHICmdList);

		Inputs.Renderer->Render(GraphBuilder, Inputs.SceneUpdateInputs);

		for (const FViewInfo& ViewInfo : Inputs.Renderer->Views)
		{
			const int ViewIndex = FindViewIndex(ViewInfo);
			if (ViewIndex != INDEX_NONE)
			{
				ViewFamilyData->ViewRects[ViewIndex] = ViewInfo.ViewRect;
			}
		}

		return true;
	};
}

void RenderMeshEdges(FSceneViewFamily& ViewFamily)
{
	if (!ViewFamily.EngineShowFlags.As<FEditorShowFlags>().MeshEdges || ViewFamily.EngineShowFlags.As<FEditorShowFlags>().HitProxies)
	{
		return;
	}

	FMeshEdgesViewFamilyData* ViewFamilyData = ViewFamily.GetOrCreateExtentionData<FMeshEdgesViewFamilyData>();
	const FMeshEdgesViewFamilySettings& Settings = ViewFamilyData->ViewFamilySettings;

	bool bShowBackfaceEdges = false;
	for (int32 ViewIndex = 0; ViewIndex < ViewFamily.Views.Num(); ++ViewIndex)
	{
		bShowBackfaceEdges |= GetMeshEdgesViewSettings(ViewFamily, ViewIndex).bShowBackfaceEdges;
	}

	ERHIFeatureLevel::Type FeatureLevel = ViewFamily.GetFeatureLevel();
	FIntPoint DesiredBufferSize = FSceneRenderer::GetDesiredInternalBufferSize(ViewFamily);
	ViewFamilyData->CreateRenderTargets(FeatureLevel, DesiredBufferSize, bShowBackfaceEdges);

	FEngineShowFlags WireframeShowFlags = ViewFamily.EngineShowFlags;
	{
		// Render a wireframe view
		WireframeShowFlags.AsMutable<FPrimitiveShowFlags>().SetWireframe(true);

		// Copy the MSAA wireframe view only, don't copy other scene elements
		WireframeShowFlags.AsMutable<FSceneCaptureShowFlags>().CopySceneDepth = false;

		// Disable rendering of elements that are not needed
		WireframeShowFlags.AsMutable<FEditorShowFlags>().SetMeshEdges(false);
		WireframeShowFlags.AsMutable<FLightingShowFlags>().SetLighting(false);
		WireframeShowFlags.AsMutable<FLightingShowFlags>().SetLightFunctions(false);
		WireframeShowFlags.AsMutable<FLightingShowFlags>().SetGlobalIllumination(false);
		WireframeShowFlags.AsMutable<FLightingShowFlags>().SetLumenGlobalIllumination(false);
		WireframeShowFlags.AsMutable<FLightingShowFlags>().SetLumenReflections(false);
		WireframeShowFlags.AsMutable<FLightingShowFlags>().SetDynamicShadows(false);
		WireframeShowFlags.AsMutable<FLightingShowFlags>().SetCapsuleShadows(false);
		WireframeShowFlags.AsMutable<FLightingShowFlags>().SetDistanceFieldAO(false);
		WireframeShowFlags.AsMutable<FLightingShowFlags>().SetFog(false);
		WireframeShowFlags.AsMutable<FLightingShowFlags>().SetVolumetricFog(false);
		WireframeShowFlags.AsMutable<FLightingShowFlags>().SetCloud(false);
		WireframeShowFlags.AsMutable<FPrimitiveShowFlags>().SetDecals(false);
		WireframeShowFlags.AsMutable<FCoreShowFlags>().SetAtmosphere(false);
		WireframeShowFlags.AsMutable<FPostProcessShowFlags>().SetPostProcessing(false);
		WireframeShowFlags.AsMutable<FDebugShowFlags>().SetCompositeDebugPrimitives(false);
		WireframeShowFlags.AsMutable<FEditorShowFlags>().SetAuthoringOverlay(false);
		WireframeShowFlags.AsMutable<FEditorShowFlags>().SetGrid(false);
		WireframeShowFlags.AsMutable<FDebugShowFlags>().SetShaderPrint(false);
		WireframeShowFlags.AsMutable<FPostProcessShowFlags>().SetLensDistortion(false);
		//WireframeShowFlags.SetScreenPercentage(false);
		//WireframeShowFlags.SetTranslucency(false);
		WireframeShowFlags.AsMutable<FLightingShowFlags>().SetPathTracing(false);
		WireframeShowFlags.AsMutable<FViewModeShowFlags>().SetRayTracingDebug(false);
		WireframeShowFlags.AsMutable<FVisualizeShowFlags>().SetVisualizeGPUSkinCache(false);
	}

	// A separate pass is needed for backface edges: 
	// reverse culling is the only culling control Nanite supports (NANITE_VIEW_FLAG_REVERSE_CULLING)
	TUniquePtr<FSceneViewFamilyContext> BackfaceCaptureViewFamily;
	if (bShowBackfaceEdges)
	{
		BackfaceCaptureViewFamily = MakeUnique<FSceneViewFamilyContext>(
			FSceneViewFamily::ConstructionValues(
					ViewFamilyData->WireframeColor.Get(),
					ViewFamily.Scene,
					WireframeShowFlags)
				.SetRenderTargetDepth(ViewFamilyData->WireframeBackfaceDepth.Get())
				.SetResolveScene(true)
				.SetRealtimeUpdate(true)
				.SetTime(ViewFamily.Time)
		);
	}

	FSceneViewFamilyContext CaptureViewFamily(
		FSceneViewFamily::ConstructionValues(
				ViewFamilyData->WireframeColor.Get(), 
				ViewFamily.Scene, 
				WireframeShowFlags)
			.SetRenderTargetDepth(ViewFamilyData->WireframeDepth.Get())
			.SetResolveScene(true)
			.SetRealtimeUpdate(true)
			.SetTime(ViewFamily.Time)
	);

	FSceneRenderBuilder SceneRenderBuilder(ViewFamily.Scene);
	ON_SCOPE_EXIT
	{
		SceneRenderBuilder.Execute();
	};

	ViewFamilyData->ViewRects.SetNumZeroed(ViewFamily.Views.Num());

	if (bShowBackfaceEdges)
	{
		SetupCaptureViewFamily(ViewFamily, Settings, *BackfaceCaptureViewFamily);
		FViewFamilyRenderInputs* BackfaceRenderInputs = CreateRenderInputs(SceneRenderBuilder, *BackfaceCaptureViewFamily, /*bReverseCulling=*/true);
		SceneRenderBuilder.AddRenderer(BackfaceRenderInputs, TEXT("RenderMeshEdgesBackface"),
			MakeSceneRenderFunction(ViewFamilyData, ViewFamilyData->WireframeColor.Get(), ViewFamilyData->WireframeBackfaceDepth.Get()));
	}

	SetupCaptureViewFamily(ViewFamily, Settings, CaptureViewFamily);
	FViewFamilyRenderInputs* FrontRenderInputs = CreateRenderInputs(SceneRenderBuilder, CaptureViewFamily, /*bReverseCulling=*/false);
	SceneRenderBuilder.AddRenderer(FrontRenderInputs, TEXT("RenderMeshEdges"),
		MakeSceneRenderFunction(ViewFamilyData, ViewFamilyData->WireframeColor.Get(), ViewFamilyData->WireframeDepth.Get()));
}

void ComposeMeshEdges(FRDGBuilder& GraphBuilder,
                        const FViewInfo& View,
                        FScreenPassRenderTarget& EditorPrimitivesColor,
                        FScreenPassRenderTarget& EditorPrimitivesDepth)
{
	check(View.Family);
	const FSceneViewFamily& ViewFamily = *View.Family;
	if (!ViewFamily.EngineShowFlags.As<FEditorShowFlags>().MeshEdges)
	{
		return;
	}

	int ViewIndex = FindViewIndex(View);
	if (ViewIndex == INDEX_NONE)
	{
		// Could not find view
		return;
	}

	if (ViewIndex >= ViewFamily.Views.Num())
	{
		// View was not found in its own ViewFamily (?), let's abort.
		return;
	}

	const FMeshEdgesViewFamilyData* ViewFamilyData = ViewFamily.GetExtentionData<FMeshEdgesViewFamilyData>();
	check(ViewFamilyData); // should have been created in RenderMeshEdges
	if (ViewFamilyData->ViewRects.Num() == 0)
	{
		// Cannot compose if the prepass did not render
		return;
	}
	check(ViewFamilyData->ViewRects.Num() > ViewIndex);
	check(ViewFamilyData->WireframeColor);
	check(ViewFamilyData->WireframeDepth);
	const FMeshEdgesViewSettings& ViewSettings = GetMeshEdgesViewSettings(ViewFamily, ViewIndex);

	FRenderTargetTexture& WireframeTextureColor = *ViewFamilyData->WireframeColor;
	FRenderTargetTexture& WireframeTextureDepth = *ViewFamilyData->WireframeDepth;

	const bool bUseBackfaceEdges = ViewSettings.bShowBackfaceEdges && ViewFamilyData->WireframeBackfaceDepth.IsValid();
	FRenderTargetTexture& WireframeBackfaceTextureDepth = bUseBackfaceEdges ? *ViewFamilyData->WireframeBackfaceDepth : WireframeTextureDepth;
	const FIntRect& WireframeViewRect = ViewFamilyData->ViewRects[ViewIndex];
	const FSceneTextures& SceneTextures = View.GetSceneTextures();
	FScreenPassTexture SceneDepth(SceneTextures.Depth.Resolve, View.ViewRect);
	const uint32 NumMSAASamples = SceneTextures.Config.EditorPrimitiveNumSamples;
	FRHISamplerState* PointClampSampler = TStaticSamplerState<SF_Point, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();

	FComposeMeshEdgesPS::FParameters* PassParameters = GraphBuilder.AllocParameters<FComposeMeshEdgesPS::FParameters>();
	
	PassParameters->WireframeColorTexture = RegisterExternalTexture(GraphBuilder, WireframeTextureColor.TextureRHI, *WireframeTextureColor.GetFriendlyName());
	PassParameters->WireframeDepthTexture = RegisterExternalTexture(GraphBuilder, WireframeTextureDepth.TextureRHI, *WireframeTextureDepth.GetFriendlyName());
	PassParameters->WireframeBackfaceDepthTexture = RegisterExternalTexture(GraphBuilder, WireframeBackfaceTextureDepth.TextureRHI, *WireframeBackfaceTextureDepth.GetFriendlyName());
	PassParameters->Wireframe = GetScreenPassTextureViewportParameters(FScreenPassTextureViewport(WireframeViewRect));
	PassParameters->Depth = GetScreenPassTextureViewportParameters(FScreenPassTextureViewport(SceneDepth));
	PassParameters->Output = GetScreenPassTextureViewportParameters(FScreenPassTextureViewport(EditorPrimitivesColor));
	PassParameters->DepthTexture = SceneDepth.Texture;
	PassParameters->DepthSampler = PointClampSampler;
	PassParameters->DepthTextureJitter = FVector2f(View.TemporalJitterPixels);
	PassParameters->Gamma = GEngine->DisplayGamma;
	PassParameters->Opacity = ViewSettings.Opacity;
	PassParameters->bShowBackfaceEdges = bUseBackfaceEdges ? 1 : 0;

	for (int32 i = 0; i < int32(NumMSAASamples); i++)
	{
		PassParameters->SampleOffsetArray[i].X = GetMSAASampleOffsets(NumMSAASamples, i).X;
		PassParameters->SampleOffsetArray[i].Y = GetMSAASampleOffsets(NumMSAASamples, i).Y;
	}

	PassParameters->RenderTargets[0] = EditorPrimitivesColor.GetRenderTargetBinding();
	PassParameters->RenderTargets.DepthStencil = FDepthStencilBinding(EditorPrimitivesDepth.Texture, EditorPrimitivesDepth.LoadAction, EditorPrimitivesDepth.LoadAction, FExclusiveDepthStencil::DepthWrite);

	const int MSAASampleCountDim = FMath::FloorLog2(NumMSAASamples);

	FComposeMeshEdgesPS::FPermutationDomain PermutationVector;
	PermutationVector.Set<FComposeMeshEdgesPS::FSampleCountDimension>(MSAASampleCountDim);

	check(View.ShaderMap);
	const TShaderRef<FComposeMeshEdgesPS> PixelShader = View.ShaderMap->GetShader<FComposeMeshEdgesPS>(PermutationVector);

	FIntRect Viewport = EditorPrimitivesColor.ViewRect;

	FRHIBlendState* BlendState = TStaticBlendState<CW_RGBA>::GetRHI();
	FRHIDepthStencilState* DepthStencilState = TStaticDepthStencilState<true, CF_DepthNearOrEqual>::GetRHI();

	FPixelShaderUtils::AddFullscreenPass(GraphBuilder, View.ShaderMap, RDG_EVENT_NAME("ComposeMeshEdges"), PixelShader, PassParameters, Viewport, BlendState, nullptr, DepthStencilState);
}

