// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WaterFFT.h"

#include "CoreGlobals.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "GenerateMips.h"
#include "WaterProfiling.h"
#include "GlobalShader.h"
#include "MultiGPU.h"
#include "RenderCaptureInterface.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RHI.h"
#include "RHIGlobals.h"
#include "RHIStaticStates.h"
#include "ShaderCompilerCore.h"
#include "ShaderPermutation.h"
#include "SystemTextures.h"
#include "WaterFFTRoughnessDefinitions.h"
#include "WaterModule.h"
#include "HAL/IConsoleManager.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/CoreMiscDefines.h"
#include "Utils/WaterMipGeneration.h"

namespace WaterFFT
{
	static bool bTriggerRenderCapture = false;
	static FAutoConsoleVariableRef CVarTriggerRenderCapture(
		TEXT("r.Water.FFT.TriggerRenderCapture"),
		bTriggerRenderCapture,
		TEXT("Trigger a render capture of the water FFT passes."),
		ECVF_RenderThreadSafe);

	static TAutoConsoleVariable<int32> CVarResolution(
		TEXT("r.Water.FFT.Resolution"),
		256,
		TEXT("FFT resolution per cascade. 128, 256 (default) or 512. Other values use 256. Capped by GPU limits."),
		ECVF_RenderThreadSafe | ECVF_Scalability);

	static int32 GetMaxSupportedResolution()
	{
		// A device can expose more threads than the shader platform allows us to compile.
		const uint32 PlatformLimit = FDataDrivenShaderPlatformInfo::GetMaxComputeWorkgroupInvocations(GMaxRHIShaderPlatform);
		const uint32 MaxThreadsPerGroup = FMath::Min(PlatformLimit, GetMaxWorkGroupInvocations());
		const uint64 MaxSharedMemoryBytes = GetMaxComputeSharedMemory();

		// WaterFFTCompute.usf uses four groupshared float3 arrays. Some backends pad float3 to 16 bytes.
		constexpr uint32 BytesPerThread = 4 * 16;
		for (uint32 Size : { 512u, 256u, 128u })
		{
			if (Size <= MaxThreadsPerGroup && Size * BytesPerThread <= MaxSharedMemoryBytes)
			{
				return int32(Size);
			}
		}

		return 0;
	}

	static int32 GetResolution()
	{
		const int32 Value = CVarResolution.GetValueOnRenderThread();
		const int32 Requested = Value == 128 || Value == 512 ? Value : 256;
		const int32 MaxSupported = GetMaxSupportedResolution();

		if (MaxSupported == 0)
		{
			UE_CALL_ONCE([]
			{
				UE_LOGF(LogWater, Error, "FFT waves disabled. The GPU cannot run the minimum FFT resolution of 128.");
			});
		}
		else if (Requested > MaxSupported)
		{
			UE_CALL_ONCE([](int32 RequestedSize, int32 SupportedSize)
			{
				UE_LOGF(LogWater, Warning, "r.Water.FFT.Resolution=%d exceeds the platform or GPU limits. Using %d.", RequestedSize, SupportedSize);
			}, Requested, MaxSupported);
		}

		return FMath::Min(Requested, MaxSupported);
	}

	static TAutoConsoleVariable<float> CVarTimeScale(
		TEXT("r.Water.FFT.TimeScale"),
		1.0f,
		TEXT("Scales the simulation time driving the FFT ocean animation."),
		ECVF_RenderThreadSafe);

	static TAutoConsoleVariable<bool> CVarBatchMips(
		TEXT("r.Water.FFT.BatchMips"),
		true,
		TEXT("Generate up to four mip levels per dispatch and overlap independent cascades. 0 restores serial mip generation."),
		ECVF_RenderThreadSafe);

	static TAutoConsoleVariable<bool> CVarOverlap(
		TEXT("r.Water.FFT.Overlap"),
		true,
		TEXT("Keep required FFT textures allocated until the graph ends, allowing independent FFT work to overlap without reusing its memory. Uses more temporary GPU memory. 0 restores transient lifetimes."),
		ECVF_RenderThreadSafe);

	static TAutoConsoleVariable<float> CVarCascadeMultiplier(
		TEXT("r.Water.FFT.CascadeMultiplier"),
		32.0f,
		TEXT("Ratio between successive cascade domain sizes. Larger = fewer cascades, cheaper. Default 32."),
		ECVF_RenderThreadSafe);

	static TAutoConsoleVariable<float> CVarSmallestCascadeDomainCm(
		TEXT("r.Water.FFT.SmallestCascadeDomainCm"),
		128.0f,
		TEXT("Domain size (cm) of the first (smallest) FFT cascade. Default 128."),
		ECVF_RenderThreadSafe);

	enum class ETextureUsage : uint8
	{
		Active,
		Dummy
	};

	static FRDGTextureRef CreateTexture(FRDGBuilder& GraphBuilder, const FRDGTextureDesc& Desc, const TCHAR* Name, ETextureUsage Usage = ETextureUsage::Active)
	{
		FRDGTextureRef Texture = GraphBuilder.CreateTexture(Desc, Name);
		if (Usage == ETextureUsage::Active && CVarOverlap.GetValueOnRenderThread())
		{
			// Allocate only textures requested by an active FFT. Holding their pooled allocations through the graph prevents
			// later pairs/spectra from aliasing memory still read by earlier dispatches, and defers release transitions to the epilogue.
			// RDG still tracks every access, including the required init -> row -> column -> mip dependencies.
			GraphBuilder.ConvertToExternalTexture(Texture);
		}

		return Texture;
	}

	constexpr float MinWindSpeed = 0.1f;

	static float GetJONSWAPPeakWavelength(float Wind, float Fetch, float Gravity)
	{
		const float PeakFrequency = 22.0f * FMath::Pow(Gravity * Gravity / (Wind * Fetch), 1.0f / 3.0f);
		return 2.0f * UE_PI * Gravity / FMath::Square(PeakFrequency);
	}

	static float GetEqualizerMaxWavelength(float Wind, float Gravity)
	{
		return 2.0f * UE_PI * FMath::Square(Wind) / Gravity;
	}

	// Integrate over wavelength in metres. With deep-water dispersion omega^2 = 2*pi*g/lambda,
	// the common g^2/omega^5 term becomes lambda/(8*pi^2) after changing variables.
	static float IntegrateJONSWAP(const FWaterFFTParams& Params, float Gravity, float Cutoff)
	{
		const float Wind = Params.WindSpeed;
		const float Fetch = FMath::Max(Params.FetchLengthCm * 0.01f, 1000.0f);
		const float Wavelength = GetJONSWAPPeakWavelength(Wind, Fetch, Gravity);
		const float Scale = WATER_FFT_SPECTRUM_POWER_SCALE * 0.076f * FMath::Pow(Wind * Wind / (Fetch * Gravity), 0.22f);
		const float Steepness = FMath::Clamp((Params.SwellSteepness - 0.01f) / 0.04f, 0.0f, 1.0f);
		const float Decay = FMath::Lerp(5.0e-8f, 3.6e-7f, Steepness) * FMath::Max(Params.PropagationDistanceCm * 0.01f, 0.0f);

		// The long-wave tail falls at least as fast as exp(-ratio^2). Three characteristic wavelengths retain over 99.9% of its energy.
		constexpr int32 SampleCount = 16;
		constexpr float Step = 3.0f / SampleCount;
		const float RelativeCutoff = Cutoff / Wavelength;
		float Integral = 0.0f;

		for (int32 Index = 0; Index < SampleCount; ++Index)
		{
			const float Ratio = (Index + 0.5f) * Step;
			const float FrequencyOffset = 1.0f / FMath::Sqrt(Ratio) - 1.0f;
			const float Sigma = FrequencyOffset <= 0.0f ? 0.07f : 0.09f;
			const float Excess = FMath::Max(FrequencyOffset, 0.0f);
			float Exponent = -1.25f * Ratio * Ratio - FMath::Square(RelativeCutoff / Ratio);
			Exponent += FMath::Loge(3.3f) * FMath::Exp(-0.5f * FMath::Square(FrequencyOffset / Sigma));
			Exponent -= Decay * (1.0f + 19.0f * Excess * FMath::Sqrt(Excess));
			Integral += Ratio * FMath::Exp(Exponent);
		}

		return Scale * FMath::Square(Wavelength) * Step * Integral;
	}

	static float IntegrateEqualizer(const FWaterFFTParams& Params, float Gravity, float Cutoff)
	{
		// Integrate in log2 wavelength. The slider is linear in dB within each octave, and can change by 100 dB between neighbours.
		// Five-point Gauss-Legendre nodes and weights on [0,1] sample both sides of narrow peaks.
		constexpr float Nodes[] = { 0.04691008f, 0.23076534f, 0.5f, 0.76923466f, 0.95308992f };
		constexpr float Weights[] = { 0.11846344f, 0.23931434f, 0.28444444f, 0.23931434f, 0.11846344f };
		const float MaxWavelength = GetEqualizerMaxWavelength(Params.WindSpeed, Gravity);
		float Integral = 0.0f;
		float BandStart = 0.01f;
		// The spectrum shader rejects wave numbers below 0.0001 rad/m.
		const float Limit = FMath::Min(2.0f * MaxWavelength, 2.0f * UE_PI / 0.0001f);

		for (int32 Band = 0; BandStart < Limit; ++Band, BandStart *= 2.0f)
		{
			// Beyond the last slider the shader holds its power constant.
			const float Low = Params.EqualizerWavelengthBands[FMath::Min(Band, WaterFFTEqualizerBandCount - 1)];
			const float High = Params.EqualizerWavelengthBands[FMath::Min(Band + 1, WaterFFTEqualizerBandCount - 1)];
			for (int32 Sample = 0; Sample < UE_ARRAY_COUNT(Nodes); ++Sample)
			{
				const float Wavelength = BandStart * FMath::Exp2(Nodes[Sample]);
				const float Slider = FMath::Lerp(Low, High, Nodes[Sample]);
				const float Attenuation = FMath::Square(FMath::Square(Wavelength / MaxWavelength)) + FMath::Square(Cutoff / Wavelength);
				const float Power = FMath::Exp(FMath::Loge(10.0f) * (10.0f * Slider - 6.0f) - Attenuation);
				Integral += Weights[Sample] * FMath::Square(Wavelength) * Power;
			}
		}

		constexpr float BaselinePower = WATER_FFT_SPECTRUM_POWER_SCALE * 0.0081f;
		return BaselinePower * FMath::Loge(2.0f) * Integral;
	}
}

float FWaterFFTParams::EstimateMaxWaveHeight() const
{
	if (WindSpeed < WaterFFT::MinWindSpeed || Gravity <= 0.0f)
	{
		return 0.0f;
	}

	const float GravityMS2 = Gravity * 0.01f;
	const float Cutoff = SmallWaveCutoffCm * 0.01f;
	const float Integral = SpectrumType == EWaterFFTSpectrum::Equalizer ? WaterFFT::IntegrateEqualizer(*this, GravityMS2, Cutoff) : WaterFFT::IntegrateJONSWAP(*this, GravityMS2, Cutoff);

	// Integrate the symmetric spreading function over one quadrant, accounting for both propagation directions.
	const float Exponent = 1.0f + 4.0f * WindAlignment;
	constexpr int32 AngleCount = 8;
	float AngularSum = 0.0f;
	for (int32 Index = 0; Index < AngleCount; ++Index)
	{
		const float Angle = (Index + 0.5f) * (0.5f * UE_PI / AngleCount);
		AngularSum += FMath::Pow(FMath::Cos(Angle), Exponent);
	}

	const float ReverseWeight = 1.0f - 0.7f * FMath::Square(WindAlignment);
	const float DirectionPower = 4.0f * Exponent * AngularSum / AngleCount * (1.0f + FMath::Square(ReverseWeight));
	const float Variance = DirectionPower * Integral / (8.0f * UE_PI * UE_PI);

	// Five standard deviations approximate the 90th percentile of the largest absolute displacement in a patch.
	constexpr float PeakFactor = 5.0f;
	return PeakFactor * 100.0f * FMath::Sqrt(Variance);
}

class FWaterFFTEqualizer : SHADER_PERMUTATION_BOOL("FFT_EQUALIZER");

class FWaterFFTSpectrumInitCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FWaterFFTSpectrumInitCS);
	SHADER_USE_PARAMETER_STRUCT(FWaterFFTSpectrumInitCS, FGlobalShader);

	class FSingleCascade : SHADER_PERMUTATION_BOOL("SINGLE_CASCADE");
	using FPermutationDomain = TShaderPermutationDomain<FWaterFFTEqualizer, FSingleCascade>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D, OutH0_0)
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D, OutH0_1)
		SHADER_PARAMETER(FVector2f, InInvDomainSize01)
		SHADER_PARAMETER(FVector2f, InInnerCutoffMult01)
		SHADER_PARAMETER(uint32, InFirstRung)
		SHADER_PARAMETER(uint32, InPairStartIndex)
		SHADER_PARAMETER(int32, InResolution)
		SHADER_PARAMETER(float, InWindSpeed)
		SHADER_PARAMETER(float, InGravity)
		SHADER_PARAMETER(float, InWindAlignment)
		SHADER_PARAMETER(float, InSmallWaveCutoff)
		SHADER_PARAMETER(float, InFetchLength)
		SHADER_PARAMETER(float, InPropagationDistance)
		SHADER_PARAMETER(float, InSwellSteepness)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float>, InEqualizerWavelengthBands)
	END_SHADER_PARAMETER_STRUCT()
};
IMPLEMENT_GLOBAL_SHADER(FWaterFFTSpectrumInitCS, "/Plugin/Water/Private/Inputs/FFT/WaterFFTSpectrumInit.usf", "MainCS", SF_Compute);

class FWaterFFTComputeCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FWaterFFTComputeCS);
	SHADER_USE_PARAMETER_STRUCT(FWaterFFTComputeCS, FGlobalShader);

	class FRowPass : SHADER_PERMUTATION_BOOL("ROW_PASS");
	class FSingleCascade : SHADER_PERMUTATION_BOOL("SINGLE_CASCADE");
	class FResolution : SHADER_PERMUTATION_SPARSE_INT("WATER_FFT_RESOLUTION", 128, 256, 512);
	using FPermutationDomain = TShaderPermutationDomain<FRowPass, FSingleCascade, FResolution>;

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		const FPermutationDomain Permutation(Parameters.PermutationId);
		return uint32(Permutation.Get<FResolution>()) <= FDataDrivenShaderPlatformInfo::GetMaxComputeWorkgroupInvocations(Parameters.Platform);
	}

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		const FPermutationDomain Permutation(Parameters.PermutationId);
		OutEnvironment.SetDefine(TEXT("FFT_BUTTERFLY_COUNT"), FMath::FloorLog2(Permutation.Get<FResolution>()));
	}

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2D, InH0_0)
		SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2D, InH0_1)
		SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2D, InR_0)
		SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2D, InI_0)
		SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2D, InR_1)
		SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2D, InI_1)
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D, OutR_0)
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D, OutI_0)
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D, OutR_1)
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D, OutI_1)
		SHADER_PARAMETER(FVector2f, InInvDomainSize01)
		SHADER_PARAMETER(float, InTime)
		SHADER_PARAMETER(float, InGravity)
		SHADER_PARAMETER(float, InChop)
	END_SHADER_PARAMETER_STRUCT()
};
IMPLEMENT_GLOBAL_SHADER(FWaterFFTComputeCS, "/Plugin/Water/Private/Inputs/FFT/WaterFFTCompute.usf", "MainCS", SF_Compute);

template <typename ShaderParametersType>
static void SetSpectrumParameters(FRDGBuilder& GraphBuilder, const FWaterFFTParams& Params, ShaderParametersType& Parameters)
{
	Parameters.InResolution = Params.Resolution;
	Parameters.InGravity = Params.Gravity / 100.0f;
	Parameters.InWindSpeed = Params.WindSpeed;
	Parameters.InWindAlignment = Params.WindAlignment;
	Parameters.InSmallWaveCutoff = (Params.SmallWaveCutoffCm / 100.0f) / (2.0f * UE_PI);

	if (Params.SpectrumType == EWaterFFTSpectrum::Equalizer)
	{
		FRDGBufferRef Bands = CreateStructuredBuffer(GraphBuilder, TEXT("WaterFFT.EqualizerBands"), MakeArrayView(Params.EqualizerWavelengthBands));
		Parameters.InEqualizerWavelengthBands = GraphBuilder.CreateSRV(Bands);
	}
	else
	{
		Parameters.InFetchLength = Params.FetchLengthCm / 100.0f;
		Parameters.InPropagationDistance = Params.PropagationDistanceCm / 100.0f;
		Parameters.InSwellSteepness = Params.SwellSteepness;
	}
}

class FWaterFFTSlopeVarianceCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FWaterFFTSlopeVarianceCS);
	SHADER_USE_PARAMETER_STRUCT(FWaterFFTSlopeVarianceCS, FGlobalShader);

	using FPermutationDomain = TShaderPermutationDomain<FWaterFFTEqualizer>;

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("WATER_FFT_MAX_CASCADES"), WaterFFTMaxCascades);
	}

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float>, OutVariance)
		SHADER_PARAMETER(uint32, InNumCascades)
		SHADER_PARAMETER(float, InMinFootprintLog2)
		SHADER_PARAMETER_ARRAY(FVector4f, InVarianceCascades, [WaterFFTMaxCascades])
		SHADER_PARAMETER(int32, InResolution)
		SHADER_PARAMETER(float, InWindSpeed)
		SHADER_PARAMETER(float, InGravity)
		SHADER_PARAMETER(float, InWindAlignment)
		SHADER_PARAMETER(float, InSmallWaveCutoff)
		SHADER_PARAMETER(float, InFetchLength)
		SHADER_PARAMETER(float, InPropagationDistance)
		SHADER_PARAMETER(float, InSwellSteepness)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float>, InEqualizerWavelengthBands)
	END_SHADER_PARAMETER_STRUCT()
};
IMPLEMENT_GLOBAL_SHADER(FWaterFFTSlopeVarianceCS, "/Plugin/Water/Private/Inputs/FFT/WaterFFTSlopeVariance.usf", "MainCS", SF_Compute);

static FRDGTextureRef GenerateSlopeVarianceLookup(FRDGBuilder& GraphBuilder, const FWaterFFTParams& Params, TConstArrayView<float> DomainSizes, float CascadeMultiplier, float& OutMinFootprintLog2)
{
	check(!DomainSizes.IsEmpty() && DomainSizes.Num() <= WaterFFTMaxCascades);

	// The cascades share one lookup in world space. Doubling the texel size shifts the footprint range by one octave.
	const float MinTexelLog2 = FMath::Log2(DomainSizes[0] / float(Params.Resolution));
	const float MaxTexelLog2 = FMath::Log2(DomainSizes.Last() / float(Params.Resolution));
	OutMinFootprintLog2 = MinTexelLog2 + WATER_FFT_VARIANCE_MIN_LOG2;
	const uint32 SampleCount = WATER_FFT_VARIANCE_SAMPLES + FMath::CeilToInt((MaxTexelLog2 - MinTexelLog2) / WATER_FFT_VARIANCE_LOG2_STEP);

	FRDGTextureRef Variance = GraphBuilder.CreateTexture(FRDGTextureDesc::Create2D(FIntPoint(SampleCount, 1), PF_R32_FLOAT,
		FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_UAV), TEXT("WaterFFTSlopeVariance"));

	FWaterFFTSlopeVarianceCS::FParameters* Parameters = GraphBuilder.AllocParameters<FWaterFFTSlopeVarianceCS::FParameters>();
	SetSpectrumParameters(GraphBuilder, Params, *Parameters);
	Parameters->InNumCascades = DomainSizes.Num();
	Parameters->InMinFootprintLog2 = OutMinFootprintLog2;
	Parameters->OutVariance = GraphBuilder.CreateUAV(Variance);

	// The inverse FFT processes cascades in pairs. If either meets the cutoff, both contribute resolved slopes.
	for (int32 CascadeIndex = 0; CascadeIndex < DomainSizes.Num(); ++CascadeIndex)
	{
		const int32 PairLastIndex = FMath::Min((CascadeIndex / 2) * 2 + 1, DomainSizes.Num() - 1);
		Parameters->InVarianceCascades[CascadeIndex] = FVector4f(
			DomainSizes[CascadeIndex] / 100.0f,
			CascadeIndex + 1 == DomainSizes.Num() ? 0.0f : CascadeMultiplier,
			DomainSizes[PairLastIndex] >= Params.SmallestDomainCm ? 1.0f : 0.0f,
			0.0f);
	}

	FWaterFFTSlopeVarianceCS::FPermutationDomain Permutation;
	Permutation.Set<FWaterFFTEqualizer>(Params.SpectrumType == EWaterFFTSpectrum::Equalizer);
	TShaderMapRef<FWaterFFTSlopeVarianceCS> Shader(GetGlobalShaderMap(GMaxRHIShaderPlatform), Permutation);

	FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("WaterFFT.SlopeVariance Model"), Shader, Parameters, FIntVector(SampleCount, 1, 1));

	return Variance;
}

void FWaterFFTSlopeVarianceCache::BeginFrame(uint64 InFrameNumber)
{
	FrameNumber = InFrameNumber;

	// Animated spectra can produce a new key every frame. Allow intermittent use without keeping every past setting.
	Entries.RemoveAll([InFrameNumber](const FEntry& Entry) { return InFrameNumber > Entry.LastUsedFrame + 2; });
}

FRDGTextureRef FWaterFFTSlopeVarianceCache::GetOrCompute(FRDGBuilder& GraphBuilder, const FWaterFFTParams& Params, TConstArrayView<float> DomainSizes,
	float CascadeMultiplier, float& OutMinFootprintLog2, const TSharedPtr<FWaterProfilingCollector>& TimingCollector, const FString& SpectrumLabel)
{
	FWaterFFTParams Key = Params;
	Key.Time = 0.0f;
	Key.Chop = 0.0f;

	for (FEntry& Entry : Entries)
	{
		if (Entry.Params == Key && Entry.BaseDomainCm == DomainSizes[0] && Entry.NumCascades == DomainSizes.Num() && Entry.CascadeMultiplier == CascadeMultiplier)
		{
			Entry.LastUsedFrame = FrameNumber;
			OutMinFootprintLog2 = Entry.MinFootprintLog2;
			return GraphBuilder.RegisterExternalTexture(Entry.Texture);
		}
	}

	WATER_GPU_PROFILING_SCOPE(GraphBuilder, TimingCollector, EWaterProfilingCategory::FFTVariance, SpectrumLabel);

	// A later view family can reuse this scene-wide lookup on a different GPU.
	RDG_GPU_MASK_SCOPE(GraphBuilder, FRHIGPUMask::All());

	FRDGTextureRef Texture = GenerateSlopeVarianceLookup(GraphBuilder, Key, DomainSizes, CascadeMultiplier, OutMinFootprintLog2);
	FEntry& Entry = Entries.AddDefaulted_GetRef();
	Entry.Params = Key;
	Entry.BaseDomainCm = DomainSizes[0];
	Entry.NumCascades = DomainSizes.Num();
	Entry.CascadeMultiplier = CascadeMultiplier;
	Entry.MinFootprintLog2 = OutMinFootprintLog2;
	Entry.LastUsedFrame = FrameNumber;
	Entry.Texture = GraphBuilder.ConvertToExternalTexture(Texture);

	return Texture;
}

static void AllocateWaveTextures(FRDGBuilder& InGraphBuilder, const FWaterFFTParams& Params, FWaterFFTData& Data)
{
	// TextureDesc is for intermediate temp buffers - no mips needed.
	Data.TextureDesc = FRDGTextureDesc::Create2D(FIntPoint(Params.Resolution, Params.Resolution), PF_FloatRGBA, FClearValueBinding::None, TexCreate_UAV | TexCreate_ShaderResource);

	// Wave output textures get a full mip chain so the compositing step can sample lower mips.
	Data.NumMips = FMath::FloorLog2(Params.Resolution) + 1;

	ETextureCreateFlags WaveFlags = TexCreate_UAV | TexCreate_ShaderResource;
	if (RHIGetInterfaceType() == ERHIInterfaceType::OpenGL || !FGenerateMips::WillFormatSupportCompute(PF_FloatRGBA))
	{
		WaveFlags |= TexCreate_RenderTargetable;
	}

	const FRDGTextureDesc WavesDesc = FRDGTextureDesc::Create2D(FIntPoint(Params.Resolution, Params.Resolution), PF_FloatRGBA, FClearValueBinding::None, WaveFlags, Data.NumMips);

	Data.WaveTextures.SetNum(Data.DomainSizes.Num());
	for (int32 CascadeIndex = 0; CascadeIndex < Data.DomainSizes.Num(); ++CascadeIndex)
	{
		const int32 PairLastIndex = FMath::Min((CascadeIndex / 2) * 2 + 1, Data.DomainSizes.Num() - 1);
		if (Data.DomainSizes[PairLastIndex] < Params.SmallestDomainCm)
		{
			Data.WaveTextures[CascadeIndex] = GSystemTextures.GetBlackDummy(InGraphBuilder);
			continue;
		}

		// RDG retains the name pointer until graph execution.
		const FString* TextureName = InGraphBuilder.AllocObject<FString>(FString::Printf(TEXT("WaterFFTWave%d"), CascadeIndex));
		Data.WaveTextures[CascadeIndex] = WaterFFT::CreateTexture(InGraphBuilder, WavesDesc, **TextureName);
	}
}

static void GenerateWaves(FRDGBuilder& InGraphBuilder, const FWaterFFTParams& Params, float CascadeMultiplier, int32 FirstRung,
	FWaterFFTSlopeVarianceCache& VarianceCache, FWaterFFTData& Data, const TSharedPtr<FWaterProfilingCollector>& TimingCollector, const FString& SpectrumLabel)
{
	RDG_EVENT_SCOPE(InGraphBuilder, "WaterFFT");
	RenderCaptureInterface::FScopedCapture RenderCapture(WaterFFT::bTriggerRenderCapture, InGraphBuilder, TEXT("WaterFFT"));
	WaterFFT::bTriggerRenderCapture = false;

	AllocateWaveTextures(InGraphBuilder, Params, Data);

	const int32 NumCascades = Data.DomainSizes.Num();
	FGlobalShaderMap* ShaderMap = GetGlobalShaderMap(GMaxRHIShaderPlatform);
	const int32 NumPairs = (NumCascades + 1) / 2;
	const bool bBatchMips = WaterFFT::CVarBatchMips.GetValueOnRenderThread();

	for (int32 PairIdx = 0; PairIdx < NumPairs; ++PairIdx)
	{
		const int32 CascadeA = PairIdx * 2;
		const int32 CascadeB = CascadeA + 1;
		const bool bHasRealCascadeB = CascadeB < NumCascades;
		if (Data.DomainSizes[bHasRealCascadeB ? CascadeB : CascadeA] < Params.SmallestDomainCm)
		{
			continue;
		}

		// The inner cutoff complements the next cascade's short-wave cutoff in power.
		const float InnerCutoffMultA = bHasRealCascadeB ? CascadeMultiplier : 0.0f;
		const float InnerCutoffMultB = CascadeB + 1 < NumCascades ? CascadeMultiplier : 0.0f;

		const float DomainA = Data.DomainSizes[CascadeA];
		const float DomainB = bHasRealCascadeB ? Data.DomainSizes[CascadeB] : DomainA; // DomainB unused by shader when SINGLE_CASCADE=1, but must be a valid divisor

		const WaterFFT::ETextureUsage SecondSlot = bHasRealCascadeB ? WaterFFT::ETextureUsage::Active : WaterFFT::ETextureUsage::Dummy;
		FRDGTextureRef SpectrumInitial_A = WaterFFT::CreateTexture(InGraphBuilder, Data.TextureDesc, TEXT("WaterFFTSpectrum_A"));
		FRDGTextureRef SpectrumInitial_B = WaterFFT::CreateTexture(InGraphBuilder, Data.TextureDesc, TEXT("WaterFFTSpectrum_B"), SecondSlot);

		{
			FWaterFFTSpectrumInitCS::FParameters* PassParameters = InGraphBuilder.AllocParameters<FWaterFFTSpectrumInitCS::FParameters>();
			PassParameters->OutH0_0 = InGraphBuilder.CreateUAV(FRDGTextureUAVDesc(SpectrumInitial_A, 0, PF_FloatRGBA));
			PassParameters->OutH0_1 = InGraphBuilder.CreateUAV(FRDGTextureUAVDesc(SpectrumInitial_B, 0, PF_FloatRGBA));
			PassParameters->InInvDomainSize01 = FVector2f(100.0f / DomainA, 100.0f / DomainB);
			PassParameters->InInnerCutoffMult01 = FVector2f(InnerCutoffMultA, InnerCutoffMultB);
			PassParameters->InFirstRung = FirstRung;
			PassParameters->InPairStartIndex = CascadeA;

			SetSpectrumParameters(InGraphBuilder, Params, *PassParameters);

			FWaterFFTSpectrumInitCS::FPermutationDomain PermutationDomain;
			PermutationDomain.Set<FWaterFFTEqualizer>(Params.SpectrumType == EWaterFFTSpectrum::Equalizer);
			PermutationDomain.Set<FWaterFFTSpectrumInitCS::FSingleCascade>(!bHasRealCascadeB);
			TShaderMapRef<FWaterFFTSpectrumInitCS> ComputeShader(ShaderMap, PermutationDomain);

			const FIntVector GroupCount = FComputeShaderUtils::GetGroupCount(FIntPoint(Params.Resolution, Params.Resolution), 8);
			WATER_GPU_PROFILING_SCOPE(InGraphBuilder, TimingCollector, EWaterProfilingCategory::FFTSpectrumInit, SpectrumLabel);
			FComputeShaderUtils::AddPass(InGraphBuilder, RDG_EVENT_NAME("WaterFFTSpectrumInit [pair %d]", PairIdx), ComputeShader, PassParameters, GroupCount);
		}

		FRDGTextureRef WaveOutput_A = Data.WaveTextures[CascadeA];
		FRDGTextureRef WaveOutput_B = bHasRealCascadeB ? Data.WaveTextures[CascadeB] : InGraphBuilder.CreateTexture(Data.TextureDesc, TEXT("WaterFFTColDummyOutR_B"));

		{
			WATER_GPU_PROFILING_SCOPE(InGraphBuilder, TimingCollector, EWaterProfilingCategory::FFTInverse, SpectrumLabel);
			FRDGTextureSRVRef SpectrumInitialSRV_A = InGraphBuilder.CreateSRV(FRDGTextureSRVDesc(SpectrumInitial_A));
			FRDGTextureSRVRef SpectrumInitialSRV_B = InGraphBuilder.CreateSRV(FRDGTextureSRVDesc(SpectrumInitial_B));

			FRDGTextureRef WavesTempR_A = WaterFFT::CreateTexture(InGraphBuilder, Data.TextureDesc, TEXT("WaterFFTTempR_A"));
			FRDGTextureRef WavesTempI_A = WaterFFT::CreateTexture(InGraphBuilder, Data.TextureDesc, TEXT("WaterFFTTempI_A"));
			FRDGTextureRef WavesTempR_B = WaterFFT::CreateTexture(InGraphBuilder, Data.TextureDesc, TEXT("WaterFFTTempR_B"), SecondSlot);
			FRDGTextureRef WavesTempI_B = WaterFFT::CreateTexture(InGraphBuilder, Data.TextureDesc, TEXT("WaterFFTTempI_B"), SecondSlot);

			const FIntVector GroupCount(1, Params.Resolution, 1);
			const FVector2f InvDomainSize01 = FVector2f(100.0f / DomainA, 100.0f / DomainB);

			// Row pass: advance spectrum to current time, horizontal FFT.
			{
				FWaterFFTComputeCS::FParameters* PassParameters = InGraphBuilder.AllocParameters<FWaterFFTComputeCS::FParameters>();
				PassParameters->InH0_0 = SpectrumInitialSRV_A;
				PassParameters->InH0_1 = SpectrumInitialSRV_B;
				PassParameters->InR_0 = InGraphBuilder.CreateSRV(FRDGTextureSRVDesc(GSystemTextures.GetBlackDummy(InGraphBuilder)));
				PassParameters->InI_0 = InGraphBuilder.CreateSRV(FRDGTextureSRVDesc(GSystemTextures.GetBlackDummy(InGraphBuilder)));
				PassParameters->InR_1 = InGraphBuilder.CreateSRV(FRDGTextureSRVDesc(GSystemTextures.GetBlackDummy(InGraphBuilder)));
				PassParameters->InI_1 = InGraphBuilder.CreateSRV(FRDGTextureSRVDesc(GSystemTextures.GetBlackDummy(InGraphBuilder)));
				PassParameters->OutR_0 = InGraphBuilder.CreateUAV(FRDGTextureUAVDesc(WavesTempR_A, 0, PF_FloatRGBA));
				PassParameters->OutI_0 = InGraphBuilder.CreateUAV(FRDGTextureUAVDesc(WavesTempI_A, 0, PF_FloatRGBA));
				PassParameters->OutR_1 = InGraphBuilder.CreateUAV(FRDGTextureUAVDesc(WavesTempR_B, 0, PF_FloatRGBA));
				PassParameters->OutI_1 = InGraphBuilder.CreateUAV(FRDGTextureUAVDesc(WavesTempI_B, 0, PF_FloatRGBA));
				PassParameters->InInvDomainSize01 = InvDomainSize01;

				PassParameters->InTime = Params.Time * WaterFFT::CVarTimeScale.GetValueOnRenderThread();
				PassParameters->InGravity = Params.Gravity / 100.0f;
				PassParameters->InChop = Params.Chop;

				FWaterFFTComputeCS::FPermutationDomain PermutationDomain;
				PermutationDomain.Set<FWaterFFTComputeCS::FRowPass>(true);
				PermutationDomain.Set<FWaterFFTComputeCS::FSingleCascade>(!bHasRealCascadeB);
				PermutationDomain.Set<FWaterFFTComputeCS::FResolution>(Params.Resolution);
				TShaderMapRef<FWaterFFTComputeCS> ComputeShader(ShaderMap, PermutationDomain);

				FComputeShaderUtils::AddPass(InGraphBuilder, RDG_EVENT_NAME("WaterFFTComputeRow [pair %d]", PairIdx), ComputeShader, PassParameters, GroupCount);
			}

			// Column pass: vertical FFT, write final displacement output.
			// OutI_0/OutI_1 are declared in the parameter struct but never written by the column-pass shader (ROW_PASS=0). RDG requires all UAV parameters to be non-null and distinct, so
			// bind dedicated dummy textures.
			{
				FRDGTextureRef ColDummyI_A = InGraphBuilder.CreateTexture(Data.TextureDesc, TEXT("WaterFFTColDummyI_A"));
				FRDGTextureRef ColDummyI_B = InGraphBuilder.CreateTexture(Data.TextureDesc, TEXT("WaterFFTColDummyI_B"));

				FWaterFFTComputeCS::FParameters* PassParameters = InGraphBuilder.AllocParameters<FWaterFFTComputeCS::FParameters>();
				PassParameters->InH0_0 = InGraphBuilder.CreateSRV(FRDGTextureSRVDesc(GSystemTextures.GetBlackDummy(InGraphBuilder)));
				PassParameters->InH0_1 = InGraphBuilder.CreateSRV(FRDGTextureSRVDesc(GSystemTextures.GetBlackDummy(InGraphBuilder)));
				PassParameters->InR_0 = InGraphBuilder.CreateSRV(FRDGTextureSRVDesc(WavesTempR_A));
				PassParameters->InI_0 = InGraphBuilder.CreateSRV(FRDGTextureSRVDesc(WavesTempI_A));
				PassParameters->InR_1 = InGraphBuilder.CreateSRV(FRDGTextureSRVDesc(WavesTempR_B));
				PassParameters->InI_1 = InGraphBuilder.CreateSRV(FRDGTextureSRVDesc(WavesTempI_B));
				PassParameters->OutR_0 = InGraphBuilder.CreateUAV(FRDGTextureUAVDesc(WaveOutput_A, 0, PF_FloatRGBA));
				PassParameters->OutR_1 = InGraphBuilder.CreateUAV(FRDGTextureUAVDesc(WaveOutput_B, 0, PF_FloatRGBA));
				PassParameters->OutI_0 = InGraphBuilder.CreateUAV(FRDGTextureUAVDesc(ColDummyI_A, 0, PF_FloatRGBA));
				PassParameters->OutI_1 = InGraphBuilder.CreateUAV(FRDGTextureUAVDesc(ColDummyI_B, 0, PF_FloatRGBA));
				PassParameters->InInvDomainSize01 = InvDomainSize01;
				PassParameters->InTime = 0.0f; // unused in column pass
				PassParameters->InGravity = Params.Gravity / 100.0f;
				PassParameters->InChop = Params.Chop;

				FWaterFFTComputeCS::FPermutationDomain PermutationDomain;
				PermutationDomain.Set<FWaterFFTComputeCS::FRowPass>(false);
				PermutationDomain.Set<FWaterFFTComputeCS::FSingleCascade>(!bHasRealCascadeB);
				PermutationDomain.Set<FWaterFFTComputeCS::FResolution>(Params.Resolution);
				TShaderMapRef<FWaterFFTComputeCS> ComputeShader(ShaderMap, PermutationDomain);

				FComputeShaderUtils::AddPass(InGraphBuilder, RDG_EVENT_NAME("WaterFFTComputeCol [pair %d]", PairIdx), ComputeShader, PassParameters, GroupCount);
			}
		}

		if (!bBatchMips)
		{
			// Generate mips for the compositing step. Only real cascade outputs need mips.
			WATER_GPU_PROFILING_SCOPE(InGraphBuilder, TimingCollector, EWaterProfilingCategory::FFTMips, SpectrumLabel);
			FGenerateMips::Execute(InGraphBuilder, GMaxRHIShaderPlatform, WaveOutput_A, TStaticSamplerState<SF_Bilinear>::GetRHI());
			if (bHasRealCascadeB)
			{
				FGenerateMips::Execute(InGraphBuilder, GMaxRHIShaderPlatform, WaveOutput_B, TStaticSamplerState<SF_Bilinear>::GetRHI());
			}
		}
	}

	if (bBatchMips)
	{
		WATER_GPU_PROFILING_SCOPE(InGraphBuilder, TimingCollector, EWaterProfilingCategory::FFTMips, SpectrumLabel);
		WaterMipGeneration::Generate(InGraphBuilder, Data.WaveTextures);
	}

	Data.SlopeVarianceTexture = VarianceCache.GetOrCompute(InGraphBuilder, Params, Data.DomainSizes, CascadeMultiplier,
		Data.SlopeVarianceMinFootprintLog2, TimingCollector, SpectrumLabel);
}

// Find the first domain that covers a wavelength or footprint without iterating through arbitrarily many fine rungs.
static int32 GetDomainRung(float TargetCm, float BaseDomainCm, float Multiplier)
{
	if (Multiplier <= 1.0f || TargetCm <= BaseDomainCm)
	{
		return 0;
	}

	return FMath::CeilToInt(FMath::Log2(TargetCm / BaseDomainCm) / FMath::Log2(Multiplier));
}

FWaterFFTCache::FWaterFFTCache(FRDGBuilder& InGraphBuilder, FWaterFFTSlopeVarianceCache& InVarianceCache, TSharedPtr<FWaterProfilingCollector> InCollector)
	: GraphBuilder(InGraphBuilder)
	, VarianceCache(InVarianceCache)
	, TimingCollector(MoveTemp(InCollector))
	, BaseDomainCm(FMath::Max(WaterFFT::CVarSmallestCascadeDomainCm.GetValueOnRenderThread(), 1.0f))
	, CascadeMultiplier(WaterFFT::CVarCascadeMultiplier.GetValueOnRenderThread())
{
	VarianceCache.BeginFrame(GFrameCounterRenderThread);
}

const FWaterFFTData& FWaterFFTCache::GetOrCompute(const FWaterFFTParams& Params, float Time, float FinestTexelCm)
{
	// Only report unsupported settings when an input actually requests waves.
	if (Resolution == INDEX_NONE)
	{
		Resolution = WaterFFT::GetResolution();
	}

	FWaterFFTParams FrameParams = Params;
	FrameParams.Time = Time;
	FrameParams.Resolution = Resolution;

	// Skip a pair only when neither domain spans two texels of the finest consumer.
	const int32 FinestRung = GetDomainRung(2.0f * FinestTexelCm, BaseDomainCm, CascadeMultiplier);
	FrameParams.SmallestDomainCm = FinestRung == 0 ? BaseDomainCm : BaseDomainCm * FMath::Pow(CascadeMultiplier, float(FinestRung));

	for (const FEntry& Entry : Entries)
	{
		if (Entry.Params == FrameParams)
		{
			return *Entry.Data;
		}
	}

	// References returned to earlier consumers must survive growth of the entry array.
	FWaterFFTData* Data = GraphBuilder.AllocObject<FWaterFFTData>();
	Entries.Add(FEntry{FrameParams, Data});

	if (FrameParams.Resolution == 0 || Params.WindSpeed < WaterFFT::MinWindSpeed || Params.Gravity <= 0.0f)
	{
		return *Data;
	}

	// Cover twice the JONSWAP peak wavelength or Equalizer wind cutoff at the coarsest domain's short-wave cutoff.
	// Cap the number of cascades by dropping the finest rungs, preserving the phases of the remaining waves.
	const float Gravity = Params.Gravity * 0.01f;
	const float WavelengthCm = 100.0f * (Params.SpectrumType == EWaterFFTSpectrum::Equalizer ? WaterFFT::GetEqualizerMaxWavelength(Params.WindSpeed, Gravity) : WaterFFT::GetJONSWAPPeakWavelength(Params.WindSpeed, FMath::Max(Params.FetchLengthCm * 0.01f, 1000.0f), Gravity));
	const float TargetDomainCm = 2.0f * WavelengthCm * (0.45f * FrameParams.Resolution) / FMath::Max(CascadeMultiplier, 1.0f);
	const int32 LastRung = GetDomainRung(TargetDomainCm, BaseDomainCm, CascadeMultiplier);
	const int32 FirstRung = FMath::Max(0, LastRung + 1 - WaterFFTMaxCascades);

	for (int32 Rung = FirstRung; Rung <= LastRung; ++Rung)
	{
		Data->DomainSizes.Add(Rung == 0 ? BaseDomainCm : BaseDomainCm * FMath::Pow(CascadeMultiplier, float(Rung)));
	}

	FString SpectrumLabel;
#if HAS_GPU_STATS && RDG_EVENTS
	if (TimingCollector && GSupportsTimestampRenderQueries && WaterProfiling::IsEnabled())
	{
		const TCHAR* Model = Params.SpectrumType == EWaterFFTSpectrum::Equalizer ? TEXT("Equalizer") : TEXT("JONSWAP");
		SpectrumLabel = FString::Printf(TEXT("%d: %s Wind=%.1fkm/h %.0fcm (%d cascades)"), Entries.Num(), Model,
			Params.WindSpeed * 3.6f, FrameParams.SmallestDomainCm, Data->DomainSizes.Num());
	}
#endif

	WATER_GPU_PROFILING_SCOPE(GraphBuilder, TimingCollector, EWaterProfilingCategory::FFTSpectrum, SpectrumLabel);
	GenerateWaves(GraphBuilder, FrameParams, CascadeMultiplier, FirstRung, VarianceCache, *Data, TimingCollector, SpectrumLabel);

	return *Data;
}
