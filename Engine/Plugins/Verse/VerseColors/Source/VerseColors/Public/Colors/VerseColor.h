// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "VerseColors.Colors.gen.h"
#include "Templates/TypeHash.h"

#include "VerseColor.generated.h"

struct FColor;

USTRUCT(BlueprintType, Verse = (Name = "color", Module = "Colors", persona_constructible))
struct FVColor
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = General, meta = (DisplayName = "R"))
	double R = 0.0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = General, meta = (DisplayName = "G"))
	double G = 0.0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = General, meta = (DisplayName = "B"))
	double B = 0.0;

	VERSECOLORS_API bool operator==(const FVColor& Other) const;
	friend VERSECOLORS_API uint32 GetTypeHash(const FVColor& C);
};

template<> struct TStructOpsTypeTraits<FVColor> : public TStructOpsTypeTraitsBase2<FVColor>
{
	enum
	{
		WithIdenticalViaEquality = true,
	};
};

USTRUCT(BlueprintType, Verse = (Name = "color_alpha", Module = "Colors", persona_constructible))
struct FVColorAlpha
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = General, meta = (DisplayName = "Color"))
	FVColor Color;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = General, meta = (DisplayName = "A"))
	double A = 0.0;

	VERSECOLORS_API bool operator==(const FVColorAlpha& Other) const;
	friend VERSECOLORS_API uint32 GetTypeHash(const FVColorAlpha& C);
};

template<> struct TStructOpsTypeTraits<FVColorAlpha> : public TStructOpsTypeTraitsBase2<FVColorAlpha>
{
	enum
	{
		WithIdenticalViaEquality = true,
	};
};

namespace verse
{
	namespace Colors
	{
		// Native only utility API
		VERSECOLORS_API color ToColor(FLinearColor Color);
		VERSECOLORS_API color ToColor(FColor Color);
		
		VERSECOLORS_API color_alpha ToColorAlpha(FLinearColor Color);
		VERSECOLORS_API color_alpha ToColorAlpha(FColor Color);

		/**
		 * Copies the AP0 values unconverted, for AP0 consumers and round-trips with ToColor(FLinearColor).
		 * UI/Slate code expects linear sRGB and should use ToLinearSRGBColor.
		 */
		VERSECOLORS_API FLinearColor ToFLinearColor(const color& InColor);
		VERSECOLORS_API FColor ToFColor(const color& InColor);
		
		VERSECOLORS_API FLinearColor ToFLinearColor(const color_alpha& InColorAlpha);
		VERSECOLORS_API FColor ToFColor(const color_alpha& InColorAlpha);

		/**
		 * Converts AP0 to linear Rec.709/sRGB, the space Slate and UMG expect: matrix only, no transfer function.
		 * Matches ToFColor once quantized, but keeps components above 1 instead of saturating them.
		 * Negative inputs are mirrored and negative results clamped to 0, as ToFColor does.
		 */
		VERSECOLORS_API FLinearColor ToLinearSRGBColor(const color& InColor);
		VERSECOLORS_API FLinearColor ToLinearSRGBColor(const color_alpha& InColorAlpha);
	}
}

