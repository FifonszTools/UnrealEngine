// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Music/MusicTime/MusicTimestamp.h"
#include "Music/MusicTime/TimeSignature.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MusicTimestamp)

void FMusicTimestamp::IncrementByBeats(float Beats, const FTimeSignature& TimeSignature)
{
	if (TimeSignature.Numerator <= 0)
	{
		return;
	}

	// Beats are 1-indexed, so in 4/4 beat 4.999 is still within the bar.
	// Backward first, since rounding there can land on the next bar line.
	Beat += Beats;
	while (Beat < 1.0f)
	{
		--Bar;
		Beat += TimeSignature.Numerator;
	}
	while (Beat >= static_cast<float>(TimeSignature.Numerator + 1))
	{
		++Bar;
		Beat -= TimeSignature.Numerator;
	}
}
