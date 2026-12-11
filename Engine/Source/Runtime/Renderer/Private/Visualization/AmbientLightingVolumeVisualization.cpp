// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AmbientLightingVolumeVisualization.h"
#include "ShowFlags/VisualizeShowFlags.h"
#include "ShowFlags/EditorShowFlags.h"
#include "RenderTargetViewModeCompositor.h"

#if UE_WITH_RENDER_VISUALIZATION

#include "AmbientLightingVolumeRendering.h"
#include "AmbientLightingVolumeSceneProxy.h"
#include "CanvasTypes.h"
#include "ElementDrawer.h"
#include "Engine/Engine.h"
#include "GlobalShader.h"
#include "PixelShaderUtils.h"
#include "PostProcess/DisplayComposite.h"
#include "PostProcess/PostProcessEndpoints.h"
#include "PrimitiveDrawingUtils.h"
#include "ReflectionEnvironmentSceneExtension.h"
#include "RenderBroker.h"
#include "RenderGraphBuilder.h"
#include "SceneExtensions.h"
#include "ScenePrivate.h"
#include "SceneRendering.h"
#include "ScreenPass.h"
#include "UnrealEngine.h"

#define LOCTEXT_NAMESPACE "AmbientLightingVolumeVisualization"

/** Classifies each pixel by how the world culling voxels treat it, see ALV_VIS_CLASSIFICATION_*. */
class FAmbientLightingVolumeWorldCullingClassifyPS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FAmbientLightingVolumeWorldCullingClassifyPS);
	SHADER_USE_PARAMETER_STRUCT(FAmbientLightingVolumeWorldCullingClassifyPS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
		SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FAmbientLightingVolumeUniformParameters, ALV)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float>, SceneDepthTexture)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<float4>, AmbientLightingVolumeCullingDataBuffer)
		SHADER_PARAMETER(FIntPoint, ViewRectMin)
		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return ProjectSupportsAmbientLightingVolumes(Parameters.Platform) && AllowDebugViewmodes(Parameters.Platform);
	}

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("ALV_VIS_WORLDCULLING_CLASSIFY_PS"), 1);
		OutEnvironment.SetRenderTargetOutputFormat(0, PF_R16_UINT);
	}
};

IMPLEMENT_GLOBAL_SHADER(FAmbientLightingVolumeWorldCullingClassifyPS, "/Engine/Private/AmbientLightingVolumes/AmbientLightingVolumeVis.usf", "AmbientLightingVolumeWorldCullingClassifyPS", SF_Pixel);

/** Draws the classification of AmbientLightingVolume.WorldCulling in the colors of the view mode. */
class FAmbientLightingVolumeWorldCullingVisualizePS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FAmbientLightingVolumeWorldCullingVisualizePS);
	SHADER_USE_PARAMETER_STRUCT(FAmbientLightingVolumeWorldCullingVisualizePS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D<uint>, ClassificationTexture)
		SHADER_PARAMETER(FIntPoint, ClassificationMin)
		SHADER_PARAMETER(FIntPoint, ClassificationSize)
		SHADER_PARAMETER(FVector2f, OutputToClassificationScale)
		SHADER_PARAMETER(FVector2f, OutputToClassificationBias)
		SHADER_PARAMETER(uint32, MaxVoxelInstanceCount)
		SHADER_PARAMETER(uint32, bMissingLightingAlternateColor)
		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return ProjectSupportsAmbientLightingVolumes(Parameters.Platform) && AllowDebugViewmodes(Parameters.Platform);
	}

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("ALV_VIS_WORLDCULLING_VISUALIZE_PS"), 1);
	}
};

IMPLEMENT_GLOBAL_SHADER(FAmbientLightingVolumeWorldCullingVisualizePS, "/Engine/Private/AmbientLightingVolumes/AmbientLightingVolumeVis.usf", "AmbientLightingVolumeWorldCullingVisualizePS", SF_Pixel);

namespace UE::Renderer::AmbientLightingVolume
{
	namespace
	{
		// Hue 170 (blue) to 0 (red).
		constexpr float LowestPriorityHue = 170.0f;
		constexpr float HighestPriorityHue = 0.0f;

		// Scale applied to volumes that never reached the GPU instance buffer.
		constexpr float DroppedVolumeColorScale = 0.25f;

		/** The color of a volume of the given priority, for the range of priorities in the scene. */
		FLinearColor GetPriorityColor(int32 Priority, int32 MinPriority, int32 MaxPriority)
		{
			check(MaxPriority >= MinPriority);

			// If MaxPriority == MinPriority, then all volumes in the scene share a priority. Default to the middle hue.
			// Saturate so a Priority outside the range cannot push the hue outside [HighestPriorityHue, LowestPriorityHue] and wrap the uint8.
			const float Alpha = (MaxPriority > MinPriority) ? FMath::Clamp(float(Priority - MinPriority) / float(MaxPriority - MinPriority), 0.0f, 1.0f) : 0.5f;
			const uint8 Hue = uint8(FMath::RoundToInt(FMath::Lerp(LowestPriorityHue, HighestPriorityHue, Alpha)));

			FLinearColor Color = FLinearColor::MakeFromHSV8(Hue, 0xFF, 0xFF);
			Color.A = 1.0f;
			return Color;
		}

		FAmbientLightingVolumePriorityResponseData GetPriorityData(const FScene& Scene, const FViewInfo& View)
		{
			const FReflectionEnvironmentSceneExtension& ReflectionExtension = Scene.GetExtension<FReflectionEnvironmentSceneExtension>();
			TConstArrayView<FAmbientLightingVolumeSceneProxy*> AmbientLightingVolumes = ReflectionExtension.GetAmbientLightingVolumes();
			FAmbientLightingVolumePriorityResponseData Data;
			Data.TotalCount = AmbientLightingVolumes.Num();
			Data.SubmittedCount = View.AmbientLightingVolumeViewData.GPUInstanceCount;
			Data.BudgetCulledCount = View.AmbientLightingVolumeViewData.BudgetCulledInstanceCount;
			Data.MaxInstanceCount = GetAmbientLightingVolumeMaxInstanceCount();

			if (Data.TotalCount > 0)
			{
				Data.MinPriority = MAX_int32;
				Data.MaxPriority = MIN_int32;
				for (const FAmbientLightingVolumeSceneProxy* Proxy : AmbientLightingVolumes)
				{
					Data.MinPriority = FMath::Min(Data.MinPriority, Proxy->VolumeSortPriority);
					Data.MaxPriority = FMath::Max(Data.MaxPriority, Proxy->VolumeSortPriority);
				}
			}

			// ALVs with CaptureSource=SpecifiedCubemap can share a cubemap array slot if multiple reference the same source
			// cubemap UTexture and have the same SourceCubemapAngle and bApplyDiffuse.
			const FReflectionEnvironmentSceneData& ReflectionSceneData = ReflectionExtension.ReflectionSceneData;
			Data.SharedCubemapSlotCount = ReflectionSceneData.SharedCubemapSlots.Num();
			for (const TPair<FXxHash64, FReflectionEnvironmentSceneData::FSharedCubemapSlot>& Pair : ReflectionSceneData.SharedCubemapSlots)
			{
				Data.SharedCubemapMemberCount += Pair.Value.Members.Num();
			}
			Data.CubemapArraySlotsUsed = ReflectionSceneData.CubemapArraySlotsUsed.CountSetBits();
			Data.CubemapArraySlotsMax = ReflectionSceneData.CubemapArray.IsValid() ? ReflectionSceneData.CubemapArray.GetMaxRegularCubemaps() : 0;
			return Data;
		}

		/** Draws the scene's volumes as wireframes, at output resolution so the lines stay sharp. */
		FScreenPassTexture AddWireframesPasses(FRDGBuilder& GraphBuilder, const FScene& Scene, FViewInfo& View, const TBitArray<>& SubmittedMask, const FAmbientLightingVolumePriorityResponseData& Data)
		{
			FElementDrawer& ElementDrawer = *View.Allocator.Create<FElementDrawer>(View);

			TConstArrayView<FAmbientLightingVolumeSceneProxy*> AmbientLightingVolumes = Scene.GetExtension<FReflectionEnvironmentSceneExtension>().GetAmbientLightingVolumes();
			for (int32 VolumeIndex = 0; VolumeIndex < AmbientLightingVolumes.Num(); ++VolumeIndex)
			{
				const FAmbientLightingVolumeSceneProxy* Proxy = AmbientLightingVolumes[VolumeIndex];

				FLinearColor Color = GetPriorityColor(Proxy->VolumeSortPriority, Data.MinPriority, Data.MaxPriority);
				if (!SubmittedMask.IsValidIndex(VolumeIndex) || !SubmittedMask[VolumeIndex])
				{
					Color *= DroppedVolumeColorScale;
					Color.A = 1.0f;
				}

				if (Proxy->VolumeShape == EAmbientLightingVolumeShape::Sphere)
				{
					DrawWireSphereAutoSides(&ElementDrawer, Proxy->VolumeTransform, Color, 1.0f, SDPG_Foreground);
				}
				else
				{
					DrawWireBox(&ElementDrawer, Proxy->VolumeTransform.ToMatrixWithScale(), FBox::BuildAABB(FVector::Zero(), FVector::One()), Color, SDPG_Foreground);
				}
			}

			const FIntPoint Size = View.UnscaledViewRect.Size();
			const FRDGTextureDesc Desc = FRDGTextureDesc::Create2D(Size, PF_FloatRGBA, FClearValueBinding::Transparent, TexCreate_ShaderResource | TexCreate_RenderTargetable);
			FRDGTextureRef Texture = GraphBuilder.CreateTexture(Desc, TEXT("AmbientLightingVolume.Wireframes"));

			AddElementDrawerPasses(GraphBuilder, View, ElementDrawer, FScreenPassRenderTarget(Texture, FIntRect(FIntPoint::ZeroValue, Size), ERenderTargetLoadAction::EClear));
			return FScreenPassTexture(Texture);
		}

		void RespondToPriorityRequests(FRDGBuilder& GraphBuilder, const FScene& Scene, FViewInfo& View, const TBitArray<>& SubmittedMask)
		{
			using namespace UE::Renderer::Requests;
			static const FText Description = INVTEXT(
				"The scene's ambient lighting volumes, drawn as wireframes colored by authored priority from blue (lowest) to red (highest),\n"
				"darkened when not submitted to the GPU.\n"
				"Wireframes: linear premultiplied RGBA16F at output resolution, with coverage in alpha. Missing when the scene has no volume.\n"
				"Data: the priority range and the instance budget.");

			FBroker& Broker = FBroker::Get(View);
			const TConstArrayView<const FRequest*> Requests = Broker.Offer(View, { .EndpointName = PriorityEndpoint, .PrimaryOutput = PriorityEndpointOutput, .Description = Description });
			if (Requests.IsEmpty())
			{
				return;
			}

			const FAmbientLightingVolumePriorityResponseData Data = GetPriorityData(Scene, View);
			const FScreenPassTexture Wireframes = Data.TotalCount > 0 ? AddWireframesPasses(GraphBuilder, Scene, View, SubmittedMask, Data) : FScreenPassTexture();

			for (const FRequest* Request : Requests)
			{
				FResponseBuilder Response;
				if (Wireframes.IsValid())
				{
					// Not copied: nothing draws into the wireframes afterwards.
					Response.Textures.Add({ .Name = PriorityEndpointOutput, .Texture = Wireframes, .Flags = EResourceExportFlags::None });
				}
				Response.Data = FInstancedStruct::Make(Data);
				Broker.Respond(GraphBuilder, *Request, MoveTemp(Response));
			}
		}

		FScreenPassTexture AddClassifyPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, FRDGTextureRef SceneDepth)
		{
			const FIntPoint ViewSize = View.ViewRect.Size();
			const FRDGTextureDesc Desc = FRDGTextureDesc::Create2D(ViewSize, PF_R16_UINT, FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_RenderTargetable);
			FRDGTextureRef Texture = GraphBuilder.CreateTexture(Desc, TEXT("AmbientLightingVolume.WorldCullingClassification"));

			FAmbientLightingVolumeWorldCullingClassifyPS::FParameters* PassParameters = GraphBuilder.AllocParameters<FAmbientLightingVolumeWorldCullingClassifyPS::FParameters>();
			PassParameters->View = GetShaderBinding(View.ViewUniformBuffer);
			PassParameters->ALV = View.AmbientLightingVolumeViewData.UniformBuffer;
			PassParameters->SceneDepthTexture = SceneDepth;
			PassParameters->AmbientLightingVolumeCullingDataBuffer = View.AmbientLightingVolumeViewData.GPUInstanceCullingDataBufferSRV;
			PassParameters->ViewRectMin = View.ViewRect.Min;
			PassParameters->RenderTargets[0] = FRenderTargetBinding(Texture, ERenderTargetLoadAction::ENoAction);

			TShaderMapRef<FAmbientLightingVolumeWorldCullingClassifyPS> PixelShader(View.ShaderMap);
			FPixelShaderUtils::AddFullscreenPass(GraphBuilder, View.ShaderMap, RDG_EVENT_NAME("WorldCullingClassification"), PixelShader, PassParameters, FIntRect(FIntPoint::ZeroValue, ViewSize));
			return FScreenPassTexture(Texture);
		}

		void RespondToWorldCullingRequests(FRDGBuilder& GraphBuilder, const FViewInfo& View)
		{
			using namespace UE::Renderer::Requests;
			static const FText Description = INVTEXT(
				"How the ambient lighting volume world culling voxels treat each pixel.\n"
				"Classification: R16_UINT at render resolution, 0 for sky and pixels outside the culling grid, otherwise:\n"
				" bits 0-7: volume count of the pixel's voxel, clamped to 255\n"
				" bit 8: inside the culling grid (always set)\n"
				" bit 9: a volume dropped from the voxel covers the pixel, so its lighting is missing\n"
				" bit 10: the voxel dropped volumes\n"
				" bit 11: the pixel is on a voxel face\n"
				" bits 12-15: 0\n"
				"Classification is missing when no volume is submitted to the GPU.\n"
				"Data: the instance count and voxel capacity.");

			FBroker& Broker = FBroker::Get(View);
			const TConstArrayView<const FRequest*> Requests = Broker.Offer(View, { .EndpointName = WorldCullingEndpoint, .PrimaryOutput = WorldCullingEndpointOutput, .Description = Description });
			if (Requests.IsEmpty())
			{
				return;
			}

			if (!AllowDebugViewmodes(View.GetShaderPlatform()))
			{
				for (const FRequest* Request : Requests)
				{
					Broker.Fail(*Request, EResultCode::Unavailable, LOCTEXT("NoDebugViewModeShaders", "The debug view mode shaders aren't available, see r.ForceDebugViewModes."));
				}
				return;
			}

			FAmbientLightingVolumeWorldCullingResponseData Data;
			Data.InstanceCount = View.AmbientLightingVolumeViewData.GPUInstanceCount;
			Data.MaxVoxelInstanceCount = GetAmbientLightingVolumeWorldCullingMaxVoxelInstanceCount(View.GetShaderPlatform());
			Data.bFixedVolumesPerVoxel = GetAmbientLightingVolumeFixedVolumesPerVoxel(View.GetShaderPlatform()) > 0;
			Data.bBakedTints = Data.InstanceCount > 0 && AmbientLightingVolumeUsesMobileBakedTints(View.GetShaderPlatform(), View.Aspects.IsMobileMultiViewEnabled());

			// Without submitted volumes there's nothing to classify, but the data still tells why.
			FScreenPassTexture Classification;
			if (Data.InstanceCount > 0)
			{
				const FSceneTextures* SceneTextures = View.GetSceneTexturesChecked();
				FRDGTextureRef SceneDepth = SceneTextures ? SceneTextures->Depth.Resolve : nullptr;

				// E.g. memoryless depth on mobile.
				if (!SceneDepth || !HasBeenProduced(SceneDepth) || !EnumHasAnyFlags(SceneDepth->Desc.Flags, TexCreate_ShaderResource) || EnumHasAnyFlags(SceneDepth->Desc.Flags, TexCreate_Memoryless))
				{
					for (const FRequest* Request : Requests)
					{
						Broker.Fail(*Request, EResultCode::Unavailable, LOCTEXT("SceneDepthUnavailable", "This render doesn't keep the scene depth."));
					}
					return;
				}

				Classification = AddClassifyPass(GraphBuilder, View, SceneDepth);
			}

			for (const FRequest* Request : Requests)
			{
				FResponseBuilder Response;
				if (Classification.IsValid())
				{
					// Not copied: nothing writes the classification afterwards.
					Response.Textures.Add({ .Name = WorldCullingEndpointOutput, .Texture = Classification, .Flags = EResourceExportFlags::None });
				}
				Response.Data = FInstancedStruct::Make(Data);
				Broker.Respond(GraphBuilder, *Request, MoveTemp(Response));
			}
		}
	}

	class FAmbientLightingVolumeVisualizationExtension;

	/**
	 * Only created when the endpoints may be answered, since it records the volumes submitted to the GPU for each view. Answers the
	 * endpoints after all rendering, so the scene depth is final.
	 */
	class FAmbientLightingVolumeVisualizationRenderer : public ISceneExtensionRenderer
	{
		DECLARE_SCENE_EXTENSION_RENDERER(FAmbientLightingVolumeVisualizationRenderer, FAmbientLightingVolumeVisualizationExtension);

	public:
		explicit FAmbientLightingVolumeVisualizationRenderer(FSceneRendererBase& InSceneRenderer)
			: ISceneExtensionRenderer(InSceneRenderer)
		{
		}

		TBitArray<>& GetSubmittedMask(int32 ViewIndex)
		{
			if (ViewIndex >= SubmittedMasks.Num())
			{
				SubmittedMasks.SetNum(ViewIndex + 1);
			}
			return SubmittedMasks[ViewIndex];
		}

		virtual void PostRender(FRDGBuilder& GraphBuilder) override
		{
			// Answered even when the volumes aren't rendered, e.g. without any in the scene: the data still tells why.
			FSceneRendererBase& SceneRenderer = GetSceneRenderer();
			RDG_EVENT_SCOPE(GraphBuilder, "AmbientLightingVolumeVisualization");

			const TBitArray<> NoSubmittedVolumes;
			for (int32 ViewIndex = 0; ViewIndex < SceneRenderer.Views.Num(); ++ViewIndex)
			{
				FViewInfo& View = SceneRenderer.Views[ViewIndex];
				RDG_GPU_MASK_SCOPE(GraphBuilder, View.GPUMask);

				RespondToPriorityRequests(GraphBuilder, *SceneRenderer.Scene, View, SubmittedMasks.IsValidIndex(ViewIndex) ? SubmittedMasks[ViewIndex] : NoSubmittedVolumes);
				RespondToWorldCullingRequests(GraphBuilder, View);
			}
		}

	private:
		/** Per view, indexed like the scene's volumes. */
		TArray<TBitArray<>, TInlineAllocator<1>> SubmittedMasks;
	};

	class FAmbientLightingVolumeVisualizationExtension : public ISceneExtension
	{
		DECLARE_SCENE_EXTENSION(, FAmbientLightingVolumeVisualizationExtension);

	public:
		using ISceneExtension::ISceneExtension;

		static bool ShouldCreateExtension(FScene& InScene)
		{
			return ProjectSupportsAmbientLightingVolumes(InScene.GetShaderPlatform());
		}

		virtual ISceneExtensionRenderer* CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags) override;
	};

	IMPLEMENT_SCENE_EXTENSION(FAmbientLightingVolumeVisualizationExtension);

	ISceneExtensionRenderer* FAmbientLightingVolumeVisualizationExtension::CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags)
	{
		if (EngineShowFlags.As<FEditorShowFlags>().HitProxies
			|| !InSceneRenderer.GetViewFamily()
			|| InSceneRenderer.Views.IsEmpty())
		{
			return nullptr;
		}

		// Unless they are gathered for a listing, the endpoints are only offered to requests. The show flag stands in for the view mode's
		// requests, which are added after the scene extension renderers are created.
		Requests::FBroker& Broker = Requests::FBroker::Get(InSceneRenderer.Views[0]);
		if (!Broker.IsGatheringEndpoints() && !EngineShowFlags.As<FVisualizeShowFlags>().VisualizeAmbientLightingVolumes && !Broker.HasRequestForEndpointStartingWith(TEXT("AmbientLightingVolume.")))
		{
			return nullptr;
		}

		return new FAmbientLightingVolumeVisualizationRenderer(InSceneRenderer);
	}

	TBitArray<>* GetSubmittedMaskForVisualization(FRDGBuilder& GraphBuilder, int32 ViewIndex)
	{
		FSceneRendererBase* SceneRenderer = FSceneRendererBase::GetActiveInstance(GraphBuilder);
		FAmbientLightingVolumeVisualizationRenderer* Renderer = SceneRenderer ? SceneRenderer->GetSceneExtensionRendererPtr<FAmbientLightingVolumeVisualizationRenderer>() : nullptr;
		return Renderer ? &Renderer->GetSubmittedMask(ViewIndex) : nullptr;
	}
}

namespace UE::Renderer::AmbientLightingVolume::ViewModes
{
	using namespace UE::Renderer::ViewModes;

	namespace
	{
		/** The classification colors over Output's view rect as presented, display-referred, as they were drawn over the tonemapped scene. */
		FScreenPassTexture AddWorldCullingOverlayPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassTexture& Classification, const FAmbientLightingVolumeWorldCullingResponseData& Data,
			const FScreenPassRenderTarget& Output)
		{
			// Drawn at the output resolution, so each output pixel shows the classification of the nearest pixel, without filtering. Only the
			// part of the view the presented image shows, see GetViewCropUVRect.
			const FIntPoint OverlaySize = Output.ViewRect.Size();
			const FBox2f CropUVRect = GetViewCropUVRect(View);
			const FRDGTextureDesc OverlayDesc = FRDGTextureDesc::Create2D(OverlaySize, PF_B8G8R8A8, FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_RenderTargetable);
			FRDGTextureRef Overlay = GraphBuilder.CreateTexture(OverlayDesc, TEXT("AmbientLightingVolume.WorldCullingVisualization"));

			FAmbientLightingVolumeWorldCullingVisualizePS::FParameters* PassParameters = GraphBuilder.AllocParameters<FAmbientLightingVolumeWorldCullingVisualizePS::FParameters>();
			PassParameters->ClassificationTexture = Classification.Texture;
			PassParameters->ClassificationMin = Classification.ViewRect.Min;
			PassParameters->ClassificationSize = Classification.ViewRect.Size();
			PassParameters->OutputToClassificationScale = CropUVRect.GetSize() * FVector2f(Classification.ViewRect.Size()) / FVector2f(OverlaySize);
			PassParameters->OutputToClassificationBias = CropUVRect.Min * FVector2f(Classification.ViewRect.Size());
			PassParameters->MaxVoxelInstanceCount = Data.MaxVoxelInstanceCount;
			PassParameters->bMissingLightingAlternateColor = FMath::Frac(View.Family->Time.GetRealTimeSeconds()) >= 0.5;
			PassParameters->RenderTargets[0] = FRenderTargetBinding(Overlay, ERenderTargetLoadAction::ENoAction);

			TShaderMapRef<FAmbientLightingVolumeWorldCullingVisualizePS> PixelShader(View.ShaderMap);
			FPixelShaderUtils::AddFullscreenPass(GraphBuilder, View.ShaderMap, RDG_EVENT_NAME("WorldCulling"), PixelShader, PassParameters, FIntRect(FIntPoint::ZeroValue, OverlaySize));
			return FScreenPassTexture(Overlay);
		}

		void AddWorldCullingKeyPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassRenderTarget& Output, const FAmbientLightingVolumeWorldCullingResponseData& Data)
		{
			AddDrawCanvasPass(GraphBuilder, RDG_EVENT_NAME("WorldCullingKey"), View, Output, [Data](FCanvas& Canvas)
			{
				Canvas.SetBaseTransform(FMatrix(FScaleMatrix(Canvas.GetDPIScale()) * Canvas.CalcBaseTransform2D(Canvas.GetViewRect().Width(), Canvas.GetViewRect().Height())));

				Canvas.DrawShadowedString(50.0, 50.0, TEXT("AMBIENT LIGHTING VOLUME WORLD CULLING DEBUG VIEW"), GEngine->GetLargeFont(), FLinearColor::White);

				const FString Text = FString::Printf(TEXT("= %u"), Data.InstanceCount);
				Canvas.DrawShadowedString(50.0, 70.0, TEXT("Visible Instance Count"), GEngine->GetLargeFont(), FLinearColor::White);
				Canvas.DrawShadowedString(220.0, 70.0, *Text, GEngine->GetLargeFont(), FLinearColor::White);

				const FString ModeText = FString::Printf(TEXT("Up to %u volume(s) per voxel%s%s"), Data.MaxVoxelInstanceCount,
					Data.bFixedVolumesPerVoxel ? TEXT(" (hardcoded)") : TEXT(""), Data.bBakedTints ? TEXT(" (baked texture)") : TEXT(""));
				Canvas.DrawShadowedString(50.0, 90.0, *ModeText, GEngine->GetLargeFont(), Data.bFixedVolumesPerVoxel ? FLinearColor::Yellow : FLinearColor::White);

				const FLinearColor Orange(1.0f, 0.5f, 0.0f);
				const FLinearColor Cyan(0.0f, 1.0f, 1.0f);
				UFont* KeyFont = GEngine->GetSmallFont();
				float KeyY = 115.0;
				Canvas.DrawShadowedString(50.0, KeyY, TEXT("Blinking red: a volume dropped from the voxel covers the pixel, so its lighting is missing"), KeyFont, FLinearColor::Red);
				KeyY += 15.0;
				if (Data.MaxVoxelInstanceCount == 1)
				{
					Canvas.DrawShadowedString(50.0, KeyY, TEXT("Orange: the voxel dropped volumes that don't cover the pixel, no visual impact"), KeyFont, Orange);
					Canvas.DrawShadowedString(50.0, KeyY + 15.0, TEXT("Cyan: the voxel contains exactly one volume"), KeyFont, Cyan);
					KeyY += 30.0;
				}
				else
				{
					Canvas.DrawShadowedString(50.0, KeyY, TEXT("Other tints: number of volumes kept in the voxel, cyan with one volume and orange when full"), KeyFont, Orange);
					KeyY += 15.0;
				}
				Canvas.DrawShadowedString(50.0, KeyY, TEXT("Darkened: outside of the world culling grid"), KeyFont, FLinearColor::Gray);
			});
		}

		void AddPriorityLegendPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassRenderTarget& Output, const FAmbientLightingVolumePriorityResponseData& Data)
		{
			AddDrawCanvasPass(GraphBuilder, RDG_EVENT_NAME("PriorityLegend"), View, Output, [Data](FCanvas& Canvas)
			{
				const FIntRect& OutputViewRect = Canvas.GetViewRect();
				const float DPIScale = Canvas.GetDPIScale();
				Canvas.SetBaseTransform(FMatrix(FScaleMatrix(DPIScale) * Canvas.CalcBaseTransform2D(OutputViewRect.Width(), OutputViewRect.Height())));

				const UFont* StatsFont = GetStatsFont();

				auto GetStringWidth = [StatsFont](const FString& Text)
				{
					int32 SizeX = 0;
					int32 SizeY = 0;
					StringSize(StatsFont, SizeX, SizeY, Text);
					return float(SizeX);
				};

				auto DrawString = [&Canvas, StatsFont](float X, float Y, const FString& Text)
				{
					Canvas.DrawShadowedString(X, Y, Text, StatsFont, FLinearColor::White);
				};

				const int32 BorderWidth = 2;
				const int32 OffsetFromViewBottom = 106;
				const int32 LegendWidth = 400;
				const int32 LegendHeight = 20;
				const int32 NumSlices = 64;
				const float LineHeight = 16.0f;

				// The base transform scales positions too, so the view rect is brought into the scaled space.
				const float LegendPosX = float(OutputViewRect.Width() / 2) / DPIScale - float(LegendWidth / 2);
				const float LegendPosY = float(OutputViewRect.Height()) / DPIScale - float(OffsetFromViewBottom);

				// Title, centered over the bar.
				const FString Title(TEXT("Ambient Lighting Volume Priority (Wireframe Color)"));
				int32 TitleSizeX = 0;
				int32 TitleSizeY = 0;
				StringSize(StatsFont, TitleSizeX, TitleSizeY, Title);
				DrawString(LegendPosX + (LegendWidth * 0.5f) - (float(TitleSizeX) * 0.5f), LegendPosY - float(TitleSizeY) - 4.0f, Title);

				// Thin black border, drawn behind the ramp so the slices cover its interior.
				Canvas.DrawTile(LegendPosX - BorderWidth, LegendPosY - BorderWidth, LegendWidth + BorderWidth * 2, LegendHeight + BorderWidth * 2, 0, 0, 1, 1, FLinearColor::Black);

				// The ramp. Slice edges are computed in float and rounded, and each slice is widened by a pixel, so integer
				// truncation cannot leave the black border showing through as seams between slices.
				const bool bHasRange = Data.MaxPriority > Data.MinPriority;
				for (int32 SliceIndex = 0; SliceIndex < NumSlices; ++SliceIndex)
				{
					const float SliceMinX = FMath::RoundToFloat(float(LegendWidth) * float(SliceIndex) / float(NumSlices));
					const float SliceMaxX = FMath::RoundToFloat(float(LegendWidth) * float(SliceIndex + 1) / float(NumSlices));

					const int32 SlicePriority = bHasRange
						? FMath::RoundToInt(FMath::Lerp(float(Data.MinPriority), float(Data.MaxPriority), float(SliceIndex) / float(NumSlices - 1)))
						: Data.MinPriority;

					Canvas.DrawTile(LegendPosX + SliceMinX, LegendPosY, SliceMaxX - SliceMinX + 1.0f, LegendHeight, 0, 0, 1, 1, GetPriorityColor(SlicePriority, Data.MinPriority, Data.MaxPriority));
				}

				// Range labels under the bar. A degenerate range gets a single centered label rather than two identical ends.
				float TextY = LegendPosY + LegendHeight + 4.0f;
				if (bHasRange)
				{
					const FString MaxLabel = FString::Printf(TEXT("%+d"), Data.MaxPriority);
					DrawString(LegendPosX, TextY, FString::Printf(TEXT("%+d"), Data.MinPriority));
					DrawString(LegendPosX + LegendWidth - GetStringWidth(MaxLabel), TextY, MaxLabel);
				}
				else
				{
					const FString OnlyLabel = FString::Printf(TEXT("all volumes at %+d"), Data.MinPriority);
					DrawString(LegendPosX + (LegendWidth * 0.5f) - (GetStringWidth(OnlyLabel) * 0.5f), TextY, OnlyLabel);
				}

				// Info on how many volumes have been culled.
				TextY += LineHeight;
				const int32 SkippedCount = Data.TotalCount - int32(Data.SubmittedCount + Data.BudgetCulledCount);
				DrawString(LegendPosX, TextY, FString::Printf(TEXT("Skylight Tint Volumes: %u / %d submitted (%d skipped by cull distance, camera frustum, or a disabled or identity tint)"), Data.SubmittedCount, Data.TotalCount, SkippedCount));

				// Volumes dropped by the instance budget are missing lighting that should be visible, which is worse than distance culling, so they are called out in red.
				if (Data.BudgetCulledCount > 0)
				{
					TextY += LineHeight;
					Canvas.DrawShadowedString(LegendPosX, TextY, *FString::Printf(TEXT("%u culled by r.AmbientLightingVolume.MaxInstanceCount = %u"), Data.BudgetCulledCount, Data.MaxInstanceCount), StatsFont, FLinearColor::Red);
				}

				TextY += LineHeight;
				DrawString(LegendPosX, TextY, FString::Printf(TEXT("Specified Cubemap Slots: %d (%d volumes) | Cubemap Array: %d / %d"), Data.SharedCubemapSlotCount, Data.SharedCubemapMemberCount, Data.CubemapArraySlotsUsed, Data.CubemapArraySlotsMax));
			});
		}

		class FAmbientLightingVolumeViewModeCompositor final : public IRenderTargetViewModeCompositor
		{
		public:
			virtual bool AddRequests(FSceneRenderer& Renderer) override
			{
				if (!Renderer.ViewFamily.EngineShowFlags.As<FVisualizeShowFlags>().VisualizeAmbientLightingVolumes || !AllowDebugViewmodes(Renderer.ShaderPlatform))
				{
					return false;
				}

				ViewRequests.SetNum(Renderer.Views.Num());
				for (int32 ViewIndex = 0; ViewIndex < Renderer.Views.Num(); ++ViewIndex)
				{
					FViewRequests& Requested = ViewRequests[ViewIndex];
					Requested.WorldCulling = AddViewRequest(Renderer, ViewIndex, WorldCullingEndpoint);
					Requested.Priority = AddViewRequest(Renderer, ViewIndex, PriorityEndpoint);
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
				const Requests::FPendingResponse* WorldCullingResponse = GetResponse(Renderer, Requested.WorldCulling);
				const Requests::FPendingResponse* PriorityResponse = GetResponse(Renderer, Requested.Priority);
				const FAmbientLightingVolumeWorldCullingResponseData* WorldCullingData = WorldCullingResponse ? WorldCullingResponse->Data.GetPtr<FAmbientLightingVolumeWorldCullingResponseData>() : nullptr;
				const FAmbientLightingVolumePriorityResponseData* PriorityData = PriorityResponse ? PriorityResponse->Data.GetPtr<FAmbientLightingVolumePriorityResponseData>() : nullptr;
				if (!WorldCullingData && !PriorityData)
				{
					return;
				}

				RDG_EVENT_SCOPE(GraphBuilder, "AmbientLightingVolumeVisualization");

				const FViewInfo& View = Renderer.Views[ViewIndex];

				const FScreenPassTexture Classification = GetTexture(WorldCullingResponse);
				const FScreenPassTexture Wireframes = GetTexture(PriorityResponse);
				if ((WorldCullingData && Classification.IsValid()) || Wireframes.IsValid())
				{
					const FViewLayer Layers[] =
					{
						{
							.Texture = WorldCullingData && Classification.IsValid() ? AddWorldCullingOverlayPass(GraphBuilder, View, Classification, *WorldCullingData, Output) : FScreenPassTexture(),
							.Flags = EDisplayCompositeFlags::StraightAlpha | EDisplayCompositeFlags::SRGB,
							.bCroppedToOutput = true,
						},
						{ .Texture = Wireframes },
						{ .Texture = GetTexture(GetResponse(Renderer, Requested.AuthoringOverlay)) },
					};
					AddViewLayersPass(GraphBuilder, View, GetTexture(GetResponse(Renderer, Requested.SceneColor)), false, Layers, Output, OutputEncoding);
				}

				if (WorldCullingData)
				{
					AddWorldCullingKeyPass(GraphBuilder, View, Output, *WorldCullingData);
				}

				if (PriorityData && PriorityData->TotalCount > 0)
				{
					AddPriorityLegendPass(GraphBuilder, View, Output, *PriorityData);
				}
			}

		private:
			struct FViewRequests
			{
				TSharedPtr<const Requests::FRequest> WorldCulling;
				TSharedPtr<const Requests::FRequest> Priority;
				TSharedPtr<const Requests::FRequest> SceneColor;
				TSharedPtr<const Requests::FRequest> AuthoringOverlay;
			};

			/** Per view. */
			TArray<FViewRequests, TInlineAllocator<1>> ViewRequests;
		};
	}

	TUniquePtr<IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return MakeUnique<FAmbientLightingVolumeViewModeCompositor>();
	}
}

#undef LOCTEXT_NAMESPACE

#else // UE_WITH_RENDER_VISUALIZATION

namespace UE::Renderer::AmbientLightingVolume
{
	TBitArray<>* GetSubmittedMaskForVisualization(FRDGBuilder& GraphBuilder, int32 ViewIndex)
	{
		return nullptr;
	}
}

namespace UE::Renderer::AmbientLightingVolume::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return nullptr;
	}
}

#endif // UE_WITH_RENDER_VISUALIZATION
