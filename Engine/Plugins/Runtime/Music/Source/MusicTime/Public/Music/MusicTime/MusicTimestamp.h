// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Misc/UEOps.h"
#include "Templates/TypeHash.h"
#include "UObject/ObjectMacros.h"

#include "MusicTimestamp.generated.h"

#define UE_API MUSICTIME_API

struct FTimeSignature;

USTRUCT(BlueprintType)
struct FMusicTimestamp
{
	GENERATED_BODY()

public:
	/** The musical bar: bar one is 1, and count-in bars are 0 or less. */
	UPROPERTY(Category = "Music", EditAnywhere, BlueprintReadWrite)
	int32 Bar = 1;
	/**
	 * The beat within the bar, from 1 up to 1 + the time signature numerator.
	 * A beat is the time signature's denominator note, so a 6/8 bar counts eighth notes.
	 */
	UPROPERTY(Category = "Music", EditAnywhere, BlueprintReadWrite)
	float Beat = 1.0f;

	FMusicTimestamp() = default;
	FMusicTimestamp(int32 InBar, float InBeat)
		: Bar(InBar)
		, Beat(InBeat)
	{}

	void Reset()
	{
		Bar = 1;
		Beat = 1.0f;
	}

	// Moves by Beats, which may be negative, carrying bars of TimeSignature. Does nothing without a numerator.
	UE_API void IncrementByBeats(float Beats, const FTimeSignature& TimeSignature);

	// UEOps derives ==, !=, <, <=, > and >= from these. Equality is exact, as the hash is.
	bool UEOpEquals(const FMusicTimestamp& Other) const
	{
		return Bar == Other.Bar && Beat == Other.Beat;
	}

	bool UEOpLessThan(const FMusicTimestamp& Other) const
	{
		return Bar < Other.Bar || (Bar == Other.Bar && Beat < Other.Beat);
	}

	friend FORCEINLINE uint32 GetTypeHash(const FMusicTimestamp& InTimestamp)
	{
		return HashCombineFast(GetTypeHash(InTimestamp.Bar), GetTypeHash(InTimestamp.Beat));
	}
};

#undef UE_API
