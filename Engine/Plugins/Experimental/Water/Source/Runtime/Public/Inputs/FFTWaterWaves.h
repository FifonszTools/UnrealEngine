// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "WaterWaves.h"
#include "Templates/PimplPtr.h"

#include "FFTWaterWaves.generated.h"

struct FWaterFFTParams;

UENUM(BlueprintType)
enum class EWaterFFTSpectrum : uint8
{
	JONSWAP,
	Equalizer,
};

/** Equalizer spectrum: manual wavelength band control (20 bands from 1cm to 524288cm). Each slider: 0.0-1.0 maps to -60dB to +40dB. Disabled bands are treated as 0.0 = -60dB (off). */
USTRUCT()
struct FFFTWaterEqualizerSpectrum
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (InlineEditConditionToggle))
	bool bWavelength1Enabled = true;
	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "bWavelength1Enabled", DisplayName = "Wavelength 1.00 cm"))
	float Wavelength1 = 0.6f;

	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (InlineEditConditionToggle))
	bool bWavelength2Enabled = true;
	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "bWavelength2Enabled", DisplayName = "Wavelength 2.00 cm"))
	float Wavelength2 = 0.6f;

	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (InlineEditConditionToggle))
	bool bWavelength4Enabled = true;
	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "bWavelength4Enabled", DisplayName = "Wavelength 4.00 cm"))
	float Wavelength4 = 0.6f;

	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (InlineEditConditionToggle))
	bool bWavelength8Enabled = true;
	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "bWavelength8Enabled", DisplayName = "Wavelength 8.00 cm"))
	float Wavelength8 = 0.6f;

	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (InlineEditConditionToggle))
	bool bWavelength16Enabled = true;
	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "bWavelength16Enabled", DisplayName = "Wavelength 16.00 cm"))
	float Wavelength16 = 0.6f;

	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (InlineEditConditionToggle))
	bool bWavelength32Enabled = true;
	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "bWavelength32Enabled", DisplayName = "Wavelength 32.00 cm"))
	float Wavelength32 = 0.6f;

	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (InlineEditConditionToggle))
	bool bWavelength64Enabled = true;
	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "bWavelength64Enabled", DisplayName = "Wavelength 64.00 cm"))
	float Wavelength64 = 0.6f;

	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (InlineEditConditionToggle))
	bool bWavelength128Enabled = true;
	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "bWavelength128Enabled", DisplayName = "Wavelength 1.28 m"))
	float Wavelength128 = 0.6f;

	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (InlineEditConditionToggle))
	bool bWavelength256Enabled = true;
	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "bWavelength256Enabled", DisplayName = "Wavelength 2.56 m"))
	float Wavelength256 = 0.6f;

	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (InlineEditConditionToggle))
	bool bWavelength512Enabled = true;
	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "bWavelength512Enabled", DisplayName = "Wavelength 5.12 m"))
	float Wavelength512 = 0.6f;

	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (InlineEditConditionToggle))
	bool bWavelength1024Enabled = true;
	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "bWavelength1024Enabled", DisplayName = "Wavelength 10.24 m"))
	float Wavelength1024 = 0.6f;

	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (InlineEditConditionToggle))
	bool bWavelength2048Enabled = true;
	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "bWavelength2048Enabled", DisplayName = "Wavelength 20.48 m"))
	float Wavelength2048 = 0.6f;

	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (InlineEditConditionToggle))
	bool bWavelength4096Enabled = true;
	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "bWavelength4096Enabled", DisplayName = "Wavelength 40.96 m"))
	float Wavelength4096 = 0.6f;

	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (InlineEditConditionToggle))
	bool bWavelength8192Enabled = true;
	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "bWavelength8192Enabled", DisplayName = "Wavelength 81.92 m"))
	float Wavelength8192 = 0.6f;

	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (InlineEditConditionToggle))
	bool bWavelength16384Enabled = true;
	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "bWavelength16384Enabled", DisplayName = "Wavelength 163.84 m"))
	float Wavelength16384 = 0.6f;

	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (InlineEditConditionToggle))
	bool bWavelength32768Enabled = true;
	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "bWavelength32768Enabled", DisplayName = "Wavelength 327.68 m"))
	float Wavelength32768 = 0.6f;

	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (InlineEditConditionToggle))
	bool bWavelength65536Enabled = true;
	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "bWavelength65536Enabled", DisplayName = "Wavelength 655.36 m"))
	float Wavelength65536 = 0.6f;

	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (InlineEditConditionToggle))
	bool bWavelength131072Enabled = true;
	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "bWavelength131072Enabled", DisplayName = "Wavelength 1.31 km"))
	float Wavelength131072 = 0.6f;

	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (InlineEditConditionToggle))
	bool bWavelength262144Enabled = true;
	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "bWavelength262144Enabled", DisplayName = "Wavelength 2.62 km"))
	float Wavelength262144 = 0.6f;

	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (InlineEditConditionToggle))
	bool bWavelength524288Enabled = true;
	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "bWavelength524288Enabled", DisplayName = "Wavelength 5.24 km"))
	float Wavelength524288 = 0.6f;
};

/** Waves produced via an inverse FFT of an input spectrum. */
UCLASS(EditInlineNew, BlueprintType, MinimalAPI)
class UFFTWaterWaves : public UWaterWaves
{
	GENERATED_BODY()

public:
	virtual FWaterInputWavesProxy* CreateRenderProxy() const override;

	/** Statistical estimate of the largest crest or trough in cm, before input weighting. */
	virtual float GetMaxWaveHeight() const override;

	// The spectrum is evaluated on the GPU. Synchronous CPU queries return the undisturbed surface.
	virtual float GetWaveHeightAtPosition(const FVector& InPosition, float InWaterDepth, float InTime, FVector& OutNormal) const override { OutNormal = FVector::UpVector; return 0.0f; }
	virtual float GetSimpleWaveHeightAtPosition(const FVector& InPosition, float InWaterDepth, float InTime) const override { return 0.0f; }
	virtual float GetWaveAttenuationFactor(const FVector& InPosition, float InWaterDepth, float InTargetWaveMaskDepth) const override;

	/** Sets wind speed and refreshes editor/PIE wave proxies. */
	UFUNCTION(BlueprintSetter, Category = "Spectrum")
	WATER_API void SetWindSpeed(float InWindSpeed);

	/** Sets fetch distance and refreshes editor/PIE wave proxies. */
	UFUNCTION(BlueprintCallable, Category = "Spectrum")
	WATER_API void SetFetch(float InFetch);

	/** Sets swell propagation distance and refreshes editor/PIE wave proxies. */
	UFUNCTION(BlueprintCallable, Category = "Spectrum")
	WATER_API void SetPropagationDistance(float InPropagationDistance);

	/** Sets swell steepness and refreshes editor/PIE wave proxies. */
	UFUNCTION(BlueprintCallable, Category = "Spectrum")
	WATER_API void SetSwellSteepness(float InSwellSteepness);

	/** Sets choppiness and refreshes editor/PIE wave proxies. */
	UFUNCTION(BlueprintSetter, Category = "Spectrum")
	WATER_API void SetChop(float InChop);

	/** Sets directional spreading and refreshes editor/PIE wave proxies. */
	UFUNCTION(BlueprintCallable, Category = "Spectrum")
	WATER_API void SetWindAlignment(float InWindAlignment);

	/** Sets the small-wave cutoff and refreshes editor/PIE wave proxies. */
	UFUNCTION(BlueprintCallable, Category = "Spectrum")
	WATER_API void SetSmallWaveCutoff(float InSmallWaveCutoff);

public:
	/** Wave energy spectrum model. */
	UPROPERTY(EditAnywhere, Category = "Spectrum")
	EWaterFFTSpectrum SpectrumType = EWaterFFTSpectrum::JONSWAP;

	/** Wind speed at 10m height. Higher values shift the spectrum peak to longer wavelengths, producing larger, longer-period waves. Typical range: 18-54 km/h for normal seas, 72-108 km/h for storm conditions. */
	UPROPERTY(EditAnywhere, Interp, BlueprintSetter = SetWindSpeed, Category = "Spectrum", meta = (ClampMin = "0.0", UIMin = "0.001", UIMax = "360.0", SliderExponent = "10.0", ForceUnits = "km/h"))
	float WindSpeed = 10.0f;

	/** Fetch distance for fetch-limited spectra (JONSWAP). Distance over which wind acts on water surface. Typical range: 10-1000 km. Shorter fetch = choppier waves, longer fetch = mature swell. Only used when SpectrumType=JONSWAP. */
	UPROPERTY(EditAnywhere, Interp, Category = "Spectrum", meta = (ClampMin = "1.0", UIMin = "10.0", UIMax = "1000.0", ForceUnits = "km", EditCondition = "SpectrumType == EWaterFFTSpectrum::JONSWAP", EditConditionHides))
	float Fetch = 100.0f;

	/** Propagation distance from storm center (km). Distance waves have traveled from generation area. Longer distances result in swell evolution: preferential dissipation of short wavelengths, spectral narrowing, and peak shift to longer periods. Typical range: 0-5000 km. Only used when SpectrumType=JONSWAP. */
	UPROPERTY(EditAnywhere, Interp, Category = "Spectrum", meta = (ClampMin = "0.0", UIMin = "0.0", UIMax = "5000.0", SliderExponent = "3.0", ForceUnits = "km", EditCondition = "SpectrumType == EWaterFFTSpectrum::JONSWAP", EditConditionHides))
	float PropagationDistance = 0.0f;

	/** Swell steepness (dimensionless ratio of significant wave height to peak wavelength, Hs/Lp). Controls distance-dependent dissipation rate: steeper swells dissipate faster (e-folding scale ~2800 km), persistent swells travel farther (>20,000 km). Typical range: 0.01-0.05. Only used when SpectrumType=JONSWAP. */
	UPROPERTY(EditAnywhere, Interp, Category = "Spectrum", meta = (ClampMin = "0.0", ClampMax = "0.1", UIMin = "0.01", UIMax = "0.05", EditCondition = "SpectrumType == EWaterFFTSpectrum::JONSWAP", EditConditionHides))
	float SwellSteepness = 0.02f;

	/** Per-band wavelength control. Only used when SpectrumType=Equalizer. */
	UPROPERTY(EditAnywhere, Category = "Spectrum", meta = (EditCondition = "SpectrumType == EWaterFFTSpectrum::Equalizer", EditConditionHides))
	FFFTWaterEqualizerSpectrum Equalizer;

	/** Horizontal displacement (choppiness). 0 = smooth sinusoidal swell; higher values sharpen wave crests and flatten troughs. Above ~1 can self-intersect. */
	UPROPERTY(EditAnywhere, Interp, BlueprintSetter = SetChop, Category = "Spectrum", meta = (UIMin = "0.0", UIMax = "2.0"))
	float Chop = 1.5f;

	/** At 0, waves spread broadly with equal energy upwind and downwind. At 1, waves travel mostly downwind with a narrower spread. */
	UPROPERTY(EditAnywhere, Interp, Category = "Spectrum", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float WindAlignment = 1.0f;

	/** Wavelength cutoff (cm): waves shorter than this are suppressed with a Gaussian rolloff (~e^-1 energy at the cutoff). 0 = off. */
	UPROPERTY(EditAnywhere, Interp, Category = "Spectrum", meta = (ClampMin = "0.0", UIMax = "500.0"))
	float SmallWaveCutoff = 16.0f;

private:
	FWaterFFTParams MakeFFTParams() const;

	/** Game-thread queries share the most recent estimate. The render thread gets the published scene bounds. */
	struct FMaxWaveHeightCache;
	mutable TPimplPtr<FMaxWaveHeightCache> MaxWaveHeightCache;
};
