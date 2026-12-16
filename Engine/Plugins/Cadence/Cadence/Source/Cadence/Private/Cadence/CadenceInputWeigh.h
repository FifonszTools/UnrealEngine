// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Cadence/CadenceInputSubsystem.h"
#include "Cadence/CadenceSubStepInput.h"

/** The time-weighted input of one frame (cadence.VariableFrame.SubStepWeightLevels): pure rules over a level's timeline. */

/** cadence.VariableFrame.SubStepWeightLevels: whether the server applies a level action as its time-weighted mean per frame. */
CADENCE_API bool CadenceIsSubStepWeightLevelsEnabled();

/** One change of an input's level: the value held from Instant (a physics step count with fraction) on. */
struct FCadenceInputLevelChange
{
	double Instant = 0.0;
	FVector Value = FVector::ZeroVector;
};

/** A level's time-weighted mean over [SpanStart, SpanEnd) from HeldBefore through sorted Changes, or a cumulative sum. */
inline FVector CadenceWeighInputOverSpan(const FVector& HeldBefore, TConstArrayView<FCadenceInputLevelChange> Changes, double SpanStart, double SpanEnd, bool bCumulative)
{
	if (bCumulative)
	{
		FVector Sum = FVector::ZeroVector;
		for (const FCadenceInputLevelChange& Change : Changes)
		{
			if (Change.Instant < SpanEnd)
			{
				Sum += Change.Value;
			}
		}
		return Sum;
	}
	const double Span = SpanEnd - SpanStart;
	if (Span <= UE_DOUBLE_SMALL_NUMBER)
	{
		return Changes.IsEmpty() ? HeldBefore : Changes.Last().Value;
	}
	FVector Weighted = FVector::ZeroVector;
	FVector Level = HeldBefore;
	double From = SpanStart;
	for (const FCadenceInputLevelChange& Change : Changes)
	{
		const double At = FMath::Clamp(Change.Instant, SpanStart, SpanEnd);
		Weighted += Level * (At - From);
		Level = Change.Value;
		From = At;
	}
	Weighted += Level * (SpanEnd - From);
	return Weighted / Span;
}

/** Records a level change at Fraction of its step as a part of the merged entry; past the cap the last part takes the new value. */
inline void CadenceSubStepAddLevelPart(FCadenceInputEntry& Merged, const FCadenceInputEntry* PreviousFrame, const FCadenceInputEntry& Frame, float Fraction)
{
	const ETriggerEvent HeldEvents = ETriggerEvent::Triggered | ETriggerEvent::Ongoing;
	const bool bEdge = EnumHasAnyFlags(Frame.TriggerEventMask, ETriggerEvent::Started | ETriggerEvent::Completed | ETriggerEvent::Canceled);
	const bool bChanged = PreviousFrame == nullptr || bEdge
		|| PreviousFrame->Value.Get<FVector>() != Frame.Value.Get<FVector>()
		|| (PreviousFrame->TriggerEventMask & HeldEvents) != (Frame.TriggerEventMask & HeldEvents);
	if (!bChanged)
	{
		return;
	}
	if (FCadenceInputEntry::FSubStepPart* WirePart = CadenceSubStepFindWirePart(Merged, Fraction))
	{
		*WirePart = { Fraction, Frame.Value.Get<FVector>(), Frame.TriggerEventMask, Frame.ElapsedProcessedTime, Frame.ElapsedTriggeredTime };
	}
	else if (Merged.SubStepParts.Num() >= UE::Cadence::MaxSubStepPartsPerEntry)
	{
		const ETriggerEvent Events = Merged.SubStepParts.Last().Events | Frame.TriggerEventMask;
		Merged.SubStepParts.Last() = { Fraction, Frame.Value.Get<FVector>(), Events, Frame.ElapsedProcessedTime, Frame.ElapsedTriggeredTime };
	}
	else
	{
		Merged.SubStepParts.Add({ Fraction, Frame.Value.Get<FVector>(), Frame.TriggerEventMask, Frame.ElapsedProcessedTime, Frame.ElapsedTriggeredTime });
	}
}
