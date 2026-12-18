// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Templates/TypeHash.h"
#include "UObject/ObjectMacros.h"

#include "TimeSignature.generated.h"

/** A simple container for a musical time signature (numerator and denominator.) */
USTRUCT(BlueprintType)
struct FTimeSignature
{
	GENERATED_BODY()

public:
	FTimeSignature()
		: Numerator(4)
		, Denominator(4)
	{}
	FTimeSignature(int32 InNumerator, int32 InDenominator)
		: Numerator(InNumerator)
		, Denominator(InDenominator)
	{}

	bool operator==(const FTimeSignature& Other) const
	{
		return Other.Numerator == Numerator && Other.Denominator == Denominator;
	}

	bool operator!=(const FTimeSignature& Other) const
	{
		return Other.Numerator != Numerator || Other.Denominator != Denominator;
	}

	/** Beats per quarter note: 2 in x/8, 0.5 in x/2. 0 when the denominator is 0. */
	float GetBeatsPerQuarterNote() const
	{
		return Denominator / 4.0f;
	}

	/** Quarter notes per beat: 0.5 in x/8, 2 in x/2. 0 when the denominator is 0. */
	float GetQuarterNotesPerBeat() const
	{
		return Denominator > 0 ? 4.0f / Denominator : 0.0f;
	}

	/** Quarter notes per bar: 4 in 4/4, 3 in 6/8. 0 when the denominator is 0. */
	float GetQuarterNotesPerBar() const
	{
		return Numerator * GetQuarterNotesPerBeat();
	}

	/** Any part that is not positive becomes 4, so 0/8 is 4/8 and 0/0 is 4/4. */
	FTimeSignature WithZerosFilled() const
	{
		return FTimeSignature{Numerator > 0 ? Numerator : 4, Denominator > 0 ? Denominator : 4};
	}

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="TimeSignature", meta=(ClampMin=1, ClampMax=99))
	int32 Numerator = 4;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="TimeSignature", meta=(ClampMin=1, ClampMax=99))
	int32 Denominator = 4;

	friend FORCEINLINE uint32 GetTypeHash(const FTimeSignature& InTimeSignature)
	{
		return HashCombineFast(GetTypeHash(InTimeSignature.Numerator), GetTypeHash(InTimeSignature.Denominator));
	}

	// 0/0, what a missing time signature reads as.
	// TODO: Make this the default constructed value, with callers that want 4/4 using FourFour.
	static const FTimeSignature Zero;
};

inline const FTimeSignature FTimeSignature::Zero{0, 0};
