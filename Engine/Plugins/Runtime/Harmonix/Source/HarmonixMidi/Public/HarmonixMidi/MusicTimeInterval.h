// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HarmonixMidi/SongMaps.h"
#include "MusicTimeInterval.generated.h"

#define UE_API HARMONIXMIDI_API

USTRUCT(MinimalAPI, BlueprintType)
struct FMusicTimeInterval
{
	GENERATED_BODY()

	UE_API FMusicTimeInterval();
	UE_API FMusicTimeInterval(EMidiClockSubdivisionQuantization InInterval, EMidiClockSubdivisionQuantization InOffset, int32 InIntervalMultiplier, int32 InOffsetMultiplier);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Time Interval Settings")
	EMidiClockSubdivisionQuantization Interval = EMidiClockSubdivisionQuantization::Beat;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Time Interval Settings")
	EMidiClockSubdivisionQuantization Offset = EMidiClockSubdivisionQuantization::Beat;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Time Interval Settings")
	int32 IntervalMultiplier = 1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Time Interval Settings")
	int32 OffsetMultiplier = 0;

	UE_API bool operator==(const FMusicTimeInterval& Other) const;
};

#undef UE_API
