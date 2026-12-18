// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "HarmonixMidi/BarMap.h"
#include "HarmonixMidi/MidiConstants.h"
#include "HarmonixMidi/SongMaps.h"

#include "Misc/ScopeLock.h"
#include "Serialization/Archive.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(BarMap)

const FTimeSignaturePoint FBarMap::sDefaultTimeSignature(0, 0, FTimeSignature(4, 4), 0, std::numeric_limits<int32>::max());

bool FBarMap::operator==(const FBarMap& Other) const
{
	if (StartBar != Other.StartBar || TicksPerQuarterNote != Other.TicksPerQuarterNote || Points.Num() != Other.Points.Num())
	{
		return false;
	}
	for (int32 PointIndex = 0; PointIndex < Points.Num(); ++PointIndex)
	{
		if (Points[PointIndex] != Other.Points[PointIndex])
		{
			return false;
		}
	}
	return true;
}

void FBarMap::PostSerialize(const FArchive& Ar)
{
	if (!Ar.IsLoading())
	{
		return;
	}

	bool bFilledAny = false;
	for (FTimeSignaturePoint& Point : Points)
	{
		const FTimeSignature Filled = Point.TimeSignature.WithZerosFilled();
		if (Filled != Point.TimeSignature)
		{
			Point.TimeSignature = Filled;
			bFilledAny = true;
		}
	}
	if (!bFilledAny)
	{
		return;
	}

	// A point's tick and beat were counted through the zero, so place each point after it again, as adding them now would.
	for (int32 Index = 1; Index < Points.Num(); ++Index)
	{
		const FTimeSignaturePoint& Previous = Points[Index - 1];
		const int32 BarsPassed = Points[Index].BarIndex - Previous.BarIndex;
		Points[Index].StartTick = Previous.StartTick + BarsPassed * GetTicksPerBarAtPoint(Previous);
		Points[Index].BeatIndex = Previous.BeatIndex + BarsPassed * GetTimeSignature(Index - 1).Numerator;
	}
	UE_LOGF(LogMIDI, Display, "%ls: Filled in a zero in a saved time signature, as 4.", *Ar.GetArchiveName());
}

void FBarMap::Empty()
{
	Points.Empty();
}

void FBarMap::Copy(const FBarMap& Other, int32 StartTick, int32 EndTick)
{
	TicksPerQuarterNote = Other.TicksPerQuarterNote;
	FMusicMapUtl::Copy(Other.Points, Points, StartTick, EndTick);
}

bool FBarMap::IsEmpty() const
{
	return Points.IsEmpty();
}

int32 FBarMap::CalculateMidiTick(const FMusicTimestamp& Timestamp, const EMidiClockSubdivisionQuantization Quantize) const
{
	int32 TriggerTick = 0;
	if (Quantize == EMidiClockSubdivisionQuantization::None)
	{
		TriggerTick = FMath::RoundToInt32(MusicTimestampToTick(Timestamp));
	}
	else
	{
		int32 RawTick = FMath::RoundToInt32(MusicTimestampToTick(Timestamp));
		int32 BarTick = MusicTimestampBarToTick(Timestamp.Bar);
		int32 TicksPerQuantizationUnit = SubdivisionToMidiTicks(Quantize, RawTick);
		if (ensure(TicksPerQuantizationUnit > 0))
		{
			float NumUnits = ((float)(RawTick - BarTick)) / (float)TicksPerQuantizationUnit;
			int32 NumWholeUnits = FMath::RoundToInt32(NumUnits);
			TriggerTick = BarTick + (NumWholeUnits * TicksPerQuantizationUnit);
		}
		else
		{
			TriggerTick = FMath::RoundToInt32(MusicTimestampToTick(Timestamp));
		}
	}
	return TriggerTick;
}

int32 FBarMap::SubdivisionToMidiTicks(const EMidiClockSubdivisionQuantization Division, const int32 AtTick) const
{
	// A count-in tick gets the first time signature, as TickToMusicTimestamp counts it.
	return Harmonix::Midi::Constants::SubdivisionToMidiTicks(Division, GetTimeSignatureAtTick(AtTick), TicksPerQuarterNote);
}

float FBarMap::MusicTimestampToTick(const FMusicTimestamp& Timestamp) const
{
	float Beat = Timestamp.Beat;
	if (Beat < 1.0f)
	{
		if (Beat >= 0.0f)
		{
			UE_LOGF(LogMIDI, Warning, "Beat %f specified in Music Timestamp! Beats in Music Timestamps are '1' based. Beat 1.0 is the first beat in the specified bar. Adding 1.0 to the specified Beat!", Beat);
			Beat += 1.0f;
		}
		else
		{
			UE_LOGF(LogMIDI, Warning, "Negative beat (%f) specified in Music Timestamp. This is not allowed! Beats are '1' based in Music Timestamps and must be positive. Using beat 1!", Beat);
			Beat = 1.0f;
		}
	}

	int32 BarIndex = Timestamp.Bar - StartBar;
	Beat -= 1.0f;
	const FTimeSignaturePoint& Point = GetPointAtBar(BarIndex);
	int32 BarDelta = BarIndex - Point.BarIndex;
	return Point.StartTick +
		BarDelta * GetTicksPerBarAtPoint(Point) +
		Beat * GetTicksPerBeatAtPoint(Point);
}

int32 FBarMap::MusicTimestampBarToTick(int32 InBar, int32* OutBeatsPerBar, int32* OutTicksPerBeat) const
{
	int32 BarIndex = InBar - StartBar;
	return BarIncludingCountInToTick(BarIndex, OutBeatsPerBar, OutTicksPerBeat);
}

int32 FBarMap::BarIncludingCountInToTick(int32 BarIndex, int32* OutBeatsPerBar, int32* OutTicksPerBeat) const
{
	const FTimeSignaturePoint& Point = GetPointAtBar(BarIndex);
	if (OutBeatsPerBar)
	{
		*OutBeatsPerBar = Point.TimeSignature.Numerator;
	}
	if (OutTicksPerBeat)
	{
		*OutTicksPerBeat = GetTicksPerBeatAtPoint(Point);
	}
	int32 BarDelta = BarIndex - Point.BarIndex;
	return Point.StartTick + (BarDelta * GetTicksPerBarAtPoint(Point));
}

int32 FBarMap::MusicTimestampBarBeatTickToTick(int32 Bar, int32 BeatInBar, int32 TickInBeat) const
{
	int32 BarIndex = Bar - StartBar;
	return BarBeatTickIncludingCountInToTick(BarIndex, BeatInBar, TickInBeat);
}

int32 FBarMap::BarBeatTickIncludingCountInToTick(int32 BarIndex, int32 BeatInBar, int32 TickInBeat) const
{
	if (BeatInBar < 1)
	{
		UE_LOGF(LogMIDI, Warning, "Beat %d specified as a \"beat in bar\". Beat 1 is the first beat in a bar. Using Beat 1!", BeatInBar);
		BeatInBar = 0;
	}
	else
	{
		BeatInBar--;
	}

	const FTimeSignaturePoint& Point = GetPointAtBar(BarIndex);
	int32 BarDelta = BarIndex - Point.BarIndex;
	int32 TicksPerBeat = GetTicksPerBeatAtPoint(Point);
	if (BeatInBar >= Point.TimeSignature.Numerator)
	{
		UE_LOGF(LogMIDI, Warning, "BarBeatTickToAbsoluteTick: Supplied 'BeatInBar' is greater than the number of beats in the specified bar!");
	}
	if (TickInBeat >= TicksPerBeat)
	{
		UE_LOGF(LogMIDI, Warning, "BarBeatTickToAbsoluteTick: Supplied 'TickInBeat' is greater than the number of ticks in each beat at the specified bar!");
	}
	return Point.StartTick +
			(BarDelta * GetTicksPerBarAtPoint(Point)) +
			(BeatInBar * TicksPerBeat) +
			TickInBeat;
}

void FBarMap::TickToBarBeatTickIncludingCountIn(int32 InTick, int32& OutBarIndex, int32& OutBeatInBar, int32& OutTickIndexInBeat, int32* OutBeatsPerBar, int32* OutTicksPerBeat) const
{
	const FTimeSignaturePoint& Point = GetPointAtTick(InTick);
	int32 TicksPerBar = GetTicksPerBarAtPoint(Point);
	int32 TicksPerBeat = GetTicksPerBeatAtPoint(Point);
	int32 TicksPast = InTick - Point.StartTick;
	// Step back to the bar line at or before InTick. This has to floor rather than truncate toward zero
	int32 BarsPassed = FMath::FloorToInt32(double(TicksPast) / TicksPerBar);
	OutBarIndex = Point.BarIndex + BarsPassed;
	TicksPast -= BarsPassed * TicksPerBar;
	OutBeatInBar = TicksPast / TicksPerBeat;
	OutTickIndexInBeat = TicksPast - (OutBeatInBar * TicksPerBeat);
	OutBeatInBar++; // Beat is one based to be consistent with BarBeatTickIncludingCountInToTick
	if (OutBeatsPerBar)
	{
		*OutBeatsPerBar = Point.TimeSignature.Numerator;
	}
	if (OutTicksPerBeat)
	{
		*OutTicksPerBeat = TicksPerBeat;
	}
}

FMusicTimestamp FBarMap::TickToMusicTimestamp(float Tick, int32* OutBeatsPerBar) const
{
	FMusicTimestamp Result;
	const FTimeSignaturePoint& Point = GetPointAtTick(Tick);
	int32 TicksPerBar = GetTicksPerBarAtPoint(Point);
	float TicksPassed = Tick - Point.StartTick;
	if (TicksPassed < 0)
	{
		// Step back to the bar line at or before Tick. This has to floor rather than truncate toward zero
		int32 BarsPassed = -FMath::FloorToInt32(TicksPassed / float(TicksPerBar));
		TicksPassed += BarsPassed * TicksPerBar;
		float BeatsPassed = TicksPassed / GetTicksPerBeatAtPoint(Point);
		Result.Bar = Point.BarIndex - BarsPassed + StartBar; // 1 based
		Result.Beat = BeatsPassed + 1.0f; // 1 based
	}
	else
	{
		int32 BarsPassed = FMath::FloorToInt32(TicksPassed / TicksPerBar);
		TicksPassed -= BarsPassed * TicksPerBar;
		float BeatsPassed = TicksPassed / GetTicksPerBeatAtPoint(Point);
		Result.Bar = Point.BarIndex + BarsPassed + StartBar; // 1 based
		Result.Beat = BeatsPassed + 1.0f; // 1 based
	}
	if (OutBeatsPerBar) *OutBeatsPerBar = Point.TimeSignature.Numerator;
	return Result;
}

FMusicTimestamp FBarMap::TickFromBarOneToMusicTimestamp(float InTickFromBarOne, int32* OutBeatsPerBar) const
{
	return TickToMusicTimestamp(InTickFromBarOne + GetTickOfBarOne(), OutBeatsPerBar);
}

float FBarMap::TickToFractionalBeatIncludingCountIn(float Tick) const
{
	const FTimeSignaturePoint& Point = GetPointAtTick(Tick);
	return Point.BeatIndex + ((Tick - Point.StartTick) / GetTicksPerBeatAtPoint(Point));
}

float FBarMap::TickToFractionalBarIncludingCountIn(float Tick) const
{
	const FTimeSignaturePoint& Point = GetPointAtTick(Tick);
	float TicksPast = Tick - Point.StartTick;
	int32 TicksPerBar = GetTicksPerBarAtPoint(Point);
	float BarsPassed = TicksPast / TicksPerBar;
	return Point.BarIndex + BarsPassed;
}

int32 FBarMap::TickToBarIncludingCountIn(int32 Tick) const
{
	const FTimeSignaturePoint& Point = GetPointAtTick(Tick);
	int32 TicksPast = Tick - Point.StartTick;
	int32 TicksPerBar = GetTicksPerBarAtPoint(Point);
	int32 BarsPassed = FMath::FloorToInt32(double(TicksPast) / TicksPerBar);
	return Point.BarIndex + BarsPassed;
}

int32 FBarMap::TickToBeatIncludingCountIn(float Tick) const
{
	const FTimeSignaturePoint& Point = GetPointAtTick(Tick);
	return Point.BeatIndex + FMath::FloorToInt32((Tick - Point.StartTick) / GetTicksPerBeatAtPoint(Point));
}

float FBarMap::FractionalBarIncludingCountInToTick(float Bar) const
{
	const FTimeSignaturePoint& Point = GetPointAtBar(Bar);
	float BarsPassed = Bar - Point.BarIndex;
	int32 TicksPerBar = GetTicksPerBarAtPoint(Point);
	return Point.StartTick + BarsPassed * TicksPerBar;
}

float FBarMap::FractionalBeatIncludingCountInToTick(float Beat) const
{
	const FTimeSignaturePoint& Point = GetPointAtBeat(Beat);
	float BeatsPassed = Beat - Point.BeatIndex;
	int32 TicksPerBeat = GetTicksPerBeatAtPoint(Point);
	return Point.StartTick + BeatsPassed * TicksPerBeat;
}

bool FBarMap::AddTimeSignatureAtMusicTimestampBar(int32 BarNumber, int32 Numerator, int32 Denominator, bool SortNow, bool FailOnError)
{
	int BarIndex = BarNumber - StartBar;
	return AddTimeSignatureAtBarIncludingCountIn(BarIndex, Numerator, Denominator, SortNow, FailOnError);
}

bool FBarMap::AddTimeSignatureAtBarIncludingCountIn(int32 BarIndex, int32 Numerator, int32 Denominator, bool SortNow, bool FailOnError)
{
	if (BarIndex < 0)
	{
		BarIndex = 0;
	}

	const FTimeSignature TimeSignature = FTimeSignature{Numerator, Denominator}.WithZerosFilled();

	if (BarIndex == 0)
	{
		if (!Points.IsEmpty())
		{
			if (Points[0].BarIndex == 0 && Points[0].TimeSignature == TimeSignature)
			{
				// Some DAWs are exporting midi with multiple duplicate time signatures in the file. (Looking at you Ableton!)
				UE_LOGF(LogMIDI, VeryVerbose, "Ignoring duplicate time signature at beginning of the MIDI data.");
				return true;
			}

			if (FailOnError)
			{
				checkf(false, TEXT("Multiple time signatures at start of song"));
			}
			return false;
		}
		FMusicMapUtl::AddPoint<FTimeSignaturePoint, int32, int32, const FTimeSignature&>(0, 0, TimeSignature, Points, 0, SortNow);
	}
	else
	{
		if (Points.IsEmpty())
		{
			// A time signature change after the start when there is no initial time signature is a valid request (.mid files can be authored this way)
			// So we add a time signature of 4/4 to the start here, which is our usual default behavior 
			FMusicMapUtl::AddPoint<FTimeSignaturePoint, int32, int32, const FTimeSignature&>(0, 0, FTimeSignature(4, 4), Points, 0, SortNow);
		}

		FTimeSignaturePoint& LastSig = Points.Last();
		int32 BarsPassed = BarIndex - LastSig.BarIndex;
		if (BarsPassed <= 0)
		{
			if (FailOnError)
			{
				checkf(false, TEXT("Multiple time signatures at bar %d"), BarIndex + StartBar);
			}
			return false;
		}
		int32 TicksPassed  = BarsPassed * GetTicksPerBarAtPoint(LastSig);
		int32 ThisTick     = LastSig.StartTick + TicksPassed;
		int32 BeatsPassed = BarsPassed * GetTimeSignature(Points.Num() - 1).Numerator;
		int32 ThisBeat    = LastSig.BeatIndex + BeatsPassed;
		FMusicMapUtl::AddPoint<FTimeSignaturePoint, int32, int32, const FTimeSignature&>(BarIndex, ThisBeat, TimeSignature, Points, ThisTick, SortNow);
	}
	return true;
}

void FBarMap::WipeTimeSignaturePoints(int32 Tick)
{
	FMusicMapUtl::RemovePointsOnAndAfterTick(Points, Tick);
}

int32 FBarMap::GetNumTimeSignaturePoints() const
{
	return Points.Num();
}

int32 FBarMap::GetPointIndexAtTick(int32 Tick) const
{
	return FMusicMapUtl::GetPointIndexAtTick(Points, Tick);
}

const FTimeSignaturePoint& FBarMap::GetTimeSignaturePoint(int32 Index) const
{
	if (Points.IsEmpty())
	{
		return sDefaultTimeSignature;
	}

	if (!Points.IsValidIndex(Index))
	{
		Index = 0;
	}

	return Points[Index];
}

void FBarMap::SetLastTimeSignature(const FTimeSignature& TimeSignature)
{
	check(!Points.IsEmpty());
	Points.Last().TimeSignature = TimeSignature.WithZerosFilled();
}

const FTimeSignature& FBarMap::GetTimeSignatureAtTick(int32 Tick) const
{
	return GetPointAtTick(Tick).TimeSignature;
}

const FTimeSignature& FBarMap::GetTimeSignatureAtBar(int32 Bar) const
{
	return GetPointAtBar(Bar - StartBar).TimeSignature;
}

const FTimeSignaturePoint& FBarMap::GetPointAtTick(float Tick) const
{
	return Points.IsEmpty() ? sDefaultTimeSignature : Points[FMath::Max(GetPointIndexAtTick(FMath::FloorToInt32(Tick)), 0)];
}

const FTimeSignaturePoint& FBarMap::GetPointAtBar(float Bar) const
{
	return Points.IsEmpty() ? sDefaultTimeSignature : Points[FMath::Max(Algo::UpperBound(Points, FMath::FloorToInt32(Bar), FTimeSignaturePoint::BarLessThan()) - 1, 0)];
}

const FTimeSignaturePoint& FBarMap::GetPointAtBeat(float Beat) const
{
	return Points.IsEmpty() ? sDefaultTimeSignature : Points[FMath::Max(Algo::UpperBound(Points, FMath::FloorToInt32(Beat), FTimeSignaturePoint::BeatLessThan()) - 1, 0)];
}

void FBarMap::Finalize(int32 InLastTick)
{
	if (Points.IsEmpty())
	{
		SupplyDefault();
	}
	FMusicMapUtl::Finalize(Points, InLastTick);
}
