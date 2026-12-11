// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once
#include "HarmonixMidi/MusicMapBase.h"
#include "HarmonixMidi/MidiConstants.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/UEOps.h"
#include <limits>

#include "BarMap.generated.h"

#define UE_API HARMONIXMIDI_API

class UTempoMap;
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


	bool IsValid() const
	{
		return Beat > 1.0f || FMath::IsNearlyEqual(Beat, 1.0f);
	}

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

/** A time signature associated with a specific tick in a midi file. */
USTRUCT()
struct FTimeSignaturePoint : public FMusicMapTimespanBase
{
	GENERATED_BODY()

public:
	static constexpr bool DefinedAsRegions = false;

	FTimeSignaturePoint()
		: BarIndex(0)
		, BeatIndex(0)
		, TimeSignature(4, 4) 
	{}
	FTimeSignaturePoint(int32 InBarIndex, int32 InBeatIndex, const FTimeSignature& InTimeSignature, int32 InStartTick, int32 InLengthTicks = 1)
		: FMusicMapTimespanBase(InStartTick, InLengthTicks)
		, BarIndex(InBarIndex)
		, BeatIndex(InBeatIndex)
		, TimeSignature(InTimeSignature)
	{}

	bool operator==(const FTimeSignaturePoint& Other) const
	{
		return	BarIndex == Other.BarIndex &&
				BeatIndex == Other.BeatIndex &&
				TimeSignature == Other.TimeSignature;
	}

	UPROPERTY()
	int32 BarIndex; // 0 based since it is internal!
	UPROPERTY()
	int32 BeatIndex; // 0 based since it is internal!
	UPROPERTY()
	FTimeSignature TimeSignature;

	struct BarLessThan
	{
		bool operator()(int32 InBarIndex, const FTimeSignaturePoint& Point) const { return InBarIndex < Point.BarIndex; }
		bool operator()(const FTimeSignaturePoint& Point, int32 InBarIndex) const { return Point.BarIndex < InBarIndex; }
		bool operator()(const FTimeSignaturePoint& PointA, const FTimeSignaturePoint& PointB) const { return PointA.BarIndex < PointB.BarIndex; }
	};

	struct BeatLessThan
	{
		bool operator()(int32 InBeatIndex, const FTimeSignaturePoint& Point) const { return InBeatIndex < Point.BeatIndex; }
		bool operator()(const FTimeSignaturePoint& Point, int32 InBeatIndex) const { return Point.BeatIndex < InBeatIndex; }
		bool operator()(const FTimeSignaturePoint& PointA, const FTimeSignaturePoint& PointB) const { return PointA.BeatIndex < PointB.BeatIndex; }
	};
};

/** A map of time signatures changes in a song. */
USTRUCT()
struct FBarMap
{
	GENERATED_BODY()

public:
	FBarMap()
		: TicksPerQuarterNote(Harmonix::Midi::Constants::GTicksPerQuarterNoteInt)
	{}
	UE_API bool operator==(const FBarMap& Other) const;

	/** Loading fills zeros in time signatures, as adding a point does. */
	UE_API void PostSerialize(const FArchive& Ar);

	UE_API void Empty();
	UE_API void Copy(const FBarMap& Other, int32 StartTick = 0, int32 EndTick = std::numeric_limits<int32>::max());
	UE_API bool IsEmpty() const;

	UE_API int32 CalculateMidiTick(const FMusicTimestamp& Timestamp, const EMidiClockSubdivisionQuantization Quantize) const;

	UE_API int32 SubdivisionToMidiTicks(const EMidiClockSubdivisionQuantization Division, const int32 AtTick) const;

	/** Called by the midi file importer before map points are added to this map */
	void SetTicksPerQuarterNote(int32 InTicksPerQuarterNote)
	{
		TicksPerQuarterNote = InTicksPerQuarterNote;
	}

	int32 GetTicksPerQuarterNote() const { return TicksPerQuarterNote; }

	void SupplyDefault() { AddTimeSignatureAtBarIncludingCountIn(0, 4, 4); }

	/** 
	 * Takes an FMusicTimestamp and computes the absolute (raw) total tick from the beginning of the 
	 * midi data. Based on the time signature(s), StartBar, and TicksPerQuarterNote set when the
	 * map was created.
	 * @param Timestamp
	 * @return The 0-based absolute tick in the midi data.
	 */
	UE_API float MusicTimestampToTick(const FMusicTimestamp& Timestamp) const;

	/**
	 * Takes an absolute tick and calculates a music timestamp. Uses the collection of time signatures,
	 * the setting of TicksPerQuarterNote, and the setting of StartBar to do its calculations. It will
	 * also optionally return the number of beats in the found bar, which is the numerator of the 
	 * current time signature.
	 * @param Tick 0-based 'raw total ticks'
	 * @param OutBeatPerBar Is not nullptr it will be filled in with the number of total beats in the described bar.
	 * @return The FMusicTimestamp where Bar 1 Beat 1 is the "beginning of the song" after count-in and pickup bars.
	 */
	UE_API FMusicTimestamp TickToMusicTimestamp(float Tick, int32* OutBeatsPerBar = nullptr) const;

	/**
	 * Takes an tick relative to "bar 1 beat 1" and calculates a music timestamp. Uses the collection of 
	 * time signatures, the setting of TicksPerQuarterNote, and the setting of StartBar to do its calculations.
	 * It will also optionally return the number of beats in the found bar, which is the numerator of the 
	 * current time signature.
	 * @param Tick 0-based tick offset from Bar 1. So Tick 0 will always be Bar 1 Beat 1 regarless of the length of 
	 *        the count-in or pickup bars.
	 * @param OutBeatPerBar Is not nullptr it will be filled in with the number of total beats in the described bar.
	 * @return The FMusicTimestamp where Bar 1 Beat 1 is the "beginning of the song" after count-in and pickup bars.
	 */
	UE_API FMusicTimestamp TickFromBarOneToMusicTimestamp(float Tick, int32* OutBeatsPerBar = nullptr) const;

	/**
	 * Takes a "music timestamp" bar and computes the absolute (raw) total tick from the beginning of the
	 * midi data. Optionally returns the number of beats in that bar and the number of ticks per beat.
	 * @param BarNumber As would be returned in a MusicTimestamp, where Bar 1 is the "beginning of the music" 
	 *            after count-in and pickups.
	 * @param optional OutBeatsPerBar Number of beats in this bar (numerator of the time signature)
	 * @param optional OutTicksPerBeat Number of ticks per beat (based on the time signature denominator and the system's TTPQ)
	 * @return The 0-based absolute tick in the midi data.
	 */
	UE_API int32 MusicTimestampBarToTick(int32 BarNumber, int32* OutBeatsPerBar = nullptr, int32* OutTicksPerBeat = nullptr) const;

	/**
	 * Takes a bar index and computes the absolute (raw) total tick from the beginning of the midi data. 
	 * This is a '0' based bar from the beginning of the raw midi data with no reference to count-in or pickup 
	 * data. Optionally returns the number of beats in that bar and the number of ticks per beat.
	 * @param BarIndex 0 based index of the bar
	 * @param optional OutBeatsPerBar Number of beats in this bar (numerator of the time signature)
	 * @param optional OutTicksPerBeat Number of ticks per beat (based on the time signature denominator and the system's TTPQ)
	 * @return The 0-based absolute tick in the midi data.
	 */
	UE_API int32 BarIncludingCountInToTick(int32 BarIndex, int32* OutBeatsPerBar = nullptr, int32* OutTicksPerBeat = nullptr) const;

	/**
	 * Take a bar, beat (1 based) within that bar, and tick (0 based) within that beat and computes the
	 * absolute (raw) total tick from the beginning of the  midi data. Based on the time signature(s), 
	 * StartBar, and TicksPerQuarterNote. 
	 * 
	 * NOTE: Here, bar and beat are as one would find them in a FMusicTimestamp structure... bar 1 
	 * beat 1 is the beginning of the song. Bars before '1' are count-in or pickup bars.
	 * 
	 * @param BarNumber Bar in question. Remember... songs start at bar 1 beat 1!
	 * @param BeatInBar 1-based beat in the bar. Given a time signature of x/y, there are 'x' beats in a bar, and each beat is 'y' in length.
	 * @param TickInBeat 0-based tick in the Beat. NOTE: The number of ticks in a beat depends on
	 *        the length of the beat (the denominator in the time signature) and the map's ticks per quarter note.
	 * @return The 0-based absolute tick in the midi data.
	 */
	UE_API int32 MusicTimestampBarBeatTickToTick(int32 BarNumber, int32 BeatInBar, int32 TickInBeat) const;

	/**
	 * Take a bar, beat (1 based) within that bar, and tick (0 based) within that beat and computes the
	 * absolute (raw) total tick from the beginning of the  midi data. Based on the time signature(s),
	 * and TicksPerQuarterNote. Here, bar is a 'raw' bar from the beginning of the midi data. There is no 
	 * consideration of count-in or pickup bars.
	 * 
	 * @param BarIndex Bar in question. The beginning of the midi data is bar 0!
	 * @param BeatInBar 1-based beat in the bar. Given a time signature of x/y, there are 'x' beats in a bar, and each beat is 'y' in length.
	 * @param TickInBeat 0-based tick in the Beat. NOTE: The number of ticks in a beat depends on
	 *        the length of the beat (the denominator in the time signature) and the map's ticks per quarter note.
	 * @return The 0-based absolute tick in the midi data.
	 */
	UE_API int32 BarBeatTickIncludingCountInToTick(int32 BarIndex, int32 BeatInBar, int32 TickInBeat) const;

	/**
	 * Take "raw" tick (tick from the beginning of the midi data and in units of TicksPerQuarterNote)
	 * and return a bar (0 based), beat in bar (1 based) within that bar, and tick (0 based) within that beat. 
	 * Here, the returned position is a 'raw' position from the beginning of the midi data. There is
	 * no consideration of count-in or pickup bars.
	 *
	 * @param RawTick from the beginning of the midi data.
	 * @param OutBarIndex (output)
	 * @param OutBeatInBar (1 based!) (output)
	 * @param OutTickIndexInBeat (output)
	 * @param OutBeatsPerBar (output - optional)
	 * @param OutTicksPerBeat (output - optional)
	 */
	UE_API void TickToBarBeatTickIncludingCountIn(int32 RawTick, int32& OutBarIndex, int32& OutBeatInBar, int32& OutTickIndexInBeat, int32* OutBeatsPerBar = nullptr, int32* OutTicksPerBeat = nullptr) const;

	/**
	 * Takes an absolute tick (from the beginning of the midi data) and calculates the fractional bar,
	 * where bar 0.0 is the beginning of the raw midi data.
	 *
	 * Uses the collection of time signatures and the setting of kTicksPerQuarterNoteInt
	 *
	 * @param Tick 0-based 'raw total ticks'
	 * @return The 0-based fractional bar index
	 */
	UE_API float TickToFractionalBarIncludingCountIn(float Tick) const;

	/**
	 * Takes an absolute tick (from the beginning of the midi data) and calculates the fractional beat,
	 * where beat 0.0 is the beginning of the raw midi data.
	 *
	 * Uses the collection of time signatures and the setting of kTicksPerQuarterNoteInt
	 *
	 * @param Tick 0-based 'raw total ticks'
	 * @return The 0-based fractional beat index
	 */
	UE_API float TickToFractionalBeatIncludingCountIn(float Tick) const;

	/**
	 * Takes an absolute tick (from the beginning of the midi data) and calculates the bar index,
	 * where bar 0 is the beginning of the raw midi data.
	 *
	 * Uses the collection of time signatures and the setting of kTicksPerQuarterNoteInt
	 *
	 * @param Tick 0-based 'raw total ticks'
	 * @return The 0-based integrer bar index
	 */
	UE_API int32 TickToBarIncludingCountIn(int32 Tick) const;

	/**
	 * Takes an absolute tick (from the beginning of the midi data) and calculates the beat index,
	 * where beat 0 is the beginning of the raw midi data.
	 *
	 * Uses the collection of time signatures and the setting of kTicksPerQuarterNoteInt
	 *
	 * @param Tick 0-based 'raw total ticks'
	 * @return The 0-based integral beat index
	 */
	UE_API int32 TickToBeatIncludingCountIn(float Tick) const;

	/**
	* Takes a fractional bar and returns the absolute tick. Note: Bar 0.0 is the beginning
	* of raw midi data. Uses the collection of time signatures and the setting of kTicksPerQuarterNoteInt
	* to do its calculations.
	*
	* Note: If the returned tick is negative it is BEFORE any authored midi content.
	* 
	* @param BarIncludingCountIn 0-based fractional bar
	* @return The 0-based raw tick
	*/
	UE_API float FractionalBarIncludingCountInToTick(float BarIncludingCountIn) const;

	/**
	* Takes a fractional beat and returns the absolute tick. Note: Beat 0.0 is the beginning
	* of raw midi data. Uses the collection of time signatures and the setting of kTicksPerQuarterNoteInt
	* to do its calculations.
	*
	* Note: If the returned tick is negative it is BEFORE any authored midi content.
	* 
	* @param BeatIncludingCountIn 0-based fractional beat
	* @return The 0-based raw tick
	*/
	UE_API float FractionalBeatIncludingCountInToTick(float BeatIncludingCountIn) const;

	/**
	 * Adds a time signature at the specified position, in this case a bar number as one would find
	 * in an FMusicTimestamp. In other words, a BarNumber before '1' would be in the count-in or pickup.
	 * @param BarNumber Bar 1 is the "beginning of the song". Bars before '1' are count-in or pickup bars.
	 * @param Numerator TIme Signature Numerator
	 * @param Denominator Time Signature Denominator
	 * @param SortNow Whether to sort the time signature points immediately or wait. 
	 * @param FailOnError If an error is detected halt execution.
	 */
	UE_API bool AddTimeSignatureAtMusicTimestampBar(int32 BarNumber, int32 Numerator, int32 Denominator, bool SortNow = true, bool FailOnError = true);

	/**
	 * Adds a time signature at the specified position, in this case a bar index indicating the bar index
	 * from the beginning of the raw midi data.
	 * @param BarIndex '0' based index of the bar where the time signature belongs.
	 * @param Numerator TIme Signature Numerator
	 * @param Denominator Time Signature Denominator
	 * @param SortNow Whether to sort the time signature points immediately or wait.
	 * @param FailOnError If an error is detected halt execution.
	 */
	UE_API bool AddTimeSignatureAtBarIncludingCountIn(int32 BarIndex, int32 InNumerator, int32 InDenominator, bool SortNow = true, bool FailOnError = true);

	/** Remove every point from the given tick onward */
	UE_API void WipeTimeSignaturePoints(int32 Tick);

	UE_API int32 GetNumTimeSignaturePoints() const;

	UE_API int32 GetPointIndexAtTick(int32 Tick) const;

	UE_API const FTimeSignaturePoint& GetTimeSignaturePoint(int32 Index) const;

	/** Changes the last point's time signature, filling in zeros as adding one does. The map must have a point. */
	UE_API void SetLastTimeSignature(const FTimeSignature& TimeSignature);

	UE_API const FTimeSignature& GetTimeSignatureAtTick(int32 InTick) const;

	// The last point at or before the tick, bar or beat, the first point before that, or a 4/4 point at 0 if empty.
	UE_API const FTimeSignaturePoint& GetPointAtTick(float Tick) const;
	UE_API const FTimeSignaturePoint& GetPointAtBar(float Bar) const;
	UE_API const FTimeSignaturePoint& GetPointAtBeat(float Beat) const;

	UE_API const FTimeSignature& GetTimeSignatureAtBar(int32 InBar) const;

	FORCEINLINE int32 GetTicksPerBeatAtPoint(const FTimeSignaturePoint& Point) const
	{
		return (TicksPerQuarterNote * 4) / Point.TimeSignature.Denominator;
	}

	FORCEINLINE int32 GetTicksPerBarAtPoint(const FTimeSignaturePoint& Point) const
	{
		return Point.TimeSignature.Numerator * GetTicksPerBeatAtPoint(Point);
	}

	UE_API void Finalize(int32 InLastTick);

	int32 GetTickOfBarOne() const { return MusicTimestampBarBeatTickToTick(1, 1, 0); }

	void SetStartBar(int32 InStartBar) { StartBar = InStartBar; }
	int32 GetStartBar() const { return StartBar; }

	// Returns the time signature points for inspection.
	const TArray<FTimeSignaturePoint>& GetTimeSignaturePoints() const { return Points; }

protected:
	UPROPERTY()
	int32 StartBar = 1;
	UPROPERTY()
	int32 TicksPerQuarterNote;
	UPROPERTY()
	TArray<FTimeSignaturePoint> Points;

	static UE_API const FTimeSignaturePoint sDefaultTimeSignature;

	// The time signature at a point, or 4/4 for an invalid index. Never has a zero, since adding, setting or loading a point fills zeros in.
	const FTimeSignature& GetTimeSignature(int32 Index) const
	{
		return Points.IsValidIndex(Index) ? Points[Index].TimeSignature : sDefaultTimeSignature.TimeSignature;
	}
};

template<>
struct TStructOpsTypeTraits<FBarMap> : public TStructOpsTypeTraitsBase2<FBarMap>
{
	enum
	{
		WithPostSerialize = true,
	};
};

#undef UE_API
