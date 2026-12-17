// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GerstnerWaterWaves.h"
#include "GerstnerWaveEvaluation.h"
#include "GerstnerWaterWaveSubsystem.h"
#include "GlobalShader.h"
#include "ShaderCompilerCore.h"
#include "ShaderPermutation.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"

#include "WaterViewDataDefinitions.h"
#include "DynamicData/WaterInputWavesProxy.h"
#include "DynamicData/WaterRenderData.h"
#include "DynamicData/WaterStageDisplacement.h"
#include "Engine/Engine.h"
#include "Inputs/WaterInputBounds.h"
#include "Inputs/WaterWaveInputContext.h"
#include "Math/RandomStream.h"
#include "Misc/LargeWorldRenderPosition.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(GerstnerWaterWaves)

// ----------------------------------------------------------------------------------

void FGerstnerWave::Recompute()
{
	const float Gravity = 980.0f; // TODO connect to UI
	const float Dispersion = 2.0f * PI / WaveLength;
	WaveVector = FVector2D(Direction.X, Direction.Y) * Dispersion;
	WaveSpeed = FMath::Sqrt(Dispersion * Gravity);
	WKA = Amplitude * Dispersion;
	Q = Amplitude * (Steepness / WKA);
}

// ----------------------------------------------------------------------------------

/** Compute shader that writes this input into the displacements data. */
class FWaterInputGerstnerCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FWaterInputGerstnerCS);
	SHADER_USE_PARAMETER_STRUCT(FWaterInputGerstnerCS, FGlobalShader);

	class FRadial : SHADER_PERMUTATION_BOOL("GERSTNER_RADIAL");
	class FPackedDisplacement : SHADER_PERMUTATION_BOOL("WATER_PACKED_DISPLACEMENT");
	class FFoam : SHADER_PERMUTATION_BOOL("WATER_INPUT_FOAM");
	using FPermutationDomain = TShaderPermutationDomain<FFoam, FRadial, FPackedDisplacement>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_INCLUDE(FWaterWaveInfoParameters, WaterInfo)
		SHADER_PARAMETER_STRUCT_INCLUDE(FWaterWaveFoamParameters, Foam)
		RDG_BUFFER_ACCESS(GenerateArgsBuffer, ERHIAccess::IndirectArgs)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint32>, InPageIndicesPerInput)
		SHADER_PARAMETER(uint32, InPageListIndex)
		SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FWaterInputUniformParameters, WaterInput)
		SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FWaterInputBoundsParameters, WaterInputBounds)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint4>, InHashTablePayload)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint32>, InSlotToAtlasPage)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer, InWaves)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<float>, InWaveAnglesAtGridCenter)
		SHADER_PARAMETER(uint32, InNumWaves)
		SHADER_PARAMETER(FVector4f, InTargetPositionAndDirection)
		SHADER_PARAMETER(float, InTime)
		SHADER_PARAMETER(float, InPageExtentLOD0)
		SHADER_PARAMETER(float, InGravity)
		SHADER_PARAMETER(float, InDepthExponentScale)
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D, OutDisplacements)
		SHADER_PARAMETER(uint32, InPageListStride)
		SHADER_PARAMETER(uint32, InPageResTotal)
		SHADER_PARAMETER(float, InPageLadderClipmapRes)
		SHADER_PARAMETER_ARRAY(FVector4f, InRadialGridCenterOffsets, [WATER_MAX_ANCHOR_LODS])
	END_SHADER_PARAMETER_STRUCT()

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		// Shape and packed normals displacement both use typed UAV loads for compute blending.
		// R16G16B16A16_FLOAT typed UAV loads are an optional D3D11 feature (supported on all D3D12-capable hardware).
		OutEnvironment.CompilerFlags.Add(CFLAG_AllowTypedUAVLoads);
	}
};
IMPLEMENT_GLOBAL_SHADER(FWaterInputGerstnerCS, "/Plugin/Water/Private/Inputs/WaterInputGerstner.usf", "MainCS", SF_Compute);

class FWaterInputGerstnerProxy : public FWaterInputWavesProxy
{
public:
	struct FGerstnerWaveData
	{
		FVector2f Direction;
		float WaveLength;
		float Amplitude;
		float Steepness;

		float Padding[3] = {};

		FGerstnerWaveData(const FGerstnerWave& Wave)
			: Direction(FVector2D(Wave.Direction)), WaveLength(Wave.WaveLength), Amplitude(Wave.Amplitude), Steepness(Wave.Steepness)
		{
		}
	};
	static_assert(sizeof(FGerstnerWaveData) == 2 * sizeof(FVector4f));

	FWaterInputGerstnerProxy(const TArray<FGerstnerWave>& InWaves, float InGravity)
		: FWaterInputWavesProxy(), Gravity(InGravity)
	{
		Waves.Reserve(InWaves.Num());

		for (int32 WaveIndex = 0; WaveIndex < InWaves.Num(); WaveIndex++)
		{
			Waves.Emplace(InWaves[WaveIndex]);
		}
	}

	virtual const TCHAR* GetInputTypeName() const override { return TEXT("Gerstner"); }

	// Split on: reorient-composes its full-band normal into the normals pages. Split off: writes its full
	// displacement so the ground-truth path sees it too.
	virtual bool AffectsNormalsPages() const override { return true; }

	virtual void Generate_RenderThread(FRDGBuilder& InGraphBuilder, const FWaterInputDispatchData& Dispatch) const override
	{
		const FWaterWaveInputContext WaveContext(Dispatch);
		const FWaterGlobalStaticInfo& GlobalInfo = *WaveContext.Global;

		if (!ensureMsgf(DirectionMode == EWaterWaveDirectionMode::Directional || DirectionMode == EWaterWaveDirectionMode::Radial,
			TEXT("Gerstner atlas inputs support only directional and radial wave directions.")))
		{
			return;
		}

		FGlobalShaderMap* ShaderMap = GetGlobalShaderMap(GMaxRHIShaderPlatform);

		FRDGBufferRef WaveDataBuffer = InGraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(FGerstnerWaveData), Waves.Num()), TEXT("FWaterInputGerstnerProxy::Waves"));
		InGraphBuilder.QueueBufferUpload(WaveDataBuffer, MakeArrayView(Waves));

		const bool bRadial = DirectionMode == EWaterWaveDirectionMode::Radial;
		const WaterAtlasLayout::FWaterLadderGridAnchors& GridAnchors = WaveContext.Atlas->LadderGridAnchors;
		constexpr int32 NumAnchorLODs = WATER_MAX_ANCHOR_LODS;
		FWaterInputGerstnerCS::FParameters* Parameters = InGraphBuilder.AllocParameters<FWaterInputGerstnerCS::FParameters>();
		TArray<float> WaveAngles;
		WaveAngles.SetNumUninitialized(NumAnchorLODs * Waves.Num());

		// Split phase at the camera-independent grid center, retaining double precision at large world coordinates.
		if (bRadial)
		{
			// Radial waves travel toward the center by default, matching FFT waves.
			const float DirectionSign = bFlipDirection ? 1.0f : -1.0f;
			Parameters->InTargetPositionAndDirection = FVector4f(Center.X, Center.Y, Center.Z, DirectionSign);

			for (int32 LodIndex = 0; LodIndex < NumAnchorLODs; ++LodIndex)
			{
				const FVector2d CenterToGrid = GridAnchors.GridCenterWorld[LodIndex] - FVector2d(Center.X, Center.Y);
				const double GridRadius = CenterToGrid.Length();
				Parameters->InRadialGridCenterOffsets[LodIndex] = FVector4f((float)CenterToGrid.X, (float)CenterToGrid.Y, (float)GridRadius, 0.0f);

				for (int32 WaveIndex = 0; WaveIndex < Waves.Num(); ++WaveIndex)
				{
					const float Dispersion = 2.0f * PI / Waves[WaveIndex].WaveLength;
					WaveAngles[LodIndex * Waves.Num() + WaveIndex] = (float)FMath::Fmod(DirectionSign * GridRadius * (double)Dispersion, 2.0 * UE_DOUBLE_PI);
				}
			}
		}
		else
		{
			Parameters->InTargetPositionAndDirection = FVector4f(Direction.X, Direction.Y, 0.0f, bFlipDirection ? -1.0f : 1.0f);

			const FVector2f WindDir = Direction.GetSafeNormal();

			for (int32 LodIndex = 0; LodIndex < NumAnchorLODs; ++LodIndex)
			{
				const FVector2d& GridCenterWorld = GridAnchors.GridCenterWorld[LodIndex];
				for (int32 WaveIndex = 0; WaveIndex < Waves.Num(); ++WaveIndex)
				{
					const FGerstnerWaveData& WaveData = Waves[WaveIndex];
					const float Dispersion = 2.0f * PI / WaveData.WaveLength;
					const FVector2f WorldWaveDir = WaveData.Direction.X * WindDir + WaveData.Direction.Y * FVector2f(-WindDir.Y, WindDir.X);
					const FVector2f WaveVector = WorldWaveDir * Dispersion;
					WaveAngles[LodIndex * Waves.Num() + WaveIndex] = (float)FMath::Fmod(GridCenterWorld.X * (double)WaveVector.X + GridCenterWorld.Y * (double)WaveVector.Y, 2.0 * PI);
				}
			}
		}

		FRDGBufferRef WaveAnglesBuffer = InGraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(sizeof(float), WaveAngles.Num()), TEXT("FWaterInputGerstnerProxy::WaveAngles"));
		InGraphBuilder.QueueBufferUpload(WaveAnglesBuffer, MakeArrayView(WaveAngles));

		WaveContext.SetParameters(InGraphBuilder, *this, FoamGenerationStrength, *Parameters);

		Parameters->InWaves = InGraphBuilder.CreateSRV(WaveDataBuffer);
		Parameters->InWaveAnglesAtGridCenter = InGraphBuilder.CreateSRV(FRDGBufferSRVDesc(WaveAnglesBuffer, PF_R32_FLOAT));
		Parameters->InNumWaves = Waves.Num();

		Parameters->InTime = GlobalInfo.Time;
		Parameters->InGravity = Gravity;
		// Match GetWaveAttenuationFactor. A zero mask depth gives full strength at any positive water depth.
		Parameters->InDepthExponentScale = -2.0f / FMath::Max(TargetWaveMaskDepth, UE_SMALL_NUMBER);

		const bool bFoam = WaveContext.Foam != nullptr;
		FWaterInputGerstnerCS::FPermutationDomain PermutationDomain;
		PermutationDomain.Set<FWaterInputGerstnerCS::FFoam>(bFoam);
		PermutationDomain.Set<FWaterInputGerstnerCS::FPackedDisplacement>(WaveContext.Displacement && WaveContext.Displacement->IsNormalsPhase());
		PermutationDomain.Set<FWaterInputGerstnerCS::FRadial>(bRadial);
		TShaderMapRef<FWaterInputGerstnerCS> ComputeShader(ShaderMap, PermutationDomain);

		// Foam dispatches a single tile list. Displacement dispatches one of the atlas page lists.
		FRDGBufferRef GenerateArgs = bFoam ? Parameters->Foam.Tiles.GenerateArgs.GetBuffer() : Parameters->GenerateArgsBuffer.GetBuffer();
		const uint32 PageListIndex = bFoam ? 0u : Parameters->InPageListIndex;
		FComputeShaderUtils::AddPass(
			InGraphBuilder,
			RDG_EVENT_NAME("WaterInputGerstner (PageList %u)", PageListIndex),
			ComputeShader,
			Parameters,
			GenerateArgs,
			PageListIndex * 4 * 4
		);
	}

private:
	TArray<FGerstnerWaveData> Waves;
	float Gravity;
};

UGerstnerWaterWaves::UGerstnerWaterWaves()
{
	// Default generator
	GerstnerWaveGenerator = CreateDefaultSubobject<UGerstnerWaterWaveGeneratorSimple>(TEXT("WaterWaves"), /* bTransient = */false);

	if (!IsTemplate())
	{
		RecomputeWaves(/* bAllowBPScript = */false); // for the default one, we don't want / cannot call a BP event 
	}
}

FWaterInputWavesProxy* UGerstnerWaterWaves::CreateRenderProxy() const
{
	if (Weight <= UE_KINDA_SMALL_NUMBER || GerstnerWaves.IsEmpty())
	{
		return nullptr;
	}

	FWaterInputGerstnerProxy* Proxy = new FWaterInputGerstnerProxy(GerstnerWaves, Gravity);
	Proxy->SetWeight(Weight);

	return Proxy;
}

void UGerstnerWaterWaves::PostDuplicate(EDuplicateMode::Type DuplicateMode)
{
	Super::PostDuplicate(DuplicateMode);

	if (UGerstnerWaterWaveSubsystem* GerstnerWaterWaveSubsystem = GEngine ? GEngine->GetEngineSubsystem<UGerstnerWaterWaveSubsystem>() : nullptr)
	{
		GerstnerWaterWaveSubsystem->RebuildGPUData();
	}
}

#if WITH_EDITOR
void UGerstnerWaterWaves::PostEditUndo()
{
	Super::PostEditUndo();

	RecomputeWaves(/* bAllowBPScript = */true);
}

void UGerstnerWaterWaves::PostEditChangeProperty(struct FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	RecomputeWaves(/* bAllowBPScript = */true);
}
#endif // WITH_EDITOR

float UGerstnerWaterWaves::GetWaveHeightAtPosition(const FVector& InPosition, float InWaterDepth, float InTime, FVector& OutNormal) const
{
	// Use the offset of the normalized tile as world position to match the shader behavior (see GerstnerWaveFunctions.ush).
	FVector WorldPosition(FLargeWorldRenderPosition(InPosition).GetOffset());
	return GerstnerWaveEvaluation::GetWaveHeightAtPosition(GetGerstnerWaves(), WorldPosition, InTime, OutNormal, /*bBlendLWCTiles=*/true);
}

float UGerstnerWaterWaves::GetSimpleWaveHeightAtPosition(const FVector& InPosition, float InWaterDepth, float InTime) const
{
	// Use the offset of the normalized tile as world position to match the shader behavior (see GerstnerWaveFunctions.ush).
	FVector WorldPosition(FLargeWorldRenderPosition(InPosition).GetOffset());
	return GerstnerWaveEvaluation::GetSimpleWaveHeightAtPosition(GetGerstnerWaves(), WorldPosition, InTime, /*bBlendLWCTiles=*/true);
}

float UGerstnerWaterWaves::GetWaveAttenuationFactor(const FVector& InPosition, float InWaterDepth, float InTargetWaveMaskDepth) const
{
	return GerstnerWaveEvaluation::GetWaveAttenuationFactor(InWaterDepth, InTargetWaveMaskDepth);
}

void UGerstnerWaterWaves::RecomputeWaves(bool bAllowBPScript)
{
	GerstnerWaves.Empty();
	MaxWaveHeight = 0.0f;

	// Generate new waves if there is a generator. Make sure that the wave list has been cleared before generating new ones.
	if (GerstnerWaveGenerator)
	{
		if (bAllowBPScript)
		{
			GerstnerWaveGenerator->GenerateGerstnerWaves(GerstnerWaves);
		}
		else
		{
			GerstnerWaveGenerator->GenerateGerstnerWaves_Implementation(GerstnerWaves);
		}

		// Validate before deriving dispersion, so legacy consumers and atlas inputs share the same usable waves.
		GerstnerWaves.RemoveAll([](const FGerstnerWave& Wave) { return !FMath::IsFinite(Wave.WaveLength) || Wave.WaveLength <= 0.0f; });

		// Automatically recompute the waves internals after waves have been regenerated :
		for (FGerstnerWave& Params : GerstnerWaves)
		{
			Params.Recompute();
			MaxWaveHeight += Params.Amplitude;
		}
	}

	if (UGerstnerWaterWaveSubsystem* GerstnerWaterWaveSubsystem = GEngine ? GEngine->GetEngineSubsystem<UGerstnerWaterWaveSubsystem>() : nullptr)
	{
		GerstnerWaterWaveSubsystem->RebuildGPUData();
	}
}

// ----------------------------------------------------------------------------------

void UGerstnerWaterWaveGeneratorSimple::GenerateGerstnerWaves_Implementation(TArray<FGerstnerWave>& OutWaves) const
{
	ensure(OutWaves.Num() == 0);
	if (!FMath::IsFinite(MinWavelength) || !FMath::IsFinite(MaxWavelength))
	{
		return;
	}

	FRandomStream LocalSeed(Seed);
	//int32 Quality = GetQualityWaveCount(); // Replaced by NumWaves

	for (int i = 0; i < NumWaves; ++i)
	{
		float Alpha = FMath::Clamp(1.f - ((float)i / (float)NumWaves) + LocalSeed.FRandRange(Randomness * (-1.0f / (float)NumWaves), Randomness * (1.0f / (float)NumWaves)), 0.0f, 1.0f);

		FGerstnerWave Params;

		Params.Direction = FVector(EForceInit::ForceInitToZero);
		FMath::SinCos(&Params.Direction.Y, &Params.Direction.X, FMath::DegreesToRadians((FVector::FReal)WindAngleDeg));
		if (i > 0)
		{
			Params.Direction = Params.Direction.RotateAngleAxis(LocalSeed.FRandRange(-DirectionAngularSpreadDeg, DirectionAngularSpreadDeg), FVector::UpVector);
		}

		Params.WaveLength = FMath::Lerp(MinWavelength, MaxWavelength, FMath::Pow(Alpha, WavelengthFalloff));
		Params.Amplitude = FMath::Max(FMath::Lerp(MinAmplitude, MaxAmplitude, FMath::Pow(Alpha, AmplitudeFalloff)), 0.0001f);
		Params.Steepness = FMath::Lerp(LargeWaveSteepness, SmallWaveSteepness, FMath::Pow((float)i / NumWaves, SteepnessFalloff));

		// Keep all finite positive wavelengths; do not clamp invalid settings into a different wave spectrum.
		if (FMath::IsFinite(Params.WaveLength) && Params.WaveLength > 0.0f)
		{
			OutWaves.Add(Params);
		}
	}
}

// ----------------------------------------------------------------------------------

void UGerstnerWaterWaveGeneratorSpectrum::GenerateGerstnerWaves_Implementation(TArray<FGerstnerWave>& OutWaves) const
{
	// [todo] kevin.ortegren: implement	
}

