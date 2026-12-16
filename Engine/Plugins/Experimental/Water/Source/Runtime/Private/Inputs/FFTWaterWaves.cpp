// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Inputs/FFTWaterWaves.h"

#include "CoreGlobals.h"
#include "GerstnerWaveEvaluation.h"
#include "GlobalRenderResources.h"
#include "GlobalShader.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RHIResources.h"
#include "RHIStaticStates.h"
#include "ShaderCompilerCore.h"
#include "ShaderPermutation.h"
#include "SystemTextures.h"
#include "WaterUtils.h"
#include "WaterViewDataDefinitions.h"
#include "DynamicData/WaterInputWavesProxy.h"
#include "DynamicData/WaterRenderData.h"
#include "DynamicData/WaterRenderTargetInputs.h"
#include "HAL/IConsoleManager.h"
#include "Inputs/WaterInputBounds.h"
#include "Inputs/WaterWaveInputContext.h"
#include "Math/IntVector.h"
#include "Inputs/FFT/WaterFFT.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(FFTWaterWaves)

static TAutoConsoleVariable<bool> CVarWaterFFTManualFiltering(
	TEXT("r.Water.FFT.ManualFiltering"),
	true,
	TEXT("Use float-precision FFT displacement filtering for normal generation. Shape and foam always use hardware filtering."),
	ECVF_RenderThreadSafe);

class FWaterInputFFTCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FWaterInputFFTCS);
	SHADER_USE_PARAMETER_STRUCT(FWaterInputFFTCS, FGlobalShader);

	class FDirectionMode : SHADER_PERMUTATION_SPARSE_INT("DIRECTION_MODE", 0, 1, 2, 3, 4); // EWaterWaveDirectionMode values
	class FNumCascades : SHADER_PERMUTATION_SPARSE_INT("NUM_FFT_CASCADES", 1, 2, 3, 4); // Correlated with WaterFFTMaxCascadesPerCompositePass
	class FPackedDisplacement : SHADER_PERMUTATION_BOOL("WATER_PACKED_DISPLACEMENT");
	class FFoam : SHADER_PERMUTATION_BOOL("WATER_INPUT_FOAM");
	class FManualFiltering : SHADER_PERMUTATION_BOOL("WATER_FFT_MANUAL_FILTERING");
	using FPermutationDomain = TShaderPermutationDomain<FFoam, FDirectionMode, FNumCascades, FPackedDisplacement, FManualFiltering>;

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		const FPermutationDomain PermutationDomain(Parameters.PermutationId);
		if (PermutationDomain.Get<FFoam>())
		{
			return !PermutationDomain.Get<FPackedDisplacement>() && !PermutationDomain.Get<FManualFiltering>();
		}

		return !PermutationDomain.Get<FManualFiltering>() || PermutationDomain.Get<FPackedDisplacement>();
	}

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		// Shape and packed normals displacement both use typed UAV loads for compute blending.
		// R16G16B16A16_FLOAT typed UAV loads are an optional D3D11 feature (supported on all D3D12-capable hardware).
		OutEnvironment.CompilerFlags.Add(CFLAG_AllowTypedUAVLoads);
	}

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_INCLUDE(FWaterWaveFoamParameters, Foam)
		RDG_BUFFER_ACCESS(GenerateArgsBuffer, ERHIAccess::IndirectArgs)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint32>, InPageIndicesPerInput)
		SHADER_PARAMETER(uint32, InPageListIndex)
		SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FWaterInputUniformParameters, WaterInput)
		SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FWaterInputBoundsParameters, WaterInputBounds)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint4>, InHashTablePayload)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint32>, InSlotToAtlasPage)
		SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2D, InFFTWaves_0)
		SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2D, InFFTWaves_1)
		SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2D, InFFTWaves_2)
		SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2D, InFFTWaves_3)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float>, InFFTVariance)
		SHADER_PARAMETER(FVector2f, InFFTVarianceLookup)
		SHADER_PARAMETER(FVector3f, InRoughnessNormalsConfig)
		SHADER_PARAMETER_ARRAY(FVector4f, InRoughnessNormalsAnchors, [WATER_MAX_ANCHOR_LODS])
		SHADER_PARAMETER(FVector4f, InFFTInvDomainSizes)  // one entry per cascade (1/cm); reciprocal so the shader multiplies instead of divides
		SHADER_PARAMETER(FVector4f, InFFTLodBiases)       // one entry per cascade: log2(0.25 * TexRes / DomainSize); SampleLevel mip = log2(TexelWidth) + bias
		SHADER_PARAMETER(FUintVector4, InFFTLastMips)
		SHADER_PARAMETER_SAMPLER(SamplerState, InFFTSampler)
		SHADER_PARAMETER_TEXTURE(Texture2DArray<float4>, InWaterInfoTexture)
		SHADER_PARAMETER(FVector2f, InWaterInfoTextureSize)
		SHADER_PARAMETER_ARRAY(FVector4f, InWaterInfoAABBsViewRelative, [WATER_INFO_MAX_SLICES])
		SHADER_PARAMETER(uint32, InWaterInfoNumSlices)
		SHADER_PARAMETER(FVector2f, InWaterInfoHeightExtent)
		SHADER_PARAMETER(float, InWaterInfoGroundZMin)
		SHADER_PARAMETER(float, InMaxFlowVelocity)
		SHADER_PARAMETER_TEXTURE(Texture2D<float2>, InDirectionTexture)
		SHADER_PARAMETER_SAMPLER(SamplerState, InDirectionTextureSampler)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float2>, InGridPhaseOffsets)
		SHADER_PARAMETER(FVector4f, InTargetPositionAndDirection)
		SHADER_PARAMETER(float, InPageExtentLOD0)
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D, OutDisplacements)
		SHADER_PARAMETER(uint32, InPageListStride)
		SHADER_PARAMETER(uint32, InPageResTotal)
		SHADER_PARAMETER(float, InPageLadderClipmapRes)
		SHADER_PARAMETER(uint32, InFirstCascade)
		SHADER_PARAMETER(uint32, InIsLastCascadeBatch)
		SHADER_PARAMETER(float, InFoamChopSquared)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float4>, FoamDerivatives)
	END_SHADER_PARAMETER_STRUCT()
};
IMPLEMENT_GLOBAL_SHADER(FWaterInputFFTCS, "/Plugin/Water/Private/Inputs/WaterInputFFT.usf", "MainCS", SF_Compute);

class FWaterInputFFTProxy : public FWaterInputWavesProxy
{
public:
	explicit FWaterInputFFTProxy(const FWaterFFTParams& InParams) : FFTParams(InParams) {}

	virtual const TCHAR* GetInputTypeName() const override { return TEXT("FFT"); }
	virtual bool AffectsNormalsPages() const override { return true; }

	virtual void PrepareGenerate_RenderThread(FRDGBuilder& GraphBuilder, const FWaterInputDispatchData& Dispatch) const override
	{
		GetWaves(FWaterWaveInputContext(Dispatch));
	}

	virtual void Generate_RenderThread(FRDGBuilder& InGraphBuilder, const FWaterInputDispatchData& Dispatch) const override
	{
		const FWaterWaveInputContext WaveContext(Dispatch);
		const FWaterFFTData& FFTData = GetWaves(WaveContext);

		if (FFTData.DomainSizes.IsEmpty())
		{
			return;
		}

		FWaterInputFFTCS::FParameters* Parameters = InGraphBuilder.AllocParameters<FWaterInputFFTCS::FParameters>();

		const FVector3d& PreViewTranslation = WaveContext.Atlas->PreViewTranslation;
		WaveContext.SetParameters(InGraphBuilder, *this, FoamGenerationStrength, *Parameters);

		Parameters->InFFTVariance = FFTData.SlopeVarianceTexture;
		Parameters->InFFTVarianceLookup = FVector2f(FFTData.SlopeVarianceMinFootprintLog2, float(FFTData.SlopeVarianceTexture->Desc.Extent.X));

		const FWaterDataAtlasData& RoughnessNormals = WaveContext.NormalsAtlas ? *WaveContext.NormalsAtlas : *WaveContext.ShapeAtlas;
		Parameters->InRoughnessNormalsConfig = FVector3f(RoughnessNormals.Ladder.AnchorPageExtent,
			WaveContext.NormalsAtlas != nullptr ? float(RoughnessNormals.Ladder.ClipmapRes) : 0.0f,
			float(RoughnessNormals.UsableRes));

		for (uint32 LodIndex = 0; LodIndex < WATER_MAX_ANCHOR_LODS; ++LodIndex)
		{
			Parameters->InRoughnessNormalsAnchors[LodIndex] = RoughnessNormals.LadderGridAnchors.PerLOD[LodIndex];
		}

		const int32 NumCascades = FFTData.WaveTextures.Num();
		if (WaveContext.Foam)
		{
			Parameters->InFoamChopSquared = FMath::Square(FFTParams.Chop);

			// A single batch writes foam directly and only needs a dummy UAV binding.
			const uint32 NumTexels = NumCascades > WaterFFTMaxCascadesPerCompositePass
				? WaveContext.Foam->RenderTarget.TileCapacity * FMath::Square(WaterRenderTarget::TileSize)
				: 1;
			FRDGBufferRef Derivatives = InGraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), NumTexels), TEXT("WaterFoam.FFTDerivatives"));
			Parameters->FoamDerivatives = InGraphBuilder.CreateUAV(Derivatives);
		}

		FRDGTextureSRVRef BlackDummy = InGraphBuilder.CreateSRV(FRDGTextureSRVDesc(GSystemTextures.GetBlackDummy(InGraphBuilder)));
		Parameters->InFFTSampler = TStaticSamplerState<SF_Trilinear, AM_Wrap, AM_Wrap, AM_Wrap>::GetRHI();

		const FWaterZoneStaticInfo& WaterZoneInfo = *WaveContext.Zone;
		FRHITexture* InfoTextureRHI = WaterZoneInfo.TextureArray;
		Parameters->InWaterInfoTexture = InfoTextureRHI ? InfoTextureRHI : GBlackArrayTexture->TextureRHI.GetReference();
		const FIntPoint InfoExtent = WaterZoneInfo.TextureArray ? WaterZoneInfo.TextureArray->GetDesc().Extent : FIntPoint(1, 1);
		Parameters->InWaterInfoTextureSize = FVector2f(InfoExtent);
		// The AABBs move into the atlas snapshot's translated space in double, matching WaterResolveInputData positions.
		Parameters->InWaterInfoNumSlices = InfoTextureRHI ? static_cast<uint32>(WaterZoneInfo.NumSlices) : 0u;

		for (int32 SliceIndex = 0; SliceIndex < WATER_INFO_MAX_SLICES; ++SliceIndex)
		{
			const FVector4d& SliceAABB = WaterZoneInfo.SliceAABBs[SliceIndex];
			Parameters->InWaterInfoAABBsViewRelative[SliceIndex] = FVector4f(
				static_cast<float>(SliceAABB.X + PreViewTranslation.X),
				static_cast<float>(SliceAABB.Y + PreViewTranslation.Y),
				static_cast<float>(SliceAABB.Z + PreViewTranslation.X),
				static_cast<float>(SliceAABB.W + PreViewTranslation.Y));
		}

		Parameters->InWaterInfoHeightExtent = WaterZoneInfo.HeightExtents;
		Parameters->InWaterInfoGroundZMin = WaterZoneInfo.GroundZMin;
		// Zero when falling back to the black dummy so FlowAligned decodes zero flow rather than garbage.
		Parameters->InMaxFlowVelocity = WaterZoneInfo.TextureArray ? FWaterUtils::GetWaterMaxFlowVelocity(true) : 0.0f;

		FRHITexture* DirectionTextureRHI = GetDirectionTexture_RenderThread();
		const bool bHasDirectionTexture = DirectionTextureRHI && DirectionTextureRHI->GetDesc().Dimension == ETextureDimension::Texture2D;
		Parameters->InDirectionTexture = bHasDirectionTexture ? DirectionTextureRHI : GBlackTexture->TextureRHI.GetReference();
		Parameters->InDirectionTextureSampler = TStaticSamplerState<SF_Bilinear>::GetRHI();

		const FVector2d Origin = DirectionMode == EWaterWaveDirectionMode::Directional ? FVector2d(Direction) : FVector2d(Center.X + PreViewTranslation.X, Center.Y + PreViewTranslation.Y);
		Parameters->InTargetPositionAndDirection = FVector4f(static_cast<float>(Origin.X), static_cast<float>(Origin.Y), 0.0f, bFlipDirection ? -1.0f : 1.0f);

		// Wrap in double precision for each cascade. A float offset in the largest domain can lose several texels of the smallest waves.
		const int32 NumHeadings = DirectionMode == EWaterWaveDirectionMode::Directional ? 1 : WATER_NUM_BRACKETS;
		TArray<FVector2f> GridPhaseOffsets;
		GridPhaseOffsets.SetNumUninitialized(NumCascades * NumHeadings * WATER_MAX_ANCHOR_LODS);

		for (int32 HeadingIndex = 0; HeadingIndex < NumHeadings; ++HeadingIndex)
		{
			FVector2d Axis = Origin * (bFlipDirection ? -1.0 : 1.0);
			if (DirectionMode != EWaterWaveDirectionMode::Directional)
			{
				const double Angle = 2.0 * UE_DOUBLE_PI * HeadingIndex / WATER_NUM_BRACKETS;
				Axis = FVector2d(FMath::Cos(Angle), FMath::Sin(Angle));
			}

			for (int32 LodIndex = 0; LodIndex < WATER_MAX_ANCHOR_LODS; ++LodIndex)
			{
				const FVector2d& GridCenter = WaveContext.Atlas->LadderGridAnchors.GridCenterWorld[LodIndex];
				const double U = GridCenter.X * Axis.X + GridCenter.Y * Axis.Y;
				const double V = GridCenter.Y * Axis.X - GridCenter.X * Axis.Y;

				for (int32 CascadeIndex = 0; CascadeIndex < NumCascades; ++CascadeIndex)
				{
					const double Domain = FFTData.DomainSizes[CascadeIndex];
					const int32 Index = (CascadeIndex * NumHeadings + HeadingIndex) * WATER_MAX_ANCHOR_LODS + LodIndex;
					GridPhaseOffsets[Index] = FVector2f(float(FMath::Fmod(U, Domain)), float(FMath::Fmod(V, Domain)));
				}
			}
		}

		FRDGBufferRef PhaseBuffer = CreateStructuredBuffer(InGraphBuilder, TEXT("FWaterInputFFTProxy::GridPhaseOffsets"), MoveTemp(GridPhaseOffsets));
		Parameters->InGridPhaseOffsets = InGraphBuilder.CreateSRV(PhaseBuffer);

		FGlobalShaderMap* ShaderMap = GetGlobalShaderMap(GMaxRHIShaderPlatform);

		const bool bNormalsPhase = WaveContext.Displacement && WaveContext.Displacement->IsNormalsPhase();
		const bool bManualFiltering = bNormalsPhase && CVarWaterFFTManualFiltering.GetValueOnRenderThread();

		const uint32 PageListIndex = WaveContext.Foam ? 0u : Parameters->InPageListIndex;
		FRDGBufferRef GenerateArgs = WaveContext.Foam ? Parameters->Foam.Tiles.GenerateArgs.GetBuffer() : Parameters->GenerateArgsBuffer.GetBuffer();

		for (int32 CascadeBegin = 0; CascadeBegin < NumCascades; CascadeBegin += WaterFFTMaxCascadesPerCompositePass)
		{
			const int32 BatchCount = FMath::Min(WaterFFTMaxCascadesPerCompositePass, NumCascades - CascadeBegin);

			// Per-pass copy of the shared params; override only the cascade-window bindings.
			FWaterInputFFTCS::FParameters* BatchParameters = InGraphBuilder.AllocParameters<FWaterInputFFTCS::FParameters>();
			*BatchParameters = *Parameters;

			// Shape stores variance once on the first batch. Foam applies it after accumulating all derivatives.
			BatchParameters->InFirstCascade = CascadeBegin;
			BatchParameters->InIsLastCascadeBatch = CascadeBegin + BatchCount == NumCascades ? 1 : 0;

			// Follow-up cascade windows accumulate onto the texels the first window wrote, so they must go through
			// the tracked UAV to barrier against it - never overlap dispatches within one input.
			if (CascadeBegin > 0 && WaveContext.Displacement)
			{
				BatchParameters->OutDisplacements = WaveContext.Displacement->OutDisplacementsTrackedUAV;
			}

			FRDGTextureSRVRef* Slots[] = { &BatchParameters->InFFTWaves_0, &BatchParameters->InFFTWaves_1, &BatchParameters->InFFTWaves_2, &BatchParameters->InFFTWaves_3 };
			static_assert(UE_ARRAY_COUNT(Slots) == WaterFFTMaxCascadesPerCompositePass);

			BatchParameters->InFFTInvDomainSizes = FVector4f(0.0f, 0.0f, 0.0f, 0.0f);
			BatchParameters->InFFTLodBiases = FVector4f(0.0f, 0.0f, 0.0f, 0.0f);
			BatchParameters->InFFTLastMips = FUintVector4(0, 0, 0, 0);

			for (int32 Slot = 0; Slot < WaterFFTMaxCascadesPerCompositePass; ++Slot)
			{
				if (Slot >= BatchCount)
				{
					*Slots[Slot] = BlackDummy;
					continue;
				}

				const int32 Index = CascadeBegin + Slot;
				FRDGTextureRef Texture = FFTData.WaveTextures[Index];
				*Slots[Slot] = InGraphBuilder.CreateSRV(FRDGTextureSRVDesc(Texture));

				BatchParameters->InFFTInvDomainSizes[Slot] = 1.0f / FFTData.DomainSizes[Index];
				BatchParameters->InFFTLodBiases[Slot] = FMath::Log2(0.25f * Texture->Desc.Extent.X / FFTData.DomainSizes[Index]);
				BatchParameters->InFFTLastMips[Slot] = Texture->Desc.NumMips - 1;
			}

			FWaterInputFFTCS::FPermutationDomain PermutationDomain;
			PermutationDomain.Set<FWaterInputFFTCS::FFoam>(WaveContext.Foam != nullptr);
			PermutationDomain.Set<FWaterInputFFTCS::FPackedDisplacement>(bNormalsPhase);
			PermutationDomain.Set<FWaterInputFFTCS::FManualFiltering>(bManualFiltering);
			PermutationDomain.Set<FWaterInputFFTCS::FDirectionMode>(static_cast<int32>(DirectionMode));
			PermutationDomain.Set<FWaterInputFFTCS::FNumCascades>(BatchCount);

			TShaderMapRef<FWaterInputFFTCS> Shader(ShaderMap, PermutationDomain);

			FComputeShaderUtils::AddPass(
				InGraphBuilder,
				RDG_EVENT_NAME("WaterInputFFT (PageList %u, Cascades %d-%d)", PageListIndex, CascadeBegin, CascadeBegin + BatchCount - 1),
				Shader,
				BatchParameters,
				GenerateArgs,
				PageListIndex * 4 * sizeof(uint32));
		}
	}

private:
	const FWaterFFTData& GetWaves(const FWaterWaveInputContext& Context) const
	{
		float TexelSize = Context.ShapeAtlas->GetTexelSizeLOD0();
		if (Context.NormalsAtlas && Context.NormalsAtlas->GetTexelSizeLOD0() > 0.0f)
		{
			TexelSize = FMath::Min(TexelSize, Context.NormalsAtlas->GetTexelSizeLOD0());
		}

		if (Context.Foam)
		{
			const FWaterRenderTargetInputDispatchData& Target = Context.Foam->RenderTarget;
			TexelSize = FMath::Min(TexelSize, Target.WorldExtent / Target.Resolution);
		}

		return Context.FFTCache->GetOrCompute(FFTParams, Context.Global->Time, TexelSize);
	}

	FWaterFFTParams FFTParams;
};

float UFFTWaterWaves::GetWaveAttenuationFactor(const FVector& InPosition, float InWaterDepth, float InTargetWaveMaskDepth) const
{
	return GerstnerWaveEvaluation::GetWaveAttenuationFactor(InWaterDepth, InTargetWaveMaskDepth);
}

void UFFTWaterWaves::SetWindSpeed(float InWindSpeed)
{
	if (WindSpeed != InWindSpeed)
	{
		WindSpeed = InWindSpeed;
		BroadcastDataUpdate();
	}
}

void UFFTWaterWaves::SetFetch(float InFetch)
{
	if (Fetch != InFetch)
	{
		Fetch = InFetch;
		BroadcastDataUpdate();
	}
}

void UFFTWaterWaves::SetPropagationDistance(float InPropagationDistance)
{
	if (PropagationDistance != InPropagationDistance)
	{
		PropagationDistance = InPropagationDistance;
		BroadcastDataUpdate();
	}
}

void UFFTWaterWaves::SetSwellSteepness(float InSwellSteepness)
{
	if (SwellSteepness != InSwellSteepness)
	{
		SwellSteepness = InSwellSteepness;
		BroadcastDataUpdate();
	}
}

void UFFTWaterWaves::SetChop(float InChop)
{
	if (Chop != InChop)
	{
		Chop = InChop;
		BroadcastDataUpdate();
	}
}

void UFFTWaterWaves::SetWindAlignment(float InWindAlignment)
{
	if (WindAlignment != InWindAlignment)
	{
		WindAlignment = InWindAlignment;
		BroadcastDataUpdate();
	}
}

void UFFTWaterWaves::SetSmallWaveCutoff(float InSmallWaveCutoff)
{
	if (SmallWaveCutoff != InSmallWaveCutoff)
	{
		SmallWaveCutoff = InSmallWaveCutoff;
		BroadcastDataUpdate();
	}
}

FWaterFFTParams UFFTWaterWaves::MakeFFTParams() const
{
	FWaterFFTParams Params;
	Params.WindSpeed = WindSpeed / 3.6f;
	Params.Gravity = Gravity;
	Params.Chop = Chop;
	Params.WindAlignment = FMath::Clamp(WindAlignment, 0.0f, 1.0f);
	Params.SpectrumType = SpectrumType;
	Params.SmallWaveCutoffCm = SmallWaveCutoff;

	// Leave unused settings at their defaults so they do not distinguish otherwise identical cache keys.
	if (SpectrumType == EWaterFFTSpectrum::Equalizer)
	{
		// Disabled bands stay at 0.0 = -60dB (off).
		Params.EqualizerWavelengthBands[0] = Equalizer.bWavelength1Enabled ? Equalizer.Wavelength1 : 0.0f;
		Params.EqualizerWavelengthBands[1] = Equalizer.bWavelength2Enabled ? Equalizer.Wavelength2 : 0.0f;
		Params.EqualizerWavelengthBands[2] = Equalizer.bWavelength4Enabled ? Equalizer.Wavelength4 : 0.0f;
		Params.EqualizerWavelengthBands[3] = Equalizer.bWavelength8Enabled ? Equalizer.Wavelength8 : 0.0f;
		Params.EqualizerWavelengthBands[4] = Equalizer.bWavelength16Enabled ? Equalizer.Wavelength16 : 0.0f;
		Params.EqualizerWavelengthBands[5] = Equalizer.bWavelength32Enabled ? Equalizer.Wavelength32 : 0.0f;
		Params.EqualizerWavelengthBands[6] = Equalizer.bWavelength64Enabled ? Equalizer.Wavelength64 : 0.0f;
		Params.EqualizerWavelengthBands[7] = Equalizer.bWavelength128Enabled ? Equalizer.Wavelength128 : 0.0f;
		Params.EqualizerWavelengthBands[8] = Equalizer.bWavelength256Enabled ? Equalizer.Wavelength256 : 0.0f;
		Params.EqualizerWavelengthBands[9] = Equalizer.bWavelength512Enabled ? Equalizer.Wavelength512 : 0.0f;
		Params.EqualizerWavelengthBands[10] = Equalizer.bWavelength1024Enabled ? Equalizer.Wavelength1024 : 0.0f;
		Params.EqualizerWavelengthBands[11] = Equalizer.bWavelength2048Enabled ? Equalizer.Wavelength2048 : 0.0f;
		Params.EqualizerWavelengthBands[12] = Equalizer.bWavelength4096Enabled ? Equalizer.Wavelength4096 : 0.0f;
		Params.EqualizerWavelengthBands[13] = Equalizer.bWavelength8192Enabled ? Equalizer.Wavelength8192 : 0.0f;
		Params.EqualizerWavelengthBands[14] = Equalizer.bWavelength16384Enabled ? Equalizer.Wavelength16384 : 0.0f;
		Params.EqualizerWavelengthBands[15] = Equalizer.bWavelength32768Enabled ? Equalizer.Wavelength32768 : 0.0f;
		Params.EqualizerWavelengthBands[16] = Equalizer.bWavelength65536Enabled ? Equalizer.Wavelength65536 : 0.0f;
		Params.EqualizerWavelengthBands[17] = Equalizer.bWavelength131072Enabled ? Equalizer.Wavelength131072 : 0.0f;
		Params.EqualizerWavelengthBands[18] = Equalizer.bWavelength262144Enabled ? Equalizer.Wavelength262144 : 0.0f;
		Params.EqualizerWavelengthBands[19] = Equalizer.bWavelength524288Enabled ? Equalizer.Wavelength524288 : 0.0f;
	}
	else
	{
		Params.FetchLengthCm = Fetch * 100000.0f;
		if (PropagationDistance > 0.0f)
		{
			Params.PropagationDistanceCm = PropagationDistance * 100000.0f;
			Params.SwellSteepness = SwellSteepness;
		}
	}

	return Params;
}

struct UFFTWaterWaves::FMaxWaveHeightCache
{
	FWaterFFTParams Params;
	float MaxWaveHeight = 0.0f;
};

float UFFTWaterWaves::GetMaxWaveHeight() const
{
	FWaterFFTParams Params = MakeFFTParams();
	if (!IsInGameThread())
	{
		return Params.EstimateMaxWaveHeight();
	}

	// Compare effective spectrum values so direct property edits, undo and animation need no invalidation hooks.
	// Chop affects horizontal displacement only. Callers apply source and component weights.
	Params.Chop = 0.0f;
	if (MaxWaveHeightCache && MaxWaveHeightCache->Params == Params)
	{
		return MaxWaveHeightCache->MaxWaveHeight;
	}

	if (!MaxWaveHeightCache)
	{
		MaxWaveHeightCache = MakePimpl<FMaxWaveHeightCache>();
	}

	MaxWaveHeightCache->Params = Params;
	MaxWaveHeightCache->MaxWaveHeight = Params.EstimateMaxWaveHeight();
	return MaxWaveHeightCache->MaxWaveHeight;
}

FWaterInputWavesProxy* UFFTWaterWaves::CreateRenderProxy() const
{
	if (Weight <= UE_KINDA_SMALL_NUMBER)
	{
		return nullptr;
	}

	FWaterInputFFTProxy* Proxy = new FWaterInputFFTProxy(MakeFFTParams());
	Proxy->SetWeight(Weight);

	return Proxy;
}
