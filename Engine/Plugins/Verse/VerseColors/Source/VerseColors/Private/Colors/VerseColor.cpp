// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Colors/VerseColor.h"

#include "Math/FloatStateSaveRestore.h"
#include "Math/PreciseFP.h"
#include "Math/UnrealMathSSE.h"
#include "VerseColors.Colors.gen.ipp"

namespace verse
{
namespace Colors
{
using UE::FFloatStateSaveRestoreGuard;

/**
 * Applies a power law function with a linear segment near the origin.
 * Implements equation as described in: https://docs.acescentral.com/specifications/clf/#exponent
 *
 * @param Color 		Input color to apply exponential function to.
 * @param Exponent 	Exponent factor.
 * @param Offset 		Offset factor.
 *
 * @return 			The new color.
 */
VectorRegister4Double SIMDMonCurveFwd(const VectorRegister4Double& Color, const double Exponent, const double Offset)
{
	ensureMsgf(Offset < 0.9 && Offset > 0.0, TEXT("The offset must be between [0, 0.9]. Inputs specified were: exponent: %lf and offset: %lf"), Exponent, Offset);
	ensureMsgf(Exponent > 1.0 && Exponent < 10.0, TEXT("The gamma must be between [1, 10]. Inputs specified were: exponent: %lf and offset: %lf"), Exponent, Offset);
	const FFloatStateSaveRestoreGuard FPState;
	const double Threshold = Offset / (Exponent - 1.0);
	/*
	 * This SSE math implements:
	 * const double Threshold = Offset / (Exponent - 1.0);
	 * if (Value >= Threshold)
	 * {
	 * 	return FGenericPlatformMath::Pow((Value + Offset) / (1.0 + Offset), Exponent);
	 * }
	 * else
	 * {
	 * 	const double SFactor = ((Exponent - 1.0) / Offset) * FGenericPlatformMath::Pow((Offset * Exponent) / ((Exponent - 1.0) * (1.0 + Offset)), Exponent);
	 * 	return Value * SFactor;
	 * }
	 */
	const VectorRegister4Double SFactor = VectorMultiply(VectorSetFloat1((Exponent - 1.0) / Offset), VectorPow(VectorSetFloat1((Offset * Exponent) / ((Exponent - 1.0) * (1.0 + Offset))), VectorSetFloat1(Exponent)));
	VectorRegister4Double ColorLT = VectorMultiply(Color, SFactor);
	const VectorRegister4Double CompareMask = VectorCompareGE(Color, VectorSetFloat1(Threshold));
	if (VectorMaskBits(CompareMask) == 0)	 // `< Threshold` branch
	{
		return ColorLT;
	}
	// NOTE: (yiliang.siew) `_mm_pow_pd` or others do _not_ guarantee behaviour matches that of `std::pow` since they are not scalar ops.
	// Difference in behaviour example result: `0.73193680806852646` versus `0.73193680806852635`.
	VectorRegister4Double ColorGE = VectorPow(VectorDivide(VectorAdd(Color, VectorSetDouble1(Offset)), VectorSetDouble1(1.0 + Offset)), VectorSetDouble1(Exponent));
	return VectorSelect(CompareMask, ColorGE, ColorLT);
}

/**
 * Applies a power law function with a linear segment near the origin.
 * Implements equation as described in: https://docs.acescentral.com/specifications/clf/#exponent
 *
 * @param Color 		Input colour to apply exponential function to.
 * @param Exponent 	Exponent factor.
 * @param Offset 		Offset factor.
 *
 * @return 			The new colour.
 */	
VectorRegister4Double SIMDMonCurveRev(const VectorRegister4Double& Color, const double Exponent, const double Offset)
{
/*
 *	This implements:
	const double Threshold = FGenericPlatformMath::Pow((Offset * Exponent) / ((Exponent - 1.0) * (1.0 + Offset)), Exponent);
	if (Value >= Threshold)
	{
		return ((1.0 + Offset) * FGenericPlatformMath::Pow(Value, 1.0 / Exponent)) - Offset;
	}
	else
	{
		const double SFactor = ((Exponent - 1.0) / Offset) * FGenericPlatformMath::Pow((Offset * Exponent) / ((Exponent - 1.0) * (1.0 + Offset)), Exponent);
		return Value / SFactor;
	}
 */
	ensureMsgf(Offset < 0.9 && Offset > 0.0, TEXT("The offset must be between [0, 0.9]. Inputs specified were: exponent: %lf and offset: %lf"), Exponent, Offset);
	ensureMsgf(Exponent > 1.0 && Exponent < 10.0, TEXT("The gamma must be between [1, 10]. Inputs specified were: exponent: %lf and offset: %lf"), Exponent, Offset);
	const FFloatStateSaveRestoreGuard FPState;
	// NOTE: (yiliang.siew) We don't need to use SSE math just to calculate a single threshold component or the SFactor.
	// Even if it means the math is somewhat inconsistent here in terms of the threshold cutoff point.
	// const double Threshold = FGenericPlatformMath::Pow((Offset * Exponent) / ((Exponent - 1.0) * (1.0 + Offset)), Exponent);
	// const double SFactor = ((Exponent - 1.0) / Offset) * FGenericPlatformMath::Pow((Offset * Exponent) / ((Exponent - 1.0) * (1.0 + Offset)), Exponent);
	const VectorRegister4Double Threshold = VectorPow(VectorSetFloat1((Offset * Exponent) / ((Exponent - 1.0) * (1.0 + Offset))), VectorSetFloat1(Exponent));
	const VectorRegister4Double SFactor = VectorMultiply(VectorSetFloat1((Exponent - 1.0) / Offset), Threshold);
	const VectorRegister4Double ColorLT = VectorDivide(Color, SFactor);
	const VectorRegister4Double CompareMask = VectorCompareGE(Color, Threshold);
	if (VectorMaskBits(CompareMask) == 0)	// `< Threshold` branch
	{
		return ColorLT;
	}
	const VectorRegister4Double ColorGE = VectorSubtract(VectorMultiply(VectorSetFloat1(1.0 + Offset), VectorPow(Color, VectorSetFloat1(1.0 / Exponent))), VectorSetFloat1(Offset));
	return VectorSelect(CompareMask, ColorGE, ColorLT);
}

/** In column-vector form (M * v), as written in the OCIO config quoted in `MakeSRGBFromColor`. */
static const FMatrix44d AP0ToRec709Matrix({2.52140088857822, -1.13399574938275, -0.387561856768867, 0}, {-0.276214061561748, 1.37259556630409, -0.0962823557364663, 0}, {-0.0153202000774786, -0.152992561800699, 1.16838719961932, 0}, {0, 0, 0, 1});

/** Transposed for `VectorTransformVector`, which multiplies a row vector (v * M). */
static const FMatrix44d AP0ToRec709MatrixTransposed = AP0ToRec709Matrix.GetTransposed();

static VectorRegister4Double TransformAP0ToLinearRec709(const color& InColor)
{
	// The sRGB encoding in `MakeSRGBFromColor` is undefined for negative input, so negative components are mirrored
	// (`y = f(x) where x > 0 and y = f(-x) where x < 0`); `ToLinearSRGBColor` shares this so both show the same color.
	const VectorRegister4Double Color = VectorAbs(MakeVectorRegisterDouble(InColor.R, InColor.G, InColor.B, 0.0));
	return VectorTransformVector(Color, &AP0ToRec709MatrixTransposed);
}

/// Native operator'+' overload.
void operator_U_2b_U(const color& C0, const color& C1, color& OutColor)
{
	const FFloatStateSaveRestoreGuard FPState;
	OutColor = {C0.R + C1.R, C0.G + C1.G, C0.B + C1.B};
}

/// Native operator'-' overload.
void operator_U_2d_U(const color& C0, const color& C1, color& OutColor)
{
	const FFloatStateSaveRestoreGuard FPState;
	OutColor = {C0.R - C1.R, C0.G - C1.G, C0.B - C1.B};
}

/// Native operator'*' overloads.
void operator_U_2a_U(const color& C0, const color& C1, color& OutColor)
{
	const FFloatStateSaveRestoreGuard FPState;
	OutColor = {C0.R * C1.R, C0.G * C1.G, C0.B * C1.B};
}
void operator_U_2a_U(const color& C, const double Factor, color& OutColor)
{
	const FFloatStateSaveRestoreGuard FPState;
	OutColor = {C.R * Factor, C.G * Factor, C.B * Factor};
}
void operator_U_2a_U(const color& C, const int64 Factor, color& OutColor)
{
	const FFloatStateSaveRestoreGuard FPState;
	OutColor = {C.R * Factor, C.G * Factor, C.B * Factor};
}
void operator_U_2a_U(const double Factor, const color& C, color& OutColor)
{
	const FFloatStateSaveRestoreGuard FPState;
	OutColor = {C.R * Factor, C.G * Factor, C.B * Factor};
}
void operator_U_2a_U(const int64 Factor, const color& C, color& OutColor)
{
	const FFloatStateSaveRestoreGuard FPState;
	OutColor = {C.R * Factor, C.G * Factor, C.B * Factor};
}

/// Native operator'/' overloads.
void operator_U_2f_U(const color& C, const double Factor, TOptional<color>& OutColor)
{
	const FFloatStateSaveRestoreGuard FPState;
	if (Factor == 0.0)
	{
		OutColor.Reset();
		return;
	}
	OutColor = {C.R / Factor, C.G / Factor, C.B / Factor};
}
void operator_U_2f_U(const color& C, const int64 Factor, TOptional<color>& OutColor)
{
	const FFloatStateSaveRestoreGuard FPState;
	if (Factor == 0)
	{
		OutColor.Reset();
		return;
	}
	OutColor = {C.R / Factor, C.G / Factor, C.B / Factor};
}

void MakeColorFromSRGB(const double Red, const double Green, const double Blue, color& Output)
{
	// NOTE: (yiliang.siew) Using SSE registers VS normal `pow()` gives about a difference of ~-0.0000000402823313 in the result.
	const FFloatStateSaveRestoreGuard FPState;
	VectorRegister4Double SRGBColor = MakeVectorRegisterDouble(Red, Green, Blue, 0.0);
	// For the conversion of linear values to sRGB encoded values, the result is undefined for
	// negative input (since the encoding function involves an exponent.) We therefore arbitrarily
	// take the modulus of all negative inputs here. (`y = f(x) where x > 0 and y = f(-x) where x < 0`.)
	SRGBColor = VectorAbs(SRGBColor);

	// inverse ExponentWithLinearTransform
	SRGBColor = SIMDMonCurveFwd(SRGBColor, 2.4, 0.055);

	FMatrix44d Transform;
	VectorMatrixInverse(&Transform, &AP0ToRec709Matrix);
	Transform = Transform.GetTransposed();
	
	const AlignedDouble4 FinalColor = VectorTransformVector(SRGBColor, &Transform);
	Output = {FinalColor[0], FinalColor[1], FinalColor[2]};
}

verse::tuple<double, double, double> MakeSRGBFromColor(const color& InColor)
{
	/*
	  Should match against reference transform used by OCIO config `config-aces-cg.ocio` version `0.2.0`.
	  The following text is directly copied as-is from the above-mentioned configuration file and serves
	  as a reference for validating the math in this function.
  - !<ColorSpace>
	name: Input - Generic - sRGB - Texture
	family: ""
	equalitygroup: ""
	bitdepth: 32f
	description: |
	  Convert ACES2065-1 to sRGB

	  CLFtransformID: urn:aswf:ocio:transformId:1.0:OCIO:Utility:AP0_to_Rec709-sRGB:1.0
	isdata: false
	categories: [file-io]
	encoding: sdr-video
	allocation: uniform
	from_scene_reference: !<GroupTransform>
	  name: AP0 to Rec.709 - sRGB
	  children:
		- !<MatrixTransform> {matrix: [2.52140088857822, -1.13399574938275, -0.387561856768867, 0,
									  -0.276214061561748, 1.37259556630409, -0.0962823557364663, 0,
									  -0.0153202000774786, -0.152992561800699, 1.16838719961932, 0,
									  0, 0, 0, 1]}
		- !<ExponentWithLinearTransform> {gamma: 2.4, offset: 0.055, direction: inverse}

	 */
	const FFloatStateSaveRestoreGuard FPState;
	const VectorRegister4Double Color = TransformAP0ToLinearRec709(InColor);

	// ExponentWithLinearTransform
	const AlignedDouble4 SRGBColor = SIMDMonCurveRev(Color, 2.4, 0.055);
	return {SRGBColor[0], SRGBColor[1], SRGBColor[2]};
}

void MakeColorFromSRGBValues(const int64 Red, const int64 Green, const int64 Blue, color& Output)
{
	const FFloatStateSaveRestoreGuard FPState;
	return MakeColorFromSRGB(static_cast<double>(Red) / 255.0, static_cast<double>(Green) / 255.0, static_cast<double>(Blue) / 255.0, Output);
}

void MakeColorFromHex(verse::string const& HexString, color& Output)
{
	const FFloatStateSaveRestoreGuard FPState;
	const FColor HexColor = FColor::FromHex(VerseStringToFString(HexString));
	const FLinearColor LinearColor{HexColor.R / 255.0f, HexColor.G / 255.0f, HexColor.B / 255.0f, HexColor.A / 255.0f};
	MakeColorFromSRGB(LinearColor.R, LinearColor.G, LinearColor.B, Output);
}

color ToColor(FLinearColor Color)
{
	const FFloatStateSaveRestoreGuard FPState;
	return color{Color.R, Color.G, Color.B};
}

color ToColor(const FColor Color)
{
	const FFloatStateSaveRestoreGuard FPState;
	const FLinearColor LinearColor{Color.R / 255.0f, Color.G / 255.0f, Color.B / 255.0f, Color.A / 255.0f};
	color Result = {};
	MakeColorFromSRGB(LinearColor.R, LinearColor.G, LinearColor.B, Result);
	return Result;
}

color_alpha ToColorAlpha(FLinearColor Color)
{
	const FFloatStateSaveRestoreGuard FPState;
	return color_alpha{color{Color.R, Color.G, Color.B}, Color.A};
}

color_alpha ToColorAlpha(FColor Color)
{
	const FFloatStateSaveRestoreGuard FPState;
	const FLinearColor LinearColor{Color.R / 255.0f, Color.G / 255.0f, Color.B / 255.0f, Color.A / 255.0f};
	color_alpha Result = {};
	MakeColorFromSRGB(LinearColor.R, LinearColor.G, LinearColor.B, Result.Color);
	Result.A = LinearColor.A;
	return Result;
}

FLinearColor ToFLinearColor(const color& InColor)
{
	const FFloatStateSaveRestoreGuard FPState;
	//Accept precision loss here until we find better general solutions for supporting doubles across the engine.
	return FLinearColor(static_cast<float>(InColor.R), static_cast<float>(InColor.G), static_cast<float>(InColor.B), 1.0);
}

FColor ToFColor(const color& InColor)
{
	const FFloatStateSaveRestoreGuard FPState;
	const verse::tuple<double, double, double> Color = MakeSRGBFromColor(InColor);
	const FLinearColor LinearColor(Color.Get<0>(), Color.Get<1>(), Color.Get<2>(), 1.0);
	return LinearColor.ToFColor(false);	   // We've already done the conversion in `MakeSRGBFromColor`.
}

FLinearColor ToFLinearColor(const color_alpha& InColorAlpha)
{
	return FLinearColor(static_cast<float>(InColorAlpha.Color.R), static_cast<float>(InColorAlpha.Color.G), static_cast<float>(InColorAlpha.Color.B), static_cast<float>(InColorAlpha.A));
}

FColor ToFColor(const color_alpha& InColorAlpha)
{
	const FFloatStateSaveRestoreGuard FPState;
	const verse::tuple<double, double, double> Color = MakeSRGBFromColor(InColorAlpha.Color);
	const FLinearColor LinearColor(Color.Get<0>(), Color.Get<1>(), Color.Get<2>(), InColorAlpha.A);
	return LinearColor.ToFColor(false);
}

FLinearColor ToLinearSRGBColor(const color& InColor)
{
	const FFloatStateSaveRestoreGuard FPState;
	const AlignedDouble4 Rec709Color = TransformAP0ToLinearRec709(InColor);
	return FLinearColor(
		static_cast<float>(FMath::Max(Rec709Color[0], 0.0)),
		static_cast<float>(FMath::Max(Rec709Color[1], 0.0)),
		static_cast<float>(FMath::Max(Rec709Color[2], 0.0)),
		1.0f);
}

FLinearColor ToLinearSRGBColor(const color_alpha& InColorAlpha)
{
	FLinearColor Result = ToLinearSRGBColor(InColorAlpha.Color);
	Result.A = static_cast<float>(InColorAlpha.A);
	return Result;
}

void MakeColorFromHSV(const double Hue, const double Saturation, const double Value, color& Output)
{
	const FFloatStateSaveRestoreGuard FPState;
	const FLinearColor HSVColor(Hue, Saturation, Value);
	const FLinearColor RGBColor = HSVColor.HSVToLinearRGB();
	MakeColorFromSRGB(RGBColor.R, RGBColor.G, RGBColor.B, Output);
}

verse::tuple<double, double, double> MakeHSVFromColor(const color& InColor)
{
	const FFloatStateSaveRestoreGuard FPState;
	const verse::tuple<double, double, double> SRGBLinearValues = MakeSRGBFromColor(InColor);
	const FLinearColor RGBColor(SRGBLinearValues.Get<0>(), SRGBLinearValues.Get<1>(), SRGBLinearValues.Get<2>(), 1.0);
	const FLinearColor HSVColor = RGBColor.LinearRGBToHSV();
	return {HSVColor.R, HSVColor.G, HSVColor.B};
}

// Formula and constants are referenced from: https://en.wikipedia.org/wiki/SRGB
// See: "From CIE XYZ to sRGB"
VectorRegister4Float SIMDLinearToSRGB(const VectorRegister4Float& AlignedColor)
{
	/*  This SSE math implements:
	 *  float LinearToSRGB(const float Value)
		{
			if (Value <= 0.0031308f)
			{
				return Value * 12.92f;
			}
			else
			{
				return 1.055f * FGenericPlatformMath::Pow(Value, 1.0f / 2.4f) - 0.055f;
			}
		}
	 */
	const FFloatStateSaveRestoreGuard FPState;
	const VectorRegister4Float AlignedColorLinearLE = VectorMultiply(AlignedColor, VectorSetFloat1(12.92f));
	const VectorRegister4Float CompareMask = VectorCompareGT(AlignedColor, VectorSetFloat1(0.0031308f));
	if (VectorMaskBits(CompareMask) == 0)
	{
		return AlignedColorLinearLE;
	}
	VectorRegister4Float AlignedColorLinearGT = VectorPow(AlignedColor, VectorSetFloat1(1.0f / 2.4f));
	AlignedColorLinearGT = VectorMultiply(VectorSetFloat1(1.055f), AlignedColorLinearGT);
	AlignedColorLinearGT = VectorSubtract(AlignedColorLinearGT, VectorSetFloat1(0.055f));

	return VectorSelect(CompareMask, AlignedColorLinearGT, AlignedColorLinearLE);
}

void MakeColorFromTemperature(const double Temperature, color& Output)
{
	const FFloatStateSaveRestoreGuard FPState;
	const double ClampedTemperature = FGenericPlatformMath::Max(Temperature, 0.0);
	alignas(16) FLinearColor Color = FLinearColor::MakeFromColorTemperature(ClampedTemperature);
	Color.A = 0.0f;	   // Do this since we only want to care about RGB and avoid the `pow()` path on this component.
	static_assert(sizeof(FLinearColor) == sizeof(VectorRegister4Float));
	VectorRegister4Float AlignedLinearColor = {};
	memcpy(&AlignedLinearColor, &Color, sizeof(VectorRegister4Float));
	const AlignedFloat4 AlignedColor = SIMDLinearToSRGB(VectorRegister4Float(AlignedLinearColor));
	MakeColorFromSRGB(AlignedColor[0], AlignedColor[1], AlignedColor[2], Output);
}
}	 // namespace Color
}	 // namespace verse

bool FVColor::operator==(const FVColor& Other) const
{
	return UE::PreciseFPEqual(R, Other.R)
		&& UE::PreciseFPEqual(G, Other.G)
		&& UE::PreciseFPEqual(B, Other.B);
}

uint32 GetTypeHash(const FVColor& C)
{
	uint32 Hash = UE::PreciseFPHash(C.R);
	Hash = HashCombine(Hash, UE::PreciseFPHash(C.G));
	Hash = HashCombine(Hash, UE::PreciseFPHash(C.B));
	return Hash;
}

bool FVColorAlpha::operator==(const FVColorAlpha& Other) const
{
	return Color == Other.Color && UE::PreciseFPEqual(A, Other.A);
}

uint32 GetTypeHash(const FVColorAlpha& C)
{
	return HashCombine(GetTypeHash(C.Color), UE::PreciseFPHash(C.A));
}
