// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HarmonixMetasound/Common.h"
#include "HarmonixMetasound/DataTypes/MidiClock.h"
#include "HarmonixMidi/MidiConstants.h"
#include "HarmonixMidi/SongMaps.h"
#include "Misc/AutomationTest.h"
#include "NodeTestGraphBuilder.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace HarmonixMetasoundTests::MidiClockOffsetNode
{
	using namespace HarmonixMetasound;
	using namespace Metasound;

	constexpr int32 Q = Harmonix::Midi::Constants::GTicksPerQuarterNoteInt;

	// Two bars of 4/4 at 120 BPM, then the given meter at 60 BPM from bar 3 (tick 8Q).
	TSharedPtr<FSongMaps> MakeSongMaps(int32 Numerator, int32 Denominator)
	{
		TSharedPtr<FSongMaps> SongMaps = MakeShared<FSongMaps>(120.0f, 4, 4);
		SongMaps->AddTimeSigChange(8 * Q, Numerator, Denominator);
		SongMaps->AddTempoChange(8 * Q, 60.0f);
		SongMaps->SetSongLengthTicks(64 * Q);
		return SongMaps;
	}

	class FTestFixture
	{
	public:
		FTestFixture(FAutomationTestBase& InTest)
			: Test(InTest)
			, Generator(Test::FNodeTestGraphBuilder::MakeSingleNodeGraph({ HarmonixNodeNamespace, "MidiClockOffsetNode", "" }, 0))
		{
			if (Generator)
			{
				ClockIn = Generator->GetInputWriteReference<FMidiClock>(CommonPinNames::Inputs::MidiClockName);
				ClockOut = Generator->GetOutputReadReference<FMidiClock>(CommonPinNames::Outputs::MidiClockName);
			}
		}

		bool IsValid() const
		{
			return Test.TestNotNull("Built the graph", Generator.Get())
				&& Test.TestTrue("Got clock input", ClockIn.IsSet()) && Test.TestTrue("Got clock output", ClockOut.IsSet());
		}

		void AttachSongMaps(const TSharedPtr<FSongMaps>& SongMaps)
		{
			(*ClockIn)->AttachToSongMapEvaluator(SongMaps);
			Render();
		}

		// The output's next tick after the source seeks to SourceTick.
		int32 GetOutputTick(int32 SourceTick, int32 OffsetBars, float OffsetBeats, float OffsetMs)
		{
			SetOffsets(OffsetBars, OffsetBeats, OffsetMs);
			// A seek to the tick the source is already on posts nothing.
			for (const int32 Tick : { 0, SourceTick })
			{
				(*ClockIn)->PrepareBlock();
				(*ClockIn)->SeekTo(0, Tick, Tick);
				Render();
			}
			return (*ClockOut)->GetNextMidiTickToProcess();
		}

		struct FPlayback
		{
			int32 MaxTickError = 0;
			TArray<MidiClockMessageTypes::FTimeSignatureChange> TimeSignatureChanges;
		};

		// Plays the source from FromTick until it reaches ToTick, expecting the output ExpectedOffsetTicks ahead.
		FPlayback Play(int32 FromTick, int32 ToTick, float OffsetBeats, int32 ExpectedOffsetTicks)
		{
			SetOffsets(0, OffsetBeats, 0.0f);
			(*ClockIn)->PrepareBlock();
			(*ClockIn)->SetTransportState(0, EMusicPlayerTransportState::Playing);
			(*ClockIn)->SeekTo(0, FromTick, FromTick);
			Render();

			FPlayback Playback;
			while ((*ClockIn)->GetNextMidiTickToProcess() < ToTick)
			{
				(*ClockIn)->PrepareBlock();
				(*ClockIn)->Advance(0, Generator->OperatorSettings.GetNumFramesPerBlock());
				Render();
				const int32 Error = (*ClockOut)->GetNextMidiTickToProcess() - (*ClockIn)->GetNextMidiTickToProcess() - ExpectedOffsetTicks;
				Playback.MaxTickError = FMath::Max(Playback.MaxTickError, FMath::Abs(Error));
				for (const FMidiClockEvent& Event : (*ClockOut)->GetMidiClockEventsInBlock())
				{
					if (const MidiClockMessageTypes::FTimeSignatureChange* Change = Event.TryGet<MidiClockMessageTypes::FTimeSignatureChange>())
					{
						Playback.TimeSignatureChanges.Add(*Change);
					}
				}
			}
			return Playback;
		}

		const ISongMapEvaluator& GetOutputSongMaps() const { return (*ClockOut)->GetSongMapEvaluator(); }

	private:
		void SetOffsets(int32 OffsetBars, float OffsetBeats, float OffsetMs)
		{
			Generator->SetInputValue(TEXT("Offset (Bars)"), OffsetBars);
			Generator->SetInputValue(TEXT("Offset (Beats)"), OffsetBeats);
			Generator->SetInputValue(TEXT("Offset (Ms)"), OffsetMs);
		}

		void Render()
		{
			FAudioBuffer Buffer(Generator->OperatorSettings);
			const TArrayView<float> BufferView = Buffer.GetOrCreateView();
			Generator->OnGenerateAudio(BufferView.GetData(), BufferView.Num());
		}

		FAutomationTestBase& Test;
		TUniquePtr<FMetasoundGenerator> Generator;
		TOptional<FMidiClockWriteRef> ClockIn;
		TOptional<FMidiClockReadRef> ClockOut;
	};

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FMidiClockOffsetNodeSharesSourceSongMapsTest,
		"Harmonix.Metasound.Nodes.MidiClockOffset.SharesSourceSongMaps",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	bool FMidiClockOffsetNodeSharesSourceSongMapsTest::RunTest(const FString&)
	{
		FTestFixture Fixture(*this);
		UTEST_TRUE("Fixture is valid", Fixture.IsValid());

		for (const FTimeSignature& Meter : { FTimeSignature(3, 4), FTimeSignature(6, 8) })
		{
			const TSharedPtr<FSongMaps> SongMaps = MakeSongMaps(Meter.Numerator, Meter.Denominator);
			Fixture.AttachSongMaps(SongMaps);
			Fixture.GetOutputTick(4 * Q, 1, 0.0f, 0.0f);

			const ISongMapEvaluator& OutputMaps = Fixture.GetOutputSongMaps();
			const FTimeSignature* OutputMeter = OutputMaps.GetTimeSignatureAtTick(9 * Q);
			UTEST_NOT_NULL("Output has a time signature in bar 3", OutputMeter);
			UTEST_EQUAL("Output meter numerator in bar 3", OutputMeter->Numerator, Meter.Numerator);
			UTEST_EQUAL("Output meter denominator in bar 3", OutputMeter->Denominator, Meter.Denominator);
			UTEST_EQUAL("Output bar 4 starts where the source's does", OutputMaps.BarIndexToTick(3), SongMaps->BarIndexToTick(3));
			UTEST_NEARLY_EQUAL("Output tempo in bar 3", OutputMaps.GetTempoAtTick(9 * Q), 60.0f, 0.01f);
			UTEST_NEARLY_EQUAL("Output ms in bar 3", OutputMaps.TickToMs(9 * Q), SongMaps->TickToMs(9 * Q), 0.01f);
		}
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FMidiClockOffsetNodeOffsetAcrossChangesTest,
		"Harmonix.Metasound.Nodes.MidiClockOffset.OffsetAcrossMeterAndTempoChanges",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	bool FMidiClockOffsetNodeOffsetAcrossChangesTest::RunTest(const FString&)
	{
		struct FCase
		{
			const TCHAR* Name;
			int32 SourceTick;
			int32 OffsetBars;
			float OffsetBeats;
			float OffsetMs;
			int32 ExpectedTick;
		};

		FTestFixture Fixture(*this);
		UTEST_TRUE("Fixture is valid", Fixture.IsValid());

		// 3/4 from 8Q: bar 4 starts at 11Q.
		Fixture.AttachSongMaps(MakeSongMaps(3, 4));
		const FCase ThreeFourCases[] =
		{
			{ TEXT("9 beats from bar 2 into 3/4"), 4 * Q, 0, 9.0f, 0.0f, 13 * Q },
			{ TEXT("-5 beats from bar 4 into 4/4"), 11 * Q, 0, -5.0f, 0.0f, 6 * Q },
			{ TEXT("2 bars from bar 2"), 4 * Q, 2, 0.0f, 0.0f, 11 * Q },
			{ TEXT("-2 bars from bar 4"), 11 * Q, -2, 0.0f, 0.0f, 4 * Q },
			{ TEXT("1 bar and 2.5 beats from bar 2"), 4 * Q, 1, 2.5f, 0.0f, 8 * Q + 5 * Q / 2 },
			{ TEXT("1 bar from bar 2 beat 4.5 is a 4/4 bar"), 7 * Q + Q / 2, 1, 0.0f, 0.0f, 11 * Q + Q / 2 },
			{ TEXT("1000 ms across the tempo change"), 7 * Q, 0, 0.0f, 1000.0f, 8 * Q + Q / 2 },
			{ TEXT("-1500 ms across the tempo change"), 9 * Q, 0, 0.0f, -1500.0f, 7 * Q },
		};
		for (const FCase& Case : ThreeFourCases)
		{
			const int32 OutputTick = Fixture.GetOutputTick(Case.SourceTick, Case.OffsetBars, Case.OffsetBeats, Case.OffsetMs);
			UTEST_NEARLY_EQUAL(Case.Name, static_cast<float>(OutputTick), static_cast<float>(Case.ExpectedTick), 1.0f);
		}

		// 6/8 from 8Q: an eighth-note beat is Q/2 and bar 4 starts at 11Q.
		Fixture.AttachSongMaps(MakeSongMaps(6, 8));
		const FCase SixEightCases[] =
		{
			{ TEXT("10 beats from bar 2 into 6/8"), 4 * Q, 0, 10.0f, 0.0f, 11 * Q },
			{ TEXT("-10 beats from bar 4 into 4/4"), 12 * Q, 0, -10.0f, 0.0f, 6 * Q },
			{ TEXT("2 bars from bar 2 into 6/8"), 4 * Q, 2, 0.0f, 0.0f, 11 * Q },
			{ TEXT("-0.5 beats from just inside 6/8"), 8 * Q + Q / 8, 0, -0.5f, 0.0f, 8 * Q - Q / 8 },
			{ TEXT("0.5 beats from just before 6/8 is half a 4/4 beat"), 8 * Q - Q / 4, 0, 0.5f, 0.0f, 8 * Q + Q / 4 },
		};
		for (const FCase& Case : SixEightCases)
		{
			const int32 OutputTick = Fixture.GetOutputTick(Case.SourceTick, Case.OffsetBars, Case.OffsetBeats, Case.OffsetMs);
			UTEST_NEARLY_EQUAL(Case.Name, static_cast<float>(OutputTick), static_cast<float>(Case.ExpectedTick), 1.0f);
		}
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FMidiClockOffsetNodePlaysThroughMeterChangeTest,
		"Harmonix.Metasound.Nodes.MidiClockOffset.PlaysThroughMeterChange",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	bool FMidiClockOffsetNodePlaysThroughMeterChangeTest::RunTest(const FString&)
	{
		// Both meters have quarter-note beats, so a beat offset is a fixed number of ticks.
		for (const float OffsetBeats : { 2.0f, -2.0f })
		{
			FTestFixture Fixture(*this);
			UTEST_TRUE("Fixture is valid", Fixture.IsValid());
			Fixture.AttachSongMaps(MakeSongMaps(3, 4));

			const FTestFixture::FPlayback Playback = Fixture.Play(4 * Q, 12 * Q, OffsetBeats, FMath::RoundToInt32(OffsetBeats * Q));
			const FString Offset = FString::Printf(TEXT("%+.0f beats: "), OffsetBeats);
			UTEST_TRUE(Offset + TEXT("output stays offset from the source"), Playback.MaxTickError <= 1);
			UTEST_EQUAL(Offset + TEXT("time signature changes"), Playback.TimeSignatureChanges.Num(), 1);
			UTEST_EQUAL(Offset + TEXT("3/4 starts at its song tick"), Playback.TimeSignatureChanges[0].Tick, 8 * Q);
			UTEST_EQUAL(Offset + TEXT("3/4 numerator"), Playback.TimeSignatureChanges[0].TimeSignature.Numerator, 3);
		}
		return true;
	}
}

#endif
