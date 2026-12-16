// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Empirical power multiplier shared by wave synthesis, slope variance and the CPU height estimate.
// Equivalent to 2e9 / 256^4. Power scales with the square of the 1/256^2 amplitude normalization.
#define WATER_FFT_SPECTRUM_POWER_SCALE 0.4656612873f

// Per-cascade integration samples of the normal's finite-difference footprint in FFT texels.
// The combined output keeps this half-octave spacing and extends its width to span every cascade.
#define WATER_FFT_VARIANCE_SAMPLES 33
#define WATER_FFT_VARIANCE_MIN_LOG2 -6.0f
#define WATER_FFT_VARIANCE_LOG2_STEP 0.5f
#define WATER_FFT_VARIANCE_RADIAL_SAMPLES 256
#define WATER_FFT_VARIANCE_GROUP_SIZE 128
