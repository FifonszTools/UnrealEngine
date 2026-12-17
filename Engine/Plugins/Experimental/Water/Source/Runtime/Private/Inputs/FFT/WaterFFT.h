// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "RenderGraphDefinitions.h"
#include "RenderTargetPool.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Inputs/FFTWaterWaves.h"
#include "Templates/SharedPointer.h"

class FRDGBuilder;
class FWaterProfilingCollector;

// Max cascades the composite shader consumes in a single dispatch (NUM_FFT_CASCADES: 1..4). Hard shader limit.
// More cascades than this are composited in multiple accumulating dispatches.
static constexpr int32 WaterFFTMaxCascadesPerCompositePass = 4;

// Maximum number of domains retained for one spectrum.
static constexpr int32 WaterFFTMaxCascades = 8;

// Number of wavelength bands for Equalizer spectrum (2^0 to 2^19 cm = 1 cm to 524,288 cm).
static constexpr int32 WaterFFTEqualizerBandCount = 20;

struct FWaterFFTData
{
	// Final wave displacements with full mip chains. Cascades skipped for this view bind a black dummy.
	TArray<FRDGTextureRef, TFixedAllocator<WaterFFTMaxCascades>> WaveTextures;

	// Combined unresolved slope variance for all cascades, including those whose displacement FFT is skipped.
	FRDGTextureRef SlopeVarianceTexture = nullptr;
	float SlopeVarianceMinFootprintLog2 = 0.0f; // First lookup sample's log2 footprint in cm.

	// World-space domain size (cm) per cascade, same indexing as WaveTextures.
	TArray<float, TFixedAllocator<WaterFFTMaxCascades>> DomainSizes;

	// Desc for intermediate (temp) buffers - no mips, UAV only. Distinct from the Waves desc.
	FRDGTextureDesc TextureDesc;

	int32 NumMips = 1;
};

struct FWaterFFTParams
{
	// Wind speed (m/s) at 10 m height. Sets the spectrum peak wavelength and drives cascade domain sizing.
	float WindSpeed = 30.0f;

	// Gravity (cm/s^2). Divided by 100 to m/s^2 before being fed to the spectrum/dispersion shaders.
	float Gravity = 980.0f;

	// Horizontal displacement scale (dimensionless). 0 = no chop; higher values sharpen crests, above ~1 can self-intersect.
	float Chop = 1.5f;

	// At 0, waves spread broadly with equal energy upwind and downwind. At 1, waves travel mostly downwind with a narrower spread.
	float WindAlignment = 1.0f;

	// Water simulation time in seconds.
	float Time = 0.0f;

	EWaterFFTSpectrum SpectrumType = EWaterFFTSpectrum::JONSWAP;

	// Fetch length (cm) for fetch-limited spectra (JONSWAP). Distance over which wind acts on water surface.
	// Typical values: 10,000 cm (100m) to 100,000,000 cm (1000km). Only used by JONSWAP spectrum.
	float FetchLengthCm = 10000000.0f; // 100 km default

	// Propagation distance (cm) from storm center. Distance waves have traveled from generation area.
	// Typical values: 0 to 500,000,000 cm (5000 km). Only used by JONSWAP spectrum.
	float PropagationDistanceCm = 0.0f;

	// Swell steepness (dimensionless, Hs/Lp). Controls distance-dependent dissipation rate.
	// Typical values: 0.01-0.05. Only used by JONSWAP spectrum.
	float SwellSteepness = 0.02f;

	// Equalizer wavelength bands. Slider values [0,1] map to [-60dB, +40dB]. Only applies to the Equalizer spectrum.
	float EqualizerWavelengthBands[WaterFFTEqualizerBandCount] = {};

	// Captured once per FFT cache. Also distinguishes slope variance lookups at different texel sizes.
	int32 Resolution = 0;

	// Minimum domain size (cm) needed for this view's displacement FFTs, snapped to the cascade ladder. Finer cascades retain slope statistics.
	float SmallestDomainCm = 128.0f;

	// Wavelength cutoff (cm): waves shorter than this are suppressed (Tessendorf exp(-k^2 l^2) with l = cutoff/2pi; ~e^-1 energy at the cutoff, Gaussian rolloff below). 0 = off.
	float SmallWaveCutoffCm = 0.0f;

	/** Estimate full-spectrum vertical displacement in cm without waiting for GPU data. */
	float EstimateMaxWaveHeight() const;

	bool operator==(const FWaterFFTParams&) const = default;
};

/** Scene-owned statistical lookups; time and chop do not affect height-slope variance. Render-thread only. */
class FWaterFFTSlopeVarianceCache
{
public:
	void BeginFrame(uint64 InFrameNumber);

	/** Reuse the lookup while the spectrum, resolution and resolved cascade pairs match. */
	FRDGTextureRef GetOrCompute(FRDGBuilder& GraphBuilder, const FWaterFFTParams& Params, TConstArrayView<float> DomainSizes, float CascadeMultiplier, float& OutMinFootprintLog2,
		const TSharedPtr<FWaterProfilingCollector>& TimingCollector, const FString& SpectrumLabel);

private:
	struct FEntry
	{
		FWaterFFTParams Params;
		float BaseDomainCm = 0.0f;
		float CascadeMultiplier = 0.0f;
		int32 NumCascades = 0;
		float MinFootprintLog2 = 0.0f;
		uint64 LastUsedFrame = 0;
		TRefCountPtr<IPooledRenderTarget> Texture;
	};
	TArray<FEntry, TInlineAllocator<8>> Entries;
	uint64 FrameNumber = 0;
};

/** Shares wave textures across displacement, normals and foam for one water generation pass. */
class FWaterFFTCache
{
public:
	FWaterFFTCache(FRDGBuilder& InGraphBuilder, FWaterFFTSlopeVarianceCache& InVarianceCache, TSharedPtr<FWaterProfilingCollector> InCollector = nullptr);

	/** Reuse matching spectra when the requested texel sizes resolve the same cascades. */
	const FWaterFFTData& GetOrCompute(const FWaterFFTParams& Params, float Time, float FinestTexelCm);

private:
	struct FEntry
	{
		FWaterFFTParams Params;
		const FWaterFFTData* Data;
	};

	FRDGBuilder& GraphBuilder;
	FWaterFFTSlopeVarianceCache& VarianceCache;
	TSharedPtr<FWaterProfilingCollector> TimingCollector;
	TArray<FEntry, TInlineAllocator<4>> Entries;
	const float BaseDomainCm;
	const float CascadeMultiplier;
	int32 Resolution = INDEX_NONE;
};
