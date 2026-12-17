// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HarmonixMetasound/MidiOps/PulseGenerator.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace Harmonix::Midi::Ops::Tests
{
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FMidiPulseGeneratorBasicTest,
		"Harmonix.Midi.Ops.PulseGenerator.Basic",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	bool FMidiPulseGeneratorBasicTest::RunTest(const FString&)
	{
		FMidiPulseGenerator PulseGenerator;
		
		Metasound::FOperatorSettings OperatorSettings{ 48000, 100 };

		constexpr float Tempo = 123;
		constexpr uint8 TimeSigNumerator = 4;
		constexpr uint8 TimeSigDenominator = 4;
		const auto Clock = MakeShared<HarmonixMetasound::FMidiClock>(OperatorSettings);
		Clock->AttachToSongMapEvaluator(MakeShared<FSongMaps>(Tempo, TimeSigNumerator, TimeSigDenominator));
		
		HarmonixMetasound::FMidiStream OutputStream;

		// Default: a pulse every beat
		{
			constexpr int32 NotesUntilWeAreSatisfiedThisWorks = 23;
			int32 NumNotesReceived = 0;

			Clock->SeekTo(0,0,0);
			Clock->SetTransportState(0, HarmonixMetasound::EMusicPlayerTransportState::Playing);

			FMusicTimeInterval Interval = PulseGenerator.GetInterval();
			FMusicTimestamp NextPulse{ 1, 1 };
			NextPulse = Clock->GetSongMapEvaluator().IncrementTimestampByOffset(NextPulse, Interval);

			int32 EndTick = 0;
			{
				FMusicTimestamp EndTimestamp{ NextPulse };
				for (int i = 0; i < NotesUntilWeAreSatisfiedThisWorks; ++i)
				{
					EndTimestamp = Clock->GetSongMapEvaluator().IncrementTimestampByInterval(EndTimestamp, Interval);
				}
				EndTick = Clock->GetSongMapEvaluator().MusicTimestampToTick(EndTimestamp);
			}
			
			while (Clock->GetLastProcessedMidiTick() < EndTick)
			{
				// Advance the clock, which will advance the play cursor in the pulse generator
				Clock->Advance(0, OperatorSettings.GetNumFramesPerBlock());

				// Process, which will pop the next notes
				OutputStream.PrepareBlock();
				PulseGenerator.Process(*Clock, OutputStream);
				
				// If this is a block where we should get a pulse, check that we got it
				if (Clock->GetLastProcessedMidiTick() >= Clock->GetSongMapEvaluator().MusicTimestampToTick(NextPulse))
				{
					const bool ShouldGetNoteOff = NumNotesReceived > 0;

					bool GotNoteOn = false;
					bool GotNoteOff = false;

					const TArray<HarmonixMetasound::FMidiStreamEvent> Events = OutputStream.GetEventsInBlock();

					if (Events.Num() != (ShouldGetNoteOff ? 2 : 1))
					{
						return false;
					}

					UTEST_EQUAL("Got the right number of events", Events.Num(), ShouldGetNoteOff ? 2 : 1);

					for (const HarmonixMetasound::FMidiStreamEvent& Event : Events)
					{
						if (Event.MidiMessage.IsNoteOn())
						{
							GotNoteOn = true;

							UTEST_EQUAL("Right track", Event.TrackIndex, PulseGenerator.Track);
							UTEST_EQUAL("Right channel", Event.MidiMessage.GetStdChannel(), PulseGenerator.Channel - 1);
							UTEST_EQUAL("Right note number", Event.MidiMessage.GetStdData1(), PulseGenerator.NoteNumber);
							UTEST_EQUAL("Right velocity", Event.MidiMessage.GetStdData2(), PulseGenerator.Velocity);

							++NumNotesReceived;
						}
						else if (Event.MidiMessage.IsNoteOff())
						{
							GotNoteOff = true;

							UTEST_EQUAL("Right track", Event.TrackIndex, PulseGenerator.Track);
							UTEST_EQUAL("Right channel", Event.MidiMessage.GetStdChannel(), PulseGenerator.Channel - 1);
							UTEST_EQUAL("Right note number", Event.MidiMessage.GetStdData1(), PulseGenerator.NoteNumber);
						}
						else
						{
							UTEST_TRUE("Unexpected event", false);
						}
					}

					UTEST_TRUE("Got note on", GotNoteOn);

					if (ShouldGetNoteOff)
					{
						UTEST_TRUE("Got note off", GotNoteOff);
					}
					else
					{
						UTEST_FALSE("Did not get note off", GotNoteOff);
					}

					NextPulse = Clock->GetSongMapEvaluator().IncrementTimestampByInterval(NextPulse, Interval);
				}

				// we can prepare the clock for the next block...
				Clock->PrepareBlock();
			}
			
			UTEST_TRUE("Got all the notes at the right time", NumNotesReceived >= NotesUntilWeAreSatisfiedThisWorks);
		}

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FMidiPulseGeneratorSeekTest,
	"Harmonix.Midi.Ops.PulseGenerator.Seek",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	bool FMidiPulseGeneratorSeekTest::RunTest(const FString&)
	{
		FPulseGenerator PulseGenerator;
		
		Metasound::FOperatorSettings OperatorSettings{ 48000, 100 };

		constexpr float Tempo = 123;
		const FTimeSignature TimeSignature(4, 4);
		const auto Clock = MakeShared<HarmonixMetasound::FMidiClock>(OperatorSettings);
		Clock->AttachToSongMapEvaluator(MakeShared<FSongMaps>(Tempo, TimeSignature.Numerator, TimeSignature.Denominator));

		// Advance forward a few pulses, then seek back and ensure we keep getting notes
		{
			constexpr int32 PulsesToDo = 10;
			int32 NumPulsesReceived = 0;
			int32 NumPulseOffReceived = 0;

			Clock->SeekTo(0,0,0);
			Clock->SetTransportState(0, HarmonixMetasound::EMusicPlayerTransportState::Playing);
			const FMusicTimeInterval Interval = PulseGenerator.GetInterval();
			FMusicTimestamp NextPulse{ 1, 1 };
			NextPulse = Clock->GetSongMapEvaluator().IncrementTimestampByOffset(NextPulse, Interval);

			FMusicTimestamp EndTimestamp{ NextPulse };
			for (int i = 0; i < PulsesToDo; ++i)
			{
				EndTimestamp = Clock->GetSongMapEvaluator().IncrementTimestampByInterval(EndTimestamp, Interval);
			}
			
			while (Clock->GetMusicTimestampAtBlockEnd() < EndTimestamp)
			{
				// Advance the clock, which will advance the play cursor in the pulse generator
				Clock->Advance(0, OperatorSettings.GetNumFramesPerBlock());

				// Process
				TArray<FPulseGenerator::FPulseInfo> PulsesThisBlock;
				TArray<FPulseGenerator::FPulseInfo> PulseOffThisBlock;
				PulseGenerator.Process(*Clock,
					[&PulsesThisBlock](const FPulseGenerator::FPulseInfo& Pulse)
					{
						PulsesThisBlock.Add(Pulse);
					},
					[&PulseOffThisBlock](const FPulseGenerator::FPulseInfo& Pulse)
					{
						PulseOffThisBlock.Add(Pulse);
					});
				NumPulsesReceived += PulsesThisBlock.Num();
				NumPulseOffReceived += PulseOffThisBlock.Num();
				
				// If this is a block where we should get a pulse, check that we got it
				if (Clock->GetLastProcessedMidiTick() >= Clock->GetSongMapEvaluator().MusicTimestampToTick(NextPulse))
				{
					UTEST_EQUAL("Got the right number of pulses", PulsesThisBlock.Num(), 1);

					NextPulse = Clock->GetSongMapEvaluator().IncrementTimestampByInterval(NextPulse, Interval);
				}

				// we can prepare the clock for the next block...
				Clock->PrepareBlock();
			}
			
			UTEST_TRUE("Before seek: Got all the pulses at the right time", NumPulsesReceived >= PulsesToDo);
			UTEST_TRUE("Before seek: Got all the \"pulse-off\" at the right time", NumPulseOffReceived >= PulsesToDo);

			// Seek and reset the next pulse
			Clock->SeekTo(0, 0, 0);
			NumPulsesReceived = 0;
			NextPulse = { 1, 1 };
			NextPulse = Clock->GetSongMapEvaluator().IncrementTimestampByOffset(NextPulse, Interval);

			while (Clock->GetMusicTimestampAtBlockEnd() < EndTimestamp)
			{
				// Advance the clock, which will advance the play cursor in the pulse generator
				Clock->Advance(0, OperatorSettings.GetNumFramesPerBlock());

				// Process
				TArray<FPulseGenerator::FPulseInfo> PulsesThisBlock;
				TArray<FPulseGenerator::FPulseInfo> PulseOffThisBlock;
				PulseGenerator.Process(*Clock,
					[&PulsesThisBlock](const FPulseGenerator::FPulseInfo& Pulse)
					{
						PulsesThisBlock.Add(Pulse);
					},
					[&PulseOffThisBlock](const FPulseGenerator::FPulseInfo& Pulse)
					{
						PulseOffThisBlock.Add(Pulse);
					});
				
				NumPulsesReceived += PulsesThisBlock.Num();
				NumPulseOffReceived += PulseOffThisBlock.Num();
				
				// If this is a block where we should get a pulse, check that we got it
				if (Clock->GetLastProcessedMidiTick() >= Clock->GetSongMapEvaluator().MusicTimestampToTick(NextPulse))
				{
					UTEST_EQUAL("Got the right number of pulses", PulsesThisBlock.Num(), 1);

					NextPulse = Clock->GetSongMapEvaluator().IncrementTimestampByInterval(NextPulse, Interval);
				}

				// we can prepare the clock for the next block...
				Clock->PrepareBlock();
			}
			
			UTEST_TRUE("After seek: Got all the notes at the right time", NumPulsesReceived >= PulsesToDo);
			UTEST_TRUE("After seek: Gott all the \"pulse off\" at the right time", NumPulseOffReceived >= PulsesToDo);
		}

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FPulseGeneratorSongPositionGridTest,
		"Harmonix.Midi.Ops.PulseGenerator.SongPositionGrid",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	bool FPulseGeneratorSongPositionGridTest::RunTest(const FString&)
	{
		// Bar 1 is 4/4, bar 2 is 3/4, and bar 3 on beat 7 is 4/4 again, so bar 4 starts on beat 11.
		FSongMaps Maps(120.0f, 4, 4);
		Maps.AddTimeSignatureAtBarIncludingCountIn(1, 3, 4);
		Maps.AddTimeSignatureAtBarIncludingCountIn(2, 4, 4);
		const float BeatTicks = static_cast<float>(Maps.GetTicksPerQuarterNote());
		const FMusicTimeInterval ThreeBeats(EMidiClockSubdivisionQuantization::Beat, EMidiClockSubdivisionQuantization::Beat, 3, 0);
		const FMusicTimeInterval OffsetBeats(EMidiClockSubdivisionQuantization::Beat, EMidiClockSubdivisionQuantization::EighthNote, 1, 1);
		constexpr float Tolerance = 0.01f;

		auto AtOrAfter = [&Maps, BeatTicks](const FMusicTimeInterval& Interval, float Beat)
		{
			return Maps.MusicTimestampToTick(MusicSubdivisionGrid::FirstGridPositionAtOrAfter(Maps, Interval, FMath::RoundToInt32(Beat * BeatTicks)).GetValue()) / BeatTicks;
		};

		UTEST_EQUAL_TOLERANCE("Counts from the last time signature change, not the bar it lands in", AtOrAfter(ThreeBeats, 11.5f), 13.0f, Tolerance);
		UTEST_EQUAL_TOLERANCE("Keeps a position on the grid", AtOrAfter(ThreeBeats, 10.0f), 10.0f, Tolerance);
		UTEST_EQUAL_TOLERANCE("Keeps the offset", AtOrAfter(OffsetBeats, 8.6f), 9.5f, Tolerance);
		UTEST_EQUAL_TOLERANCE("Keeps the grid through a mid-bar position", AtOrAfter(ThreeBeats, 8.5f), 10.0f, Tolerance);
		UTEST_EQUAL_TOLERANCE("Starts the grid at a time signature change", AtOrAfter(ThreeBeats, 7.0f), 7.0f, Tolerance);

		// One beat before each bar line, so beat 6 before the bar at beat 7, not 4 beats on from beat 3 in the 4/4 bar.
		const FMusicTimeInterval BeatBeforeBar(EMidiClockSubdivisionQuantization::Bar, EMidiClockSubdivisionQuantization::Beat, 1, -1);
		UTEST_EQUAL_TOLERANCE("A negative offset keeps the interval of the meter it is in", AtOrAfter(BeatBeforeBar, 5.0f), 6.0f, Tolerance);

		const FMusicTimeInterval NoInterval(EMidiClockSubdivisionQuantization::None, EMidiClockSubdivisionQuantization::Beat, 1, 0);
		UTEST_FALSE("No grid for an interval with no length", MusicSubdivisionGrid::FirstGridPositionAtOrAfter(Maps, NoInterval, 0).IsSet());

		// Long enough that a tolerance scaled by the interval would reach back over a whole tick.
		const FSongMaps FourFourMaps(120.0f, 4, 4);
		const FMusicTimeInterval FourBars(EMidiClockSubdivisionQuantization::Bar, EMidiClockSubdivisionQuantization::Beat, 4, 0);
		UTEST_EQUAL_TOLERANCE("A long interval doesn't return a pulse before the tick",
			FourFourMaps.MusicTimestampToTick(MusicSubdivisionGrid::FirstGridPositionAtOrAfter(FourFourMaps, FourBars, 1).GetValue()) / BeatTicks, 16.0f, Tolerance);

		// The longest interval and offset the multipliers allow, in the longest bar the editor allows.
		const FSongMaps LongestBarMaps(120.0f, 99, 1);
		const FMusicTimeInterval LongestBars(EMidiClockSubdivisionQuantization::Bar, EMidiClockSubdivisionQuantization::Bar, 255, -128);
		const float LongestBarTicks = static_cast<float>(LongestBarMaps.SubdivisionToMidiTicks(EMidiClockSubdivisionQuantization::Bar, 0));
		UTEST_EQUAL_TOLERANCE("The longest interval and offset don't overflow, landing 255 bars on from 128 bars before the song",
			LongestBarMaps.MusicTimestampToTick(MusicSubdivisionGrid::FirstGridPositionAtOrAfter(LongestBarMaps, LongestBars, 1).GetValue()) / LongestBarTicks, 127.0f, Tolerance);

		Maps.EmptyBarMap();
		UTEST_FALSE("No grid without a bar map", MusicSubdivisionGrid::FirstGridPositionAtOrAfter(Maps, ThreeBeats, 0).IsSet());
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FPulseGeneratorNegativeOffsetAcrossDenominatorsTest,
		"Harmonix.Midi.Ops.PulseGenerator.NegativeOffsetAcrossDenominators",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	bool FPulseGeneratorNegativeOffsetAcrossDenominatorsTest::RunTest(const FString&)
	{
		// Bar 1 is 4/4, bar 2 on beat 4 is 6/8, three beats long, and bar 3 on beat 7 is 4/4 again. Beats are quarter notes.
		FSongMaps Maps(120.0f, 4, 4);
		Maps.AddTimeSignatureAtBarIncludingCountIn(1, 6, 8);
		Maps.AddTimeSignatureAtBarIncludingCountIn(2, 4, 4);
		const float BeatTicks = static_cast<float>(Maps.GetTicksPerQuarterNote());
		const FMusicTimeInterval BeatBeforeBar(EMidiClockSubdivisionQuantization::Bar, EMidiClockSubdivisionQuantization::Beat, 1, -1);
		constexpr float Tolerance = 0.01f;

		auto AtOrAfter = [&Maps, &BeatBeforeBar, BeatTicks](float Beat)
		{
			return Maps.MusicTimestampToTick(MusicSubdivisionGrid::FirstGridPositionAtOrAfter(Maps, BeatBeforeBar, FMath::RoundToInt32(Beat * BeatTicks)).GetValue()) / BeatTicks;
		};

		UTEST_EQUAL_TOLERANCE("Shifts back by an eighth in 6/8, not a quarter from the 4/4 before it", AtOrAfter(5.0f), 6.5f, Tolerance);
		UTEST_EQUAL_TOLERANCE("Shifts back by a quarter in 4/4, not an eighth from the 6/8 before it", AtOrAfter(8.0f), 10.0f, Tolerance);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FPulseGeneratorRepeatedMeterTest,
		"Harmonix.Midi.Ops.PulseGenerator.RepeatedMeter",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	bool FPulseGeneratorRepeatedMeterTest::RunTest(const FString&)
	{
		// 4/4 restated at bar 2, which starts on beat 4, off the 3-beat grid that playing from bar 1 puts on beats 0, 3, 6 and 9.
		FSongMaps Maps(120.0f, 4, 4);
		Maps.AddTimeSignatureAtBarIncludingCountIn(1, 4, 4);
		const int32 BeatTicks = Maps.GetTicksPerQuarterNote();
		UTEST_EQUAL("The restated 4/4 is kept as a point", Maps.GetTimeSignaturePointIndexAtTick(BeatTicks * 4), 1);

		const FMusicTimeInterval ThreeBeats(EMidiClockSubdivisionQuantization::Beat, EMidiClockSubdivisionQuantization::Beat, 3, 0);
		auto AtOrAfter = [&Maps, &ThreeBeats, BeatTicks](int32 Tick)
		{
			return Maps.MusicTimestampToTick(MusicSubdivisionGrid::FirstGridPositionAtOrAfter(Maps, ThreeBeats, Tick).GetValue()) / static_cast<float>(BeatTicks);
		};
		constexpr float Tolerance = 0.01f;

		UTEST_EQUAL_TOLERANCE("Keeps a position on the bar 1 grid", AtOrAfter(BeatTicks * 9), 9.0f, Tolerance);
		UTEST_EQUAL_TOLERANCE("Moves a mid-bar position to the bar 1 grid", AtOrAfter(BeatTicks * 17 / 2), 9.0f, Tolerance);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FPulseGeneratorMidBeatLoopTest,
		"Harmonix.Midi.Ops.PulseGenerator.MidBeatLoop",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	bool FPulseGeneratorMidBeatLoopTest::RunTest(const FString&)
	{
		Metasound::FOperatorSettings OperatorSettings{ 48000, 100 };
		const auto Clock = MakeShared<HarmonixMetasound::FMidiClock, ESPMode::NotThreadSafe>(OperatorSettings);
		Clock->AttachToSongMapEvaluator(MakeShared<FSongMaps>(120.0f, 4, 4));

		// From halfway through beat 2 to the end of bar 1.
		const int32 BeatTicks = Clock->GetSongMapEvaluator().GetTicksPerQuarterNote();
		const int32 LoopStartTick = BeatTicks * 3 / 2;
		Clock->SetupPersistentLoop(LoopStartTick, BeatTicks * 5 / 2);
		Clock->SeekTo(0, 0, 0);
		Clock->SetTransportState(0, HarmonixMetasound::EMusicPlayerTransportState::Playing);

		FPulseGenerator PulseGenerator;
		TArray<int32> PulseTicks;

		// Two and a half seconds at 120 bpm, which loops the two and a half beat loop more than once.
		constexpr int32 NumBlocks = 1200;
		for (int32 BlockIndex = 0; BlockIndex < NumBlocks; ++BlockIndex)
		{
			Clock->PrepareBlock();
			Clock->Advance(0, OperatorSettings.GetNumFramesPerBlock());
			PulseGenerator.Process(*Clock,
				[&PulseTicks](const FPulseGenerator::FPulseInfo& Pulse) { PulseTicks.Add(Pulse.Tick); },
				[](const FPulseGenerator::FPulseInfo&) {});
		}

		// Within a tick, as a pulse's tick is truncated from a musical time.
		auto IsNear = [](int32 Tick, int32 Target) { return FMath::Abs(Tick - Target) <= 1; };
		auto IsOffBeat = [BeatTicks, &IsNear](int32 Tick) { return !IsNear(Tick, FMath::RoundToInt32(static_cast<float>(Tick) / BeatTicks) * BeatTicks); };

		UTEST_TRUE("The grid pulses after the loop", PulseTicks.Num() > 4);
		UTEST_FALSE("Every pulse is on a beat, not on the mid-beat loop start", PulseTicks.ContainsByPredicate(IsOffBeat));
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FPulseGeneratorLoopEndsPulseTest,
		"Harmonix.Midi.Ops.PulseGenerator.LoopEndsPulse",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	bool FPulseGeneratorLoopEndsPulseTest::RunTest(const FString&)
	{
		Metasound::FOperatorSettings OperatorSettings{ 48000, 100 };
		const auto Clock = MakeShared<HarmonixMetasound::FMidiClock, ESPMode::NotThreadSafe>(OperatorSettings);
		Clock->AttachToSongMapEvaluator(MakeShared<FSongMaps>(120.0f, 4, 4));

		// A half beat loop between beat lines, entered while the pulse from the beat before it is on.
		const int32 BeatTicks = Clock->GetSongMapEvaluator().GetTicksPerQuarterNote();
		Clock->SetupPersistentLoop(BeatTicks * 5 / 4, BeatTicks / 2);
		Clock->SeekTo(0, 0, 0);
		Clock->SetTransportState(0, HarmonixMetasound::EMusicPlayerTransportState::Playing);

		FPulseGenerator PulseGenerator;
		int32 NumPulsesOn = 0;
		int32 NumPulsesOff = 0;

		constexpr int32 NumBlocks = 1200;
		for (int32 BlockIndex = 0; BlockIndex < NumBlocks; ++BlockIndex)
		{
			Clock->PrepareBlock();
			Clock->Advance(0, OperatorSettings.GetNumFramesPerBlock());
			PulseGenerator.Process(*Clock,
				[&NumPulsesOn](const FPulseGenerator::FPulseInfo&) { ++NumPulsesOn; },
				[&NumPulsesOff](const FPulseGenerator::FPulseInfo&) { ++NumPulsesOff; });
		}

		UTEST_TRUE("The grid pulses before the loop", NumPulsesOn > 0);
		UTEST_EQUAL("Every pulse on ends, though the loop never reaches the grid", NumPulsesOff, NumPulsesOn);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FPulseGeneratorClampsMultipliersTest,
		"Harmonix.Midi.Ops.PulseGenerator.ClampsMultipliers",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	bool FPulseGeneratorClampsMultipliersTest::RunTest(const FString&)
	{
		FPulseGenerator PulseGenerator;
		PulseGenerator.SetInterval({ EMidiClockSubdivisionQuantization::Beat, EMidiClockSubdivisionQuantization::Beat, -2, -1 });
		UTEST_EQUAL("A negative interval multiplier is raised to 1", PulseGenerator.GetInterval().IntervalMultiplier, 1);
		UTEST_EQUAL("A negative offset multiplier in range is kept", PulseGenerator.GetInterval().OffsetMultiplier, -1);

		PulseGenerator.SetInterval({ EMidiClockSubdivisionQuantization::Beat, EMidiClockSubdivisionQuantization::Beat, 1000, 1000 });
		UTEST_EQUAL("A large interval multiplier is lowered to 255", PulseGenerator.GetInterval().IntervalMultiplier, 255);
		UTEST_EQUAL("A large offset multiplier is lowered to 127", PulseGenerator.GetInterval().OffsetMultiplier, 127);

		PulseGenerator.SetInterval({ EMidiClockSubdivisionQuantization::Beat, EMidiClockSubdivisionQuantization::Beat, 1, -1000 });
		UTEST_EQUAL("A large negative offset multiplier is raised to -128", PulseGenerator.GetInterval().OffsetMultiplier, -128);
		return true;
	}
}

#endif