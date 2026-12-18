// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VisualizeTexture.h"
#include "Async/Mutex.h"
#include "Async/UniqueLock.h"
#include "GlobalShader.h"
#include "HAL/FileManager.h"
#include "Misc/App.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/WildcardString.h"
#include "RDGEndpoints.h"
#include "RenderBroker.h"
#include "PixelShaderUtils.h"
#include "RHIGPUReadback.h"
#include "RHIStaticStates.h"
#include "RenderGraphUtils.h"
#include "RenderTargetPool.h"
#include "RenderTargetViewModeCompositor.h"
#include "RenderingThread.h"
#include "SceneRendering.h"
#include "ScreenDebugCanvas.h"
#include "ScreenPass.h"
#include "Tasks/Task.h"

DEFINE_LOG_CATEGORY_STATIC(LogVisualizeTexture, Log, All);

// The visualization shader is compiled out with the rest of VisualizeTexture; the passes then return their input.
#if SUPPORTS_VISUALIZE_TEXTURE

static TAutoConsoleVariable<int32> CVarAllowBlinking(
	TEXT("r.VisualizeTexture.AllowBlinking"), 1,
	TEXT("Whether to allow blinking when visualizing NaN or inf that can become irritating over time.\n"),
	ECVF_RenderThreadSafe);

enum class EVisualisePSType
{
	Cube = 0,
	Texture1D = 1, //not supported
	Texture2DNoMSAA = 2,
	Texture3D = 3,
	CubeArray = 4,
	Texture2DMSAA = 5,
	Texture2DWithStencil = 6,
	Texture2DUINT8 = 7,
	Texture2DUINT32 = 8,
	MAX
};

/** A pixel shader which filters a texture. */
// @param TextureType 0:Cube, 1:1D(not yet supported), 2:2D no MSAA, 3:3D, 4:Cube[], 5:2D MSAA, 6:2D no MSAA with a separate R8_UINT stencil texture
class FVisualizeTexturePS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FVisualizeTexturePS);
	SHADER_USE_PARAMETER_STRUCT(FVisualizeTexturePS, FGlobalShader);

	class FVisualisePSTypeDim : SHADER_PERMUTATION_ENUM_CLASS("TEXTURE_TYPE", EVisualisePSType);

	using FPermutationDomain = TShaderPermutationDomain<FVisualisePSTypeDim>;

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		FPermutationDomain PermutationVector(Parameters.PermutationId);
		return PermutationVector.Get<FVisualisePSTypeDim>() != EVisualisePSType::Texture1D;
	}

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER(FVector3f, TextureExtent)
		SHADER_PARAMETER_ARRAY(FVector4f, VisualizeParam, [3])

		SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2D, VisualizeTexture2D)
		SHADER_PARAMETER_SAMPLER(SamplerState, VisualizeTexture2DSampler)
		SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture3D, VisualizeTexture3D)
		SHADER_PARAMETER_SAMPLER(SamplerState, VisualizeTexture3DSampler)
		SHADER_PARAMETER_RDG_TEXTURE_SRV(TextureCube, VisualizeTextureCube)
		SHADER_PARAMETER_SAMPLER(SamplerState, VisualizeTextureCubeSampler)
		SHADER_PARAMETER_RDG_TEXTURE_SRV(TextureCubeArray, VisualizeTextureCubeArray)
		SHADER_PARAMETER_SAMPLER(SamplerState, VisualizeTextureCubeArraySampler)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D<uint>, VisualizeStencil)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2DMS<float4>, VisualizeTexture2DMS)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D<uint>, VisualizeUINT8Texture2D)

		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()
};

IMPLEMENT_GLOBAL_SHADER(FVisualizeTexturePS, "/Engine/Private/Tools/VisualizeTexture.usf", "VisualizeTexturePS", SF_Pixel);

static EVisualisePSType GetVisualizePSType(const FRDGTextureDesc& Desc, bool bHasStencil)
{
	if (Desc.IsTexture2D())
	{
		if (Desc.NumSamples > 1)
		{
			return EVisualisePSType::Texture2DMSAA;
		}
		else if (bHasStencil)
		{
			return EVisualisePSType::Texture2DWithStencil;
		}
		else if (Desc.Format == PF_R8_UINT)
		{
			return EVisualisePSType::Texture2DUINT8;
		}
		else if (Desc.Format == PF_R32_UINT)
		{
			return EVisualisePSType::Texture2DUINT32;
		}
		return EVisualisePSType::Texture2DNoMSAA;
	}
	else if (Desc.IsTextureCube())
	{
		return Desc.IsTextureArray() ? EVisualisePSType::CubeArray : EVisualisePSType::Cube;
	}

	check(Desc.IsTexture3D());
	return EVisualisePSType::Texture3D;
}

#endif // SUPPORTS_VISUALIZE_TEXTURE

namespace UE::Renderer::VisualizeTexture
{
	using UE::Renderer::ViewModes::IRenderTargetViewModeCompositor;

	EInputValueMapping GetInputValueMapping(const FRDGTextureDesc& Desc)
	{
		if (Desc.Format == PF_ShadowDepth)
		{
			return EInputValueMapping::Shadow;
		}
		else if (EnumHasAnyFlags(Desc.Flags, TexCreate_DepthStencilTargetable))
		{
			return EInputValueMapping::Depth;
		}
		return EInputValueMapping::Color;
	}

	FRDGTextureRef AddVisualizeTexturePass(FRDGBuilder& GraphBuilder, FGlobalShaderMap* ShaderMap, FRDGTextureRef InputTexture, const FConfig& VisualizeConfig, EInputValueMapping InputValueMapping, FRDGTextureRef StencilTexture)
	{
#if SUPPORTS_VISUALIZE_TEXTURE
		check(InputTexture);
		check(!EnumHasAnyFlags(InputTexture->Desc.Flags, TexCreate_CPUReadback));

		const FRDGTextureDesc& InputDesc = InputTexture->Desc;
		FIntPoint InputExtent = InputDesc.Extent;
		FIntPoint OutputExtent = InputExtent;

		// Scene textures are padded and shared across scene renderers, with a given scene renderer using a viewport in the shared buffer.
		// We only want to visualize the portion actually used by the given scene renderer, as the rest will be blank or garbage.
		const FIntPoint VisualizeTextureExtent = InputTexture->GetVisualizeExtent();
		if ((VisualizeTextureExtent.X > 0) && (VisualizeTextureExtent.Y > 0))
		{
			OutputExtent = OutputExtent.ComponentMin(VisualizeTextureExtent);
		}

		if (InputDesc.IsTextureCube())
		{
			// For pixel perfect display of cube map, we'll use a 4x3 flat unwrapping of the cube map, rather than a projection.  The visualization
			// shader detects the 4x3 aspect ratio, and generates a seamless panorama in the middle, with the adjacent floor and sky tiles above
			// and below.  There will be seams between floor and sky tiles, but the pixels shown will otherwise be exact.
			if (VisualizeConfig.bCubePixelPerfect)
			{
				InputExtent.X *= 4;
				InputExtent.Y *= 3;
				OutputExtent.X *= 4;
				OutputExtent.Y *= 3;
			}
			else
			{
				// Longitudinal rendered cube maps look better with 2 to 1 aspect ratio (same as how the texture resource viewer displays cube maps)
				InputExtent.X *= 2;
				OutputExtent.X *= 2;
			}
		}

		// Clamp to reasonable value to prevent crash
		OutputExtent.X = FMath::Max(OutputExtent.X, 1);
		OutputExtent.Y = FMath::Max(OutputExtent.Y, 1);

		FRDGTextureRef OutputTexture = GraphBuilder.CreateTexture(FRDGTextureDesc::Create2D(OutputExtent, PF_B8G8R8A8, FClearValueBinding(FLinearColor(1, 1, 0, 1)), TexCreate_RenderTargetable | TexCreate_ShaderResource), InputTexture->Name);

		const EVisualisePSType VisualizeType = GetVisualizePSType(InputDesc, StencilTexture != nullptr);

		FVisualizeTexturePS::FParameters* PassParameters = GraphBuilder.AllocParameters<FVisualizeTexturePS::FParameters>();
		PassParameters->TextureExtent = FVector3f(InputExtent.X, InputExtent.Y, InputDesc.Depth);
		{
			// Alternates between 0 and 1 with a short pause
			const float FracTimeScale = 1.0f / 4.0f;
			const float FracTime = FApp::GetCurrentTime() * FracTimeScale - floor(FApp::GetCurrentTime() * FracTimeScale);
			const float BlinkState = (FracTime < 1.0f / 16.0f) ? 1.0f : 0.0f;

			const float Add = 0.0f;
			const float FracScale = 1.0f;

			// w * almost_1 to avoid frac(1) => 0
			PassParameters->VisualizeParam[0] = FVector4f(VisualizeConfig.RGBMul, VisualizeConfig.SingleChannelMul, Add, FracScale * 0.9999f);
			PassParameters->VisualizeParam[1] = FVector4f(CVarAllowBlinking.GetValueOnRenderThread() ? BlinkState : 0.0f, (VisualizeConfig.ShaderOp == EShaderOp::Saturate) ? 1.0f : 0.0f, VisualizeConfig.ArrayIndex, VisualizeConfig.MipIndex);
			PassParameters->VisualizeParam[2] = FVector4f((float)InputValueMapping, 0.0f, VisualizeConfig.SingleChannel);
		}

		FRDGTextureSRV* InputSRV = nullptr;
		FRHISamplerState* PointSampler = TStaticSamplerState<SF_Point, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
		if (InputDesc.Dimension == ETextureDimension::Texture2DArray)
		{
			InputSRV = GraphBuilder.CreateSRV(FRDGTextureSRVDesc::CreateForSlice(InputTexture, FMath::Clamp(int32(VisualizeConfig.ArrayIndex), 0, int32(InputDesc.ArraySize) - 1)));
		}
		else
		{
			InputSRV = GraphBuilder.CreateSRV(FRDGTextureSRVDesc::Create(InputTexture));
		}

		PassParameters->VisualizeTexture2D = InputSRV;
		PassParameters->VisualizeTexture2DSampler = PointSampler;
		PassParameters->VisualizeTexture3D = InputSRV;
		PassParameters->VisualizeTexture3DSampler = PointSampler;
		PassParameters->VisualizeTextureCube = InputSRV;
		PassParameters->VisualizeTextureCubeSampler = PointSampler;
		PassParameters->VisualizeTextureCubeArray = InputSRV;
		PassParameters->VisualizeTextureCubeArraySampler = PointSampler;

		if (VisualizeType == EVisualisePSType::Texture2DWithStencil)
		{
			PassParameters->VisualizeStencil = StencilTexture;
		}

		PassParameters->VisualizeTexture2DMS = InputTexture;
		PassParameters->VisualizeUINT8Texture2D = InputTexture;
		PassParameters->RenderTargets[0] = FRenderTargetBinding(OutputTexture, ERenderTargetLoadAction::EClear);

		FVisualizeTexturePS::FPermutationDomain PermutationVector;
		PermutationVector.Set<FVisualizeTexturePS::FVisualisePSTypeDim>(VisualizeType);
		TShaderMapRef<FVisualizeTexturePS> PixelShader(ShaderMap, PermutationVector);

		FString ExtendedDrawEvent;
		if (GraphBuilder.ShouldEmitEvents())
		{
			if (InputDesc.IsTexture3D())
			{
				ExtendedDrawEvent += FString::Printf(TEXT("x%d CapturedSlice=%d"), InputDesc.Depth, VisualizeConfig.ArrayIndex);
			}

			if (InputDesc.IsTextureArray())
			{
				ExtendedDrawEvent += FString::Printf(TEXT(" ArraySize=%d CapturedSlice=%d"), InputDesc.ArraySize, VisualizeConfig.ArrayIndex);
			}

			// The mip level being captured, when there is a mip chain.
			if (InputDesc.IsMipChain())
			{
				ExtendedDrawEvent += FString::Printf(TEXT(" Mips=%d CapturedMip=%d"), InputDesc.NumMips, VisualizeConfig.MipIndex);
			}
		}

		FPixelShaderUtils::AddFullscreenPass(
			GraphBuilder,
			ShaderMap,
			RDG_EVENT_NAME("VisualizeTexture(%s %s %dx%d%s)",
				InputTexture->Name,
				GPixelFormats[InputDesc.Format].Name,
				InputExtent.X, InputExtent.Y,
				*ExtendedDrawEvent),
			PixelShader,
			PassParameters,
			FIntRect(0, 0, OutputExtent.X, OutputExtent.Y));

		return OutputTexture;
#else
		return InputTexture;
#endif
	}

	FRDGTextureRef AddVisualizeTexturePass(FRDGBuilder& GraphBuilder, FGlobalShaderMap* ShaderMap, FRDGTextureRef InputTexture)
	{
		check(InputTexture);
		return AddVisualizeTexturePass(GraphBuilder, ShaderMap, InputTexture, FConfig(), GetInputValueMapping(InputTexture->Desc));
	}

	FRDGTextureRef AddVisualizeTextureAlphaPass(FRDGBuilder& GraphBuilder, FGlobalShaderMap* ShaderMap, FRDGTextureRef InputTexture)
	{
		FConfig VisualizeConfig;
		VisualizeConfig.SingleChannel = 3;
		VisualizeConfig.SingleChannelMul = 1.0f;
		VisualizeConfig.RGBMul = 0.0f;
		return AddVisualizeTexturePass(GraphBuilder, ShaderMap, InputTexture, VisualizeConfig, EInputValueMapping::Color);
	}

#if SUPPORTS_VISUALIZE_TEXTURE
	namespace
	{
		enum class EInputUVMapping : uint8
		{
			LeftTop,
			Whole,
			PixelPerfectCenter,
			PictureInPicture
		};

		struct FSettings
		{
			/** The RDG name of the texture to show. Empty when off. */
			FString Name;
			int32 Version = INDEX_NONE;

			FConfig Config;
			EInputUVMapping InputUVMapping = EInputUVMapping::PictureInPicture;

			/** Saves what is shown to the screenshots folder once. */
			bool bSaveBitmap = false;

			/** The view to show textures of, by view key or family description. By default, every view that isn't a scene capture. */
			uint32 ViewId = 0;
			FString ViewName;
		};

		/** The settings as the commands change them. */
		FSettings GameThreadSettings;

		/** The settings renders use. */
		FSettings RenderThreadSettings;

		struct FSeenView
		{
			FString Description;
			uint32 FrameNumber = 0;
		};

		/** The views rendered recently, by view key, for "vis view=?". */
		UE::FMutex SeenViewsMutex;
		TMap<uint32, FSeenView> SeenViews;

		void ApplySettings()
		{
			ENQUEUE_RENDER_COMMAND(SetVisualizeTextureSettings)([Settings = GameThreadSettings](FRHICommandListImmediate&)
			{
				RenderThreadSettings = Settings;
			});

			// Bitmaps are saved once.
			GameThreadSettings.bSaveBitmap = false;
		}

		void DisplayHelp(FOutputDevice& Ar)
		{
			Ar.Logf(TEXT("VisualizeTexture/Vis <RDGResourceNameWildcard>:"));
			Ar.Logf(TEXT("  Lists the names of the textures recent renders wrote, with wildcard filtering."));
			Ar.Logf(TEXT(""));
			Ar.Logf(TEXT("VisualizeTexture/Vis <RDGResourceName>[@<Version>] [<Mode>] [PIP/UV0/UV1/UV2] [BMP] [FRAC/SAT]:"));
			Ar.Logf(TEXT("  RDGResourceName = Name of the resource set when creating it with RDG."));
			Ar.Logf(TEXT("  Version = Integer to specify a specific intermediate version."));
			Ar.Logf(TEXT("  Mode (examples):"));
			Ar.Logf(TEXT("    RGB      = RGB in range 0..1 (default)"));
			Ar.Logf(TEXT("    *8       = RGB * 8"));
			Ar.Logf(TEXT("    A        = alpha channel in range 0..1"));
			Ar.Logf(TEXT("    R        = red channel in range 0..1"));
			Ar.Logf(TEXT("    G        = green channel in range 0..1"));
			Ar.Logf(TEXT("    B        = blue channel in range 0..1"));
			Ar.Logf(TEXT("    A*16     = Alpha * 16"));
			Ar.Logf(TEXT("    RGB/2    = RGB / 2"));
			Ar.Logf(TEXT("  SubResource:"));
			Ar.Logf(TEXT("    MIP5     = Mip level 5 (0 is default)"));
			Ar.Logf(TEXT("    INDEX5   = Array slice 5, or for cube maps, face 5 (ArrayIndex * 6 + Face) (0 is default)"));
			Ar.Logf(TEXT("  InputMapping:"));
			Ar.Logf(TEXT("    PIP      = like UV1 but as picture in picture with normal rendering  (default)"));
			Ar.Logf(TEXT("    UV0      = UV in left top"));
			Ar.Logf(TEXT("    UV1      = full texture"));
			Ar.Logf(TEXT("    UV2      = pixel perfect centered"));
			Ar.Logf(TEXT("  Flags:"));
			Ar.Logf(TEXT("    BMP      = save out what is shown as a bitmap to the screenshots folder (not on console, normalized)"));
			Ar.Logf(TEXT("    FRAC     = use frac() in shader (default)"));
			Ar.Logf(TEXT("    SAT      = use saturate() in shader"));
			Ar.Logf(TEXT(""));
			Ar.Logf(TEXT("VisualizeTexture/Vis 0"));
			Ar.Logf(TEXT("  Stops visualizing a resource."));
			Ar.Logf(TEXT(""));
			Ar.Logf(TEXT("VisualizeTexture/Vis pool [BYNAME/BYSIZE]:"));
			Ar.Logf(TEXT("  Shows list of all resources in the pool."));
			Ar.Logf(TEXT("  BYNAME   = sort pool list by name"));
			Ar.Logf(TEXT("  BYSIZE   = show pool list by size"));
			Ar.Logf(TEXT(""));
			Ar.Logf(TEXT("VisualizeTexture/Vis view=[ID/NAME]"));
			Ar.Logf(TEXT("  Unique ID or name of view to visualize textures from, \"view=?\" to dump list of available views"));
			Ar.Logf(TEXT(""));
		}

		void PrintResourceList(TConstArrayView<Requests::FEndpointAdvertisement> Endpoints, const TOptional<FWildcardString>& Wildcard)
		{
			TArray<FString> Entries;
			for (const Requests::FEndpointAdvertisement& Endpoint : Endpoints)
			{
				FString Name = Endpoint.EndpointName.ToString();
				if (!FStringView(Name).StartsWith(RDGEndpoints::TexturePrefix, ESearchCase::IgnoreCase))
				{
					continue;
				}

				Name.RightChopInline(RDGEndpoints::TexturePrefix.Len());
				if (!Wildcard || Wildcard->IsMatch(Name))
				{
					Entries.AddUnique(MoveTemp(Name));
				}
			}
			Entries.Sort();

			if (Entries.IsEmpty())
			{
				UE_LOGF(LogConsoleResponse, Log, "No textures were listed: no render of the last frame wrote any.");
				return;
			}

			UE_LOGF(LogConsoleResponse, Log, "RDGResourceName (what the last frame rendered, use <RDGResourceName>@<Version> to get intermediate versions):");

			// Magic number works well with the name length we have
			const int32 MaxColumnCount = 5;
			const int32 SpaceBetweenColumns = 1;
			const int32 TargetColumnHeight = 8;

			const int32 ColumnCount = FMath::Clamp(FMath::DivideAndRoundUp(Entries.Num(), TargetColumnHeight), 1, MaxColumnCount);
			const int32 ColumnHeight = FMath::DivideAndRoundUp(Entries.Num(), ColumnCount);

			int32 ColumnWidths[MaxColumnCount] = {};
			for (int32 Index = 0; Index < Entries.Num(); ++Index)
			{
				const int32 Column = Index / ColumnHeight;
				ColumnWidths[Column] = FMath::Max(ColumnWidths[Column], Entries[Index].Len());
			}

			for (int32 RowId = 0; RowId < ColumnHeight; RowId++)
			{
				FString Line;
				int32 ColumnAlignment = 0;

				for (int32 ColumnId = 0; ColumnId < ColumnCount; ColumnId++)
				{
					const int32 EntryId = ColumnId * ColumnHeight + RowId;
					if (EntryId >= Entries.Num())
					{
						break;
					}

					Line.Appendf(TEXT("%*s"), ColumnAlignment - Line.Len(), TEXT(""));
					Line += Entries[EntryId];
					ColumnAlignment += SpaceBetweenColumns + ColumnWidths[ColumnId];
				}

				UE_LOGF(LogConsoleResponse, Log, "   %ls", *Line);
			}
			UE_LOGF(LogConsoleResponse, Log, "");
		}

		/** Lists the RDG.Texture.* endpoints the renders of the next frame offer, to the log once that frame ends. */
		void DisplayResourceList(const TOptional<FWildcardString>& Wildcard)
		{
			Requests::ListEndpoints(ERenderEndpointAccess::Private).Next([Wildcard](TArray<Requests::FEndpointAdvertisement> Endpoints)
			{
				// Listings still open at exit resolve during static destruction, after the log is gone.
				if (GLog)
				{
					PrintResourceList(Endpoints, Wildcard);
				}
			});
		}

		void DisplayViewList(FOutputDevice& Ar)
		{
			UE::TUniqueLock Lock(SeenViewsMutex);

			TArray<uint32> ViewIds;
			SeenViews.GetKeys(ViewIds);
			ViewIds.Sort();

			Ar.Logf(TEXT("Visualize Texture available views:"));
			for (uint32 ViewId : ViewIds)
			{
				Ar.Logf(TEXT("   %u  %s"), ViewId, *SeenViews[ViewId].Description);
			}
		}

		/** Parses the options of a "vis <RDGResourceName>" command into Settings. */
		void ParseVisualizeOptions(const TCHAR* Cmd, FOutputDevice& Ar, FSettings& Settings)
		{
			FConfig& Config = Settings.Config;
			for (;;)
			{
				FString Parameter = FParse::Token(Cmd, 0);

				if (Parameter.IsEmpty())
				{
					break;
				}
				else if (Parameter == TEXT("uv0"))
				{
					Settings.InputUVMapping = EInputUVMapping::LeftTop;
				}
				else if (Parameter == TEXT("uv1"))
				{
					Settings.InputUVMapping = EInputUVMapping::Whole;
				}
				else if (Parameter == TEXT("uv2"))
				{
					Settings.InputUVMapping = EInputUVMapping::PixelPerfectCenter;
				}
				else if (Parameter == TEXT("pip"))
				{
					Settings.InputUVMapping = EInputUVMapping::PictureInPicture;
				}
				else if (Parameter == TEXT("bmp"))
				{
					Settings.bSaveBitmap = true;
				}
				else if (Parameter == TEXT("stencil"))
				{
					Ar.Logf(TEXT("Warning: stencil bitmaps aren't supported."));
				}
				else if (Parameter == TEXT("frac"))
				{
					Config.ShaderOp = EShaderOp::Frac;
				}
				else if (Parameter == TEXT("sat"))
				{
					Config.ShaderOp = EShaderOp::Saturate;
				}
				else if (Parameter.Left(3) == TEXT("mip"))
				{
					Parameter.RightInline(Parameter.Len() - 3, EAllowShrinking::No);
					Config.MipIndex = FCString::Atoi(*Parameter);
				}
				else if (Parameter.Left(5) == TEXT("index"))
				{
					Parameter.RightInline(Parameter.Len() - 5, EAllowShrinking::No);
					Config.ArrayIndex = FCString::Atoi(*Parameter);
				}
				// e.g. RGB*6, A, *22, /2.7, A*7
				else if (Parameter.Left(3) == TEXT("rgb")
					|| Parameter.Left(1) == TEXT("a")
					|| Parameter.Left(1) == TEXT("r")
					|| Parameter.Left(1) == TEXT("g")
					|| Parameter.Left(1) == TEXT("b")
					|| Parameter.Left(1) == TEXT("*")
					|| Parameter.Left(1) == TEXT("/"))
				{
					Config.SingleChannel = -1;

					if (Parameter.Left(3) == TEXT("rgb"))
					{
						Parameter.RightInline(Parameter.Len() - 3, EAllowShrinking::No);
					}
					else if (Parameter.Left(1) == TEXT("r")) Config.SingleChannel = 0;
					else if (Parameter.Left(1) == TEXT("g")) Config.SingleChannel = 1;
					else if (Parameter.Left(1) == TEXT("b")) Config.SingleChannel = 2;
					else if (Parameter.Left(1) == TEXT("a")) Config.SingleChannel = 3;
					if (Config.SingleChannel >= 0)
					{
						Parameter.RightInline(Parameter.Len() - 1, EAllowShrinking::No);
						Config.SingleChannelMul = 1.0f;
						Config.RGBMul = 0.0f;
					}

					float Mul = 1.0f;

					// * or /
					if (Parameter.Left(1) == TEXT("*"))
					{
						Parameter.RightInline(Parameter.Len() - 1, EAllowShrinking::No);
						Mul = FCString::Atof(*Parameter);
					}
					else if (Parameter.Left(1) == TEXT("/"))
					{
						Parameter.RightInline(Parameter.Len() - 1, EAllowShrinking::No);
						Mul = 1.0f / FCString::Atof(*Parameter);
					}
					Config.RGBMul *= Mul;
					Config.SingleChannelMul *= Mul;
					Config.AMul *= Mul;
				}
				else
				{
					Ar.Logf(TEXT("Error: parameter \"%s\" not recognized"), *Parameter);
				}
			}
		}

		bool ViewNameMatches(const FString& ViewName, const FString& Description)
		{
			// Description is the render path, render group and node names joined by '/', where a name may be of the form
			// "EditorName (FName)". Matches whole names: a group selects the renders in it, e.g. ActorName selects ActorName/CubeFace[0].
			const int32 ViewNameLen = ViewName.Len();
			return Description.StartsWith(ViewName, ESearchCase::IgnoreCase)
				&& (Description.Len() == ViewNameLen || Description[ViewNameLen] == TEXT(' ') || Description[ViewNameLen] == TEXT('/'));
		}

		/** Names the render's view in "vis view=": the scene render builder's path of the render. */
		const FString& GetViewDescription(const FViewFamilyInfo& ViewFamily)
		{
		#if !UE_BUILD_SHIPPING
			return ViewFamily.RenderPath;
		#else
			static const FString Empty;
			return Empty;
		#endif
		}

		bool IsVisualizedViewFamily(const FSettings& Settings, const FViewFamilyInfo& ViewFamily)
		{
			const FSceneView& FirstView = *ViewFamily.Views[0];
			return Settings.ViewId != 0 ? Settings.ViewId == FirstView.GetViewKey()
				: !Settings.ViewName.IsEmpty() ? ViewNameMatches(Settings.ViewName, GetViewDescription(ViewFamily))
				: !FirstView.bIsSceneCapture;
		}

		/** Where the texture is drawn in the view, given the size of the region of it that is shown. */
		FIntRect GetDrawRect(EInputUVMapping InputUVMapping, FIntPoint SourceSize, const FIntRect& ViewRect)
		{
			switch (InputUVMapping)
			{
			case EInputUVMapping::LeftTop:
				return FIntRect(ViewRect.Min, ViewRect.Min + SourceSize);

			case EInputUVMapping::Whole:
				return ViewRect;

			case EInputUVMapping::PixelPerfectCenter:
			{
				const FIntPoint Center = ViewRect.Min + ViewRect.Size() / 2;
				const FIntPoint HalfMin = SourceSize / 2;
				return FIntRect(Center - HalfMin, Center - HalfMin + SourceSize);
			}

			case EInputUVMapping::PictureInPicture:
			default:
			{
				const float AspectRatio = float(SourceSize.X) / float(FMath::Max(SourceSize.Y, 1));

				int32 TargetedHeight = int32(0.3f * ViewRect.Height());
				int32 TargetedWidth = FMath::Min(int32(AspectRatio * TargetedHeight), ViewRect.Width());
				TargetedHeight = int32(TargetedWidth / AspectRatio);

				const int32 OffsetFromBorder = FMath::Min(100, ViewRect.Width() - TargetedWidth);

				FIntRect DrawRect;
				DrawRect.Min.X = ViewRect.Min.X + OffsetFromBorder;
				DrawRect.Max.X = DrawRect.Min.X + TargetedWidth;
				DrawRect.Max.Y = ViewRect.Max.Y - OffsetFromBorder;
				DrawRect.Min.Y = DrawRect.Max.Y - TargetedHeight;
				return DrawRect;
			}
			}
		}

		const FName TextureOutput(TEXT("Texture"));
		const FName StencilOutput(TEXT("Stencil"));

		/** The response's texture output of that name, if it holds anything. */
		const Requests::FPendingResponseTexture* FindValidTexture(const Requests::FPendingResponse* Response, FName Output)
		{
			if (!Response || Requests::IsError(Response->ResultCode))
			{
				return nullptr;
			}

			const Requests::FPendingResponseTexture* Texture = Response->Textures.FindByPredicate([Output](const Requests::FPendingResponseTexture& Candidate)
			{
				return Candidate.Name == Output;
			});
			return Texture && Texture->Texture && !Texture->Transform.Viewport.IsEmpty() ? Texture : nullptr;
		}

		/** Copies no more of the texture than can be shown in the view. */
		Requests::FOutputTransform GetOutputTransform(EInputUVMapping InputUVMapping, FIntPoint ViewSize)
		{
			Requests::FOutputTransform Transform;
			Transform.Viewport = FIntRect(FIntPoint::ZeroValue, ViewSize);

			switch (InputUVMapping)
			{
			case EInputUVMapping::LeftTop:
				// Pixel perfect: cropped to the view.
				Transform.MinScale = 1.0f;
				break;

			case EInputUVMapping::PixelPerfectCenter:
				// The whole texture at scale 1: the crop is relative to its size, which is unknown here, so Compose picks the centered region.
				return Requests::FOutputTransform();

			case EInputUVMapping::PictureInPicture:
				Transform.Viewport.Max.Y = FMath::Max(FMath::CeilToInt32(0.3f * ViewSize.Y), 1);
				break;

			default:
				break;
			}
			return Transform;
		}

		void AddSaveBitmapPass(FRDGBuilder& GraphBuilder, FRDGTextureRef Texture, const FIntRect& Rect)
		{
			check(Texture->Desc.Format == PF_B8G8R8A8);

			TSharedRef<FRHIGPUTextureReadback> Readback = MakeShared<FRHIGPUTextureReadback>(TEXT("VisualizeTexture.SaveBitmap"));
			AddEnqueueCopyPass(GraphBuilder, &Readback.Get(), Texture, FResolveRect(Rect));

			GraphBuilder.AddPostExecuteCallback([Readback, Size = Rect.Size()]
			{
				UE::Tasks::Launch(UE_SOURCE_LOCATION, [Readback, Size]
				{
					while (!Readback->IsReady())
					{
						FPlatformProcess::Sleep(0.01f);
					}

					// Mapping the staging texture requires the rendering thread.
					ENQUEUE_RENDER_COMMAND(VisualizeTextureSaveBitmap)([Readback, Size](FRHICommandListImmediate&)
					{
						int32 RowPitchInPixels = 0;
						const FColor* Data = static_cast<const FColor*>(Readback->Lock(RowPitchInPixels));
						if (!Data)
						{
							UE_LOGF(LogVisualizeTexture, Error, "Failed to save BMP for VisualizeTexture, the readback failed");
							return;
						}

						// OpenGL stores B8G8R8A8 render targets as RGBA rows, bottom row first.
						const bool bIsOpenGL = IsOpenGLPlatform(GMaxRHIShaderPlatform);

						TArray<FColor> Bitmap;
						Bitmap.SetNumUninitialized(Size.X * Size.Y);
						for (int32 Y = 0; Y < Size.Y; ++Y)
						{
							const int32 SourceRow = bIsOpenGL ? Size.Y - 1 - Y : Y;
							FMemory::Memcpy(&Bitmap[Y * Size.X], Data + SourceRow * RowPitchInPixels, Size.X * sizeof(FColor));
						}

						Readback->Unlock();

						if (bIsOpenGL)
						{
							for (FColor& Color : Bitmap)
							{
								Swap(Color.R, Color.B);
							}
						}

						// Create screenshot folder if not already present.
						const FString ScreenShotDir = FPaths::ScreenShotDir();
						const bool bCreateTree = true;
						IFileManager::Get().MakeDirectory(*ScreenShotDir, bCreateTree);

						const FString Filename(ScreenShotDir / TEXT("VisualizeTexture"));

						// Save the contents of the array to a bitmap file. (24bit only so alpha channel is dropped)
						FFileHelper::CreateBitmap(*Filename, Size.X, Size.Y, Bitmap.GetData());

						UE_LOGF(LogVisualizeTexture, Display, "Content was saved to \"%ls\"", *ScreenShotDir);
					});
				}, UE::Tasks::Prerequisites(FRDGBuilder::GetAsyncExecuteTask()));
			});
		}

		class FVisualizeTextureViewModeCompositor final : public IRenderTargetViewModeCompositor
		{
		public:
			virtual bool AddRequests(FSceneRenderer& Renderer) override
			{
				const FViewInfo& FirstView = Renderer.Views[0];
				const uint32 ViewId = FirstView.GetViewKey();
				const FString& Description = GetViewDescription(Renderer.ViewFamily);
				if (ViewId)
				{
					UE::TUniqueLock Lock(SeenViewsMutex);

					// Forgets the views that weren't rendered for a while.
					const uint32 FrameNumber = GFrameNumberRenderThread;
					for (auto It = SeenViews.CreateIterator(); It; ++It)
					{
						if (FrameNumber - It.Value().FrameNumber > 60)
						{
							It.RemoveCurrent();
						}
					}

					FSeenView& SeenView = SeenViews.FindOrAdd(ViewId);
					SeenView.Description = FirstView.bIsSceneCapture ? FString::Printf(TEXT("%s (scene capture)"), *Description) : Description;
					SeenView.FrameNumber = FrameNumber;
				}

				Settings = RenderThreadSettings;
				if (Settings.Name.IsEmpty())
				{
					return false;
				}

				if (!IsVisualizedViewFamily(Settings, Renderer.ViewFamily))
				{
					return false;
				}

				// The first visualized render saves the bitmap.
				RenderThreadSettings.bSaveBitmap = false;

				FRDGResourceEndpointParameters Parameters;
				Parameters.Version = Settings.Version;
				Parameters.MipIndex = int32(Settings.Config.MipIndex);
				Parameters.Slice = int32(Settings.Config.ArrayIndex);

				const FName Endpoint = RDGEndpoints::GetTextureEndpoint(Settings.Name);
				ViewRequests.SetNum(Renderer.Views.Num());
				for (int32 ViewIndex = 0; ViewIndex < Renderer.Views.Num(); ++ViewIndex)
				{
					TSharedRef<Requests::FRequest> Request = MakeShared<Requests::FRequest>();
					Request->Endpoint = Endpoint;
					Request->Context = Renderer.ViewFamily.RenderContext;
					Request->ViewIndex = ViewIndex;
					Request->AcceptedAccess = ERenderEndpointAccess::Private;
					Request->Parameters = FInstancedStruct::Make(Parameters);
					const Requests::FOutputTransform Transform = GetOutputTransform(Settings.InputUVMapping, Renderer.Views[ViewIndex].UnconstrainedViewRect.Size());
					Request->OutputTransforms.Add(NAME_None, Transform);
					// The stencil of depth stencil textures shows in alpha. For other textures, this makes the response Partial.
					if (Settings.Config.SingleChannel == 3)
					{
						Request->OutputTransforms.Add(StencilOutput, Transform);
					}
					Request->CreateDefaultResponsePool(0);
					Renderer.RenderBroker->AddRequest(Request);
					ViewRequests[ViewIndex] = Request;
				}
				return true;
			}

			virtual void Compose(FRDGBuilder& GraphBuilder, const FSceneRenderer& Renderer, int32 ViewIndex, const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding) const override
			{
				if (!ViewRequests.IsValidIndex(ViewIndex))
				{
					return;
				}

				RDG_EVENT_SCOPE(GraphBuilder, "VisualizeTexture");

				const FViewInfo& View = Renderer.Views[ViewIndex];
				const Requests::FPendingResponse* Response = Renderer.RenderBroker->GetPendingResponse(*ViewRequests[ViewIndex]);
				const FRDGTextureEndpointData* Data = Response ? Response->Data.GetPtr<FRDGTextureEndpointData>() : nullptr;

				// Requests still pending at this point weren't offered: the render didn't write the texture.
				FString Status;
				if (!Response)
				{
					Status = FString::Printf(TEXT("This render didn't write %s."), *Settings.Name);
				}
				else if (Requests::IsError(Response->ResultCode))
				{
					Status = Response->Reason.ToString();
				}

				EInputValueMapping InputValueMapping = EInputValueMapping::Color;
				if (Data && Data->bDepthStencil)
				{
					InputValueMapping = Data->Format == PF_ShadowDepth ? EInputValueMapping::Shadow : EInputValueMapping::Depth;
				}

				const Requests::FPendingResponseTexture* Texture = FindValidTexture(Response, TextureOutput);
				if (Texture)
				{
					// The response is the selected 2D subresource.
					FConfig Config = Settings.Config;
					Config.MipIndex = 0;
					Config.ArrayIndex = 0;

					// The stencil output has the same transform, so it lines up with the texture.
					const Requests::FPendingResponseTexture* Stencil = FindValidTexture(Response, StencilOutput);
					FRDGTextureRef StencilTexture = Stencil && Stencil->Transform.Viewport == Texture->Transform.Viewport ? Stencil->Texture : nullptr;

					FIntRect SourceRect = Texture->Transform.Viewport;
					if (Settings.InputUVMapping == EInputUVMapping::PixelPerfectCenter)
					{
						// The whole texture was copied; show its center, as much as fits in the view.
						const FIntPoint VisibleSize = SourceRect.Size().ComponentMin(Output.ViewRect.Size());
						SourceRect.Min += (SourceRect.Size() - VisibleSize) / 2;
						SourceRect.Max = SourceRect.Min + VisibleSize;
					}

					FRDGTextureRef Decoded = AddVisualizeTexturePass(GraphBuilder, View.ShaderMap, Texture->Texture, Config, InputValueMapping, StencilTexture);

					const FIntRect DrawRect = GetDrawRect(Settings.InputUVMapping, SourceRect.Size(), Output.ViewRect);
					AddDrawTexturePass(GraphBuilder, View, FScreenPassTexture(Decoded, SourceRect), FScreenPassRenderTarget(Output.Texture, DrawRect, ERenderTargetLoadAction::ELoad));

					if (Settings.bSaveBitmap && ViewIndex == 0)
					{
						AddSaveBitmapPass(GraphBuilder, Decoded, SourceRect);
					}
				}

				FScreenPassRenderTarget TextOutput = Output;
				TextOutput.LoadAction = ERenderTargetLoadAction::ELoad;

				AddDrawScreenDebugPass(GraphBuilder, RDG_EVENT_NAME("VisualizeTextureText"), View, TextOutput,
					[Settings = Settings, Data = Data ? TOptional<FRDGTextureEndpointData>(*Data) : TOptional<FRDGTextureEndpointData>(), Status, InputValueMapping,
					ViewId = View.GetViewKey(), ViewDescription = GetViewDescription(Renderer.ViewFamily), ViewRectMin = Output.ViewRect.Min](FScreenDebugCanvas& Canvas)
				{
					float X = 100 + ViewRectMin.X;
					float Y = 160 + ViewRectMin.Y;
					const float YStep = 14;

					{
						FString ExtendedName = Settings.Name;
						if (Data && Data->VersionCount > 1)
						{
							ExtendedName = FString::Printf(TEXT("%s@%d @0..%d"), *Settings.Name, Data->Version, Data->VersionCount - 1);
						}

						const FConfig& Config = Settings.Config;

						const TCHAR* Channels = TEXT("RGB");
						switch (Config.SingleChannel)
						{
						case 0: Channels = TEXT("R"); break;
						case 1: Channels = TEXT("G"); break;
						case 2: Channels = TEXT("B"); break;
						case 3: Channels = TEXT("A"); break;
						}
						const float Multiplier = (Config.SingleChannel == -1) ? Config.RGBMul : Config.SingleChannelMul;

						const FString Line = FString::Printf(TEXT("VisualizeTexture: \"%s\" %s*%g UV%d"), *ExtendedName, Channels, Multiplier, int32(Settings.InputUVMapping));
						Canvas.DrawShadowedString(X, Y += YStep, *Line, FLinearColor(1, 1, 1));
					}
					{
						const FString Line = FString::Printf(TEXT("View ID %u: \"%s\""), ViewId, *ViewDescription);
						Canvas.DrawShadowedString(X, Y += YStep, *Line, FLinearColor(1, 1, 1));
					}

					if (Data)
					{
						{
							const FString Line = FString::Printf(TEXT("  TextureInfo: %s"), *Data->DescriptionInfo);
							Canvas.DrawShadowedString(X + 10, Y += YStep, *Line, FLinearColor(1, 1, 1));
						}
						{
							const FString Line = FString::Printf(TEXT("  ViewportSize:(%d,%d)"), Data->VisualizeExtent.X, Data->VisualizeExtent.Y);
							Canvas.DrawShadowedString(X + 10, Y += YStep, *Line, FLinearColor(1, 1, 1));
						}

						for (int32 ViewRectIndex = 0; ViewRectIndex < Data->ViewRects.Num(); ++ViewRectIndex)
						{
							const FIntRect& ViewRect = Data->ViewRects[ViewRectIndex];
							const FString Line = FString::Printf(TEXT("   View #%d: (%d,%d)-(%d,%d)"), ViewRectIndex + 1, ViewRect.Min.X, ViewRect.Min.Y, ViewRect.Max.X, ViewRect.Max.Y);
							Canvas.DrawShadowedString(X + 10, Y += YStep, *Line, FLinearColor(1, 1, 1));
						}
					}

					X += 40;

					if (!Status.IsEmpty())
					{
						Canvas.DrawShadowedString(X, Y += YStep, *Status, FLinearColor(1, 1, 0));
						return;
					}

					Canvas.DrawShadowedString(X, Y += YStep, TEXT("Blinking Red: <0"), FLinearColor(1, 0, 0));
					Canvas.DrawShadowedString(X, Y += YStep, TEXT("Blinking Blue: NAN or Inf"), FLinearColor(0, 0, 1));

					if (InputValueMapping == EInputValueMapping::Shadow)
					{
						Canvas.DrawShadowedString(X, Y += YStep, TEXT("Color Key: Linear with white near and teal distant"), FLinearColor(54.f / 255.f, 117.f / 255.f, 136.f / 255.f));
					}
					else if (InputValueMapping == EInputValueMapping::Depth)
					{
						Canvas.DrawShadowedString(X, Y += YStep, TEXT("Color Key: Nonlinear with white distant"), FLinearColor(0.5, 0, 0));
					}
				});
			}

		private:
			FSettings Settings;
			TArray<TSharedPtr<const Requests::FRequest>> ViewRequests;
		};
	}
#endif // SUPPORTS_VISUALIZE_TEXTURE

	void ParseCommands(const TCHAR* Cmd, FOutputDevice& Ar)
	{
#if SUPPORTS_VISUALIZE_TEXTURE
		check(IsInGameThread());

		const FString FirstParameter = FParse::Token(Cmd, 0);

		if (FirstParameter.IsEmpty())
		{
			DisplayHelp(Ar);
			DisplayResourceList({});
		}
		else if (FChar::IsDigit(**FirstParameter))
		{
			GameThreadSettings.Name.Reset();
			ApplySettings();
		}
		else if (FirstParameter == TEXT("help"))
		{
			DisplayHelp(Ar);
		}
		else if (FirstParameter == TEXT("pool"))
		{
			FRenderTargetPool::ESortBy SortBy = FRenderTargetPool::ESortBy::Index;
			for (;;)
			{
				const FString Parameter = FParse::Token(Cmd, 0);
				if (Parameter.IsEmpty())
				{
					break;
				}
				else if (Parameter == TEXT("byname"))
				{
					SortBy = FRenderTargetPool::ESortBy::Name;
				}
				else if (Parameter == TEXT("bysize"))
				{
					SortBy = FRenderTargetPool::ESortBy::Size;
				}
				else
				{
					Ar.Logf(TEXT("Error: parameter \"%s\" not recognized"), *Parameter);
				}
			}

			ENQUEUE_RENDER_COMMAND(DisplayPoolResourceList)([SortBy](FRHICommandListImmediate&)
			{
				GRenderTargetPool.LogElements(SortBy);
			});
		}
		else if (FirstParameter.StartsWith(TEXT("view=")))
		{
			const FString ViewParameter = FirstParameter.RightChop(5);
			if (ViewParameter == TEXT("?"))
			{
				DisplayViewList(Ar);
				return;
			}

			// Supports view ID or string name of view
			uint32 ViewId = 0;
			bool bIsNumber = true;
			if (!ViewParameter.IsEmpty())
			{
				TCHAR* EndOfNumber = nullptr;
				ViewId = uint32(FCString::Strtoi(*ViewParameter, &EndOfNumber, 0));
				bIsNumber = EndOfNumber && *EndOfNumber == 0;
			}

			GameThreadSettings.ViewId = bIsNumber ? ViewId : 0;
			GameThreadSettings.ViewName = bIsNumber ? FString() : ViewParameter;
			ApplySettings();
		}
		else
		{
			FString Name = FirstParameter;
			TOptional<int32> Version;

			int32 AtIndex = INDEX_NONE;
			if (FirstParameter.FindChar(TEXT('@'), AtIndex))
			{
				Name = FirstParameter.Left(AtIndex);
				Version = FCString::Atoi(*FirstParameter + AtIndex + 1);
			}

			if (Name.Contains(TEXT("*")))
			{
				DisplayResourceList(FWildcardString(Name));
				return;
			}

			// The view selection persists.
			FSettings Settings;
			Settings.ViewId = GameThreadSettings.ViewId;
			Settings.ViewName = GameThreadSettings.ViewName;
			Settings.Name = MoveTemp(Name);
			Settings.Version = Version.Get(INDEX_NONE);
			ParseVisualizeOptions(Cmd, Ar, Settings);

			GameThreadSettings = MoveTemp(Settings);
			ApplySettings();
		}
#endif
	}

	bool IsVisualizedViewFamily(const FSceneViewFamily& ViewFamily)
	{
#if SUPPORTS_VISUALIZE_TEXTURE
		check(IsInRenderingThread());
		// Renderer view families are FViewFamilyInfo.
		return !RenderThreadSettings.Name.IsEmpty() && IsVisualizedViewFamily(RenderThreadSettings, static_cast<const FViewFamilyInfo&>(ViewFamily));
#else
		return false;
#endif
	}

	bool IsNamedView(const TCHAR* Name)
	{
#if SUPPORTS_VISUALIZE_TEXTURE
		return !GameThreadSettings.ViewName.IsEmpty() && ViewNameMatches(GameThreadSettings.ViewName, Name);
#else
		return false;
#endif
	}

	TUniquePtr<IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
#if SUPPORTS_VISUALIZE_TEXTURE
		return MakeUnique<FVisualizeTextureViewModeCompositor>();
#else
		return nullptr;
#endif
	}
}
