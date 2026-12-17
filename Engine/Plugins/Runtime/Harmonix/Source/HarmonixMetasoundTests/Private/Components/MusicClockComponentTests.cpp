// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Delegates/Delegate.h"
#include "FrameBasedMusicMap.h"
#include "HarmonixMetasound/Components/MusicClockComponent.h"
#include "HarmonixMetasound/MusicSource/MusicSourceSettings.h"
#include "HarmonixMetasound/Subsystems/MidiClockUpdateSubsystem.h"
#include "HarmonixMidi/MusicTimeInterval.h"
#include "HarmonixMidi/MidiFile.h"
#include "Tests/AutomationEditorCommon.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace HarmonixMetasound::MidiStream::Tests
{
	class FWaitUntilFireLatentCommand : public IAutomationLatentCommand
	{
	public:
		FWaitUntilFireLatentCommand(TSharedRef<std::atomic<bool>, ESPMode::ThreadSafe> InFlag, float InTimeoutSeconds, TOptional<FSimpleDelegate> InDelegate)
			: Delegate(InDelegate)
			, Flag(MoveTemp(InFlag))
			, StartTimeSeconds(FPlatformTime::Seconds())
			, TimeoutSeconds(InTimeoutSeconds)
		{
		}

		virtual bool Update() override
		{
			bool bDone = false;

			// Fired
			if (Flag->load(std::memory_order_acquire))
			{
				bDone = true;
			}

			// Timeout
			if ((FPlatformTime::Seconds() - StartTimeSeconds) > TimeoutSeconds)
			{
				bDone = true;
			}

			if(bDone && Delegate.IsSet())
			{
				Delegate.GetValue().ExecuteIfBound();
			}

			return bDone;
		}

	private:
		TOptional<FSimpleDelegate> Delegate;
		TSharedRef<std::atomic<bool>, ESPMode::ThreadSafe> Flag;
		double StartTimeSeconds = 0.0;
		float TimeoutSeconds = 0.0f;
	};

	class FMusicClockTestHelper
	{
	public:
		FMusicClockTestHelper(FAutomationTestBase* InAutomationTestBase)
			: AutomationTestBase(InAutomationTestBase)
		{

		}

		void CreateMusicClock(bool bStart = true)
		{
			if(!AutomationTestBase)
			{
				return;
			}

			World = FAutomationEditorCommonUtils::CreateNewMap();
			AutomationTestBase->TestNotNull("World created", World.Get());

			Owner = World->SpawnActor<AActor>();
			AutomationTestBase->TestNotNull("Owner actor spawned", Owner.Get());

			bool bPersistAcrossLevelTransitions = false;
			UMidiFile* TempoMap = nullptr;
			MusicClockComponent = UMusicClockComponent::CreateWallClockDrivenMusicClock(World, TempoMap, bStart, bPersistAcrossLevelTransitions);
		}

		void StartSubdivisionTrigger(const FMusicTimeInterval& Interval)
		{
			if (!MusicClockComponent || !AutomationTestBase)
			{
				return;
			}

			// The first grid position after now, on the song's grid.
			const ISongMapEvaluator& SongMaps = MusicClockComponent->GetSongMaps();
			const int32 NowTick = FMath::FloorToInt32(SongMaps.MusicTimestampToTick(GetCurrentTimestamp()));
			ExpectedTime = MusicSubdivisionGrid::FirstGridPositionAtOrAfter(SongMaps, Interval, NowTick + 1).GetValue();

			const bool bRepeating = false;
			const FMusicSubdivisionTriggerHandle Handle = MusicClockComponent->AddSubdivisionTrigger(Interval, Timebase, bRepeating, MakeOnTriggered());
			AutomationTestBase->TestTrue("Valid trigger handle", Handle.IsValid());
		}

		void StartTimestampTrigger(const FMusicTimestamp& Timestamp)
		{
			if (!MusicClockComponent || !AutomationTestBase)
			{
				return;
			}

			ExpectedTime = Timestamp;

			const bool bTriggerDuringSeek = false;
			const bool bRepeating = false;
			const FMusicTimestampTriggerHandle Handle = MusicClockComponent->AddTimestampTrigger(Timestamp, Timebase, EMidiClockSubdivisionQuantization::None, bTriggerDuringSeek, bRepeating, MakeOnTriggered());
			AutomationTestBase->TestTrue("Valid trigger handle", Handle.IsValid());
		}

		FMusicSubdivisionTriggerHandle AddBeatTrigger()
		{
			FMusicTimeInterval Interval;
			Interval.Interval = EMidiClockSubdivisionQuantization::Beat;
			const bool bRepeating = false;
			return MusicClockComponent ? MusicClockComponent->AddSubdivisionTrigger(Interval, Timebase, bRepeating, MakeOnTriggered()) : FMusicSubdivisionTriggerHandle();
		}

		UMusicClockComponent* GetMusicClockComponent() const
		{
			return MusicClockComponent;
		}

		FMusicTimestamp GetExpectedTime() const
		{
			return ExpectedTime;
		}

		FMusicTimestamp GetCurrentTimestamp() const
		{
			if (MusicClockComponent)
			{
				if (const TOptional<FMidiSongPos>& SongPos = MusicClockComponent->TryGetSongPos(Timebase))
				{
					return SongPos->Timestamp;
				}
			}
			return {};
		}

		FTimeSignature GetTimeSignature() const
		{
			return TimeSignature;
		}

		// Runs Start once the clock is past the song's first downbeat, which is on every subdivision grid, so a trigger added
		// there waits for a position of its own rather than firing as the song starts.
		void WhenClockIsPastSongStart(TFunction<void()> Start)
		{
			if (!AutomationTestBase)
			{
				return;
			}

			// Timed from the first update, since earlier commands may run for a while before this one starts.
			AutomationTestBase->AddCommand(new FFunctionLatentCommand([this, Start = MoveTemp(Start), StartTimeSeconds = TOptional<double>()]() mutable
			{
				const TOptional<FMidiSongPos>* SongPos = MusicClockComponent ? &MusicClockComponent->TryGetSongPos(Timebase) : nullptr;
				if (SongPos && SongPos->IsSet() && FMusicTimestamp{ 1, 1.0f } < (*SongPos)->Timestamp)
				{
					Start();
					return true;
				}

				const double NowSeconds = FPlatformTime::Seconds();
				if (!StartTimeSeconds)
				{
					StartTimeSeconds = NowSeconds;
				}
				if (NowSeconds - *StartTimeSeconds > TimeoutInSeconds)
				{
					AutomationTestBase->AddError(TEXT("The clock never passed the start of the song."));
					return true;
				}
				return false;
			}));
		}

		void WaitForTrigger(TOptional<FSimpleDelegate> OnFinished)
		{
			if (!AutomationTestBase)
			{
				return;
			}

			AutomationTestBase->AddCommand(new FWaitUntilFireLatentCommand(bTriggered, TimeoutInSeconds, OnFinished));
		}

		bool WasFired() const
		{
			return bTriggered->load(std::memory_order_acquire);
		}

		void TestFiredAtExpectedTime() const
		{
			const FMusicTimestamp CurrentTime = GetCurrentTimestamp();
			AutomationTestBase->TestTrue("Trigger callback was called", WasFired());
			AutomationTestBase->TestTrue("Trigger fired at the correct time", CurrentTime.Bar == ExpectedTime.Bar && FMath::IsNearlyEqual(CurrentTime.Beat, ExpectedTime.Beat, 0.5f));
		}

		int32 TimeoutInSeconds = 60;

	private:
		FOnMusicTriggerNative MakeOnTriggered()
		{
			return FOnMusicTriggerNative::CreateLambda([Triggered = bTriggered](const FMidiSongPos&)
			{
				Triggered->store(true, std::memory_order_release);
			});
		}

		ECalibratedMusicTimebase Timebase = ECalibratedMusicTimebase::RawAudioRenderTime;
		FTimeSignature TimeSignature;
		FMusicTimestamp ExpectedTime;

		TObjectPtr<UWorld> World = nullptr;
		TObjectPtr<AActor> Owner = nullptr;
		TObjectPtr<UMusicClockComponent> MusicClockComponent = nullptr;
		FAutomationTestBase* AutomationTestBase = nullptr;

		TSharedRef<std::atomic<bool>, ESPMode::ThreadSafe> bTriggered = MakeShared<std::atomic<bool>, ESPMode::ThreadSafe>(false);
	};

	bool RunSubdivisionTriggerTest(FAutomationTestBase& Test, const FMusicTimeInterval& Interval)
	{
		TSharedRef<FMusicClockTestHelper> TestHelper = MakeShared<FMusicClockTestHelper>(&Test);
		TestHelper->CreateMusicClock();
		TestHelper->WhenClockIsPastSongStart([TestHelper, Interval]()
		{
			TestHelper->StartSubdivisionTrigger(Interval);
			TestHelper->WaitForTrigger(FSimpleDelegate::CreateLambda([TestHelper]()
			{
				TestHelper->TestFiredAtExpectedTime();
			}));
		});

		// Latent command, test is not over.
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMusicClockSubdivisionTriggerBeatTest, "Harmonix.Metasound.Components.MusicClockComponent.Triggers.SubdivisionBeat", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	bool FMusicClockSubdivisionTriggerBeatTest::RunTest(const FString&)
	{
		FMusicTimeInterval Interval;
		Interval.Interval = EMidiClockSubdivisionQuantization::Beat;
		Interval.IntervalMultiplier = 25;
		return RunSubdivisionTriggerTest(*this, Interval);
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMusicClockSubdivisionTriggerBarTest, "Harmonix.Metasound.Components.MusicClockComponent.Triggers.SubdivisionBar", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	bool FMusicClockSubdivisionTriggerBarTest::RunTest(const FString&)
	{
		FMusicTimeInterval Interval;
		Interval.Interval = EMidiClockSubdivisionQuantization::Bar;
		Interval.IntervalMultiplier = 10;
		return RunSubdivisionTriggerTest(*this, Interval);
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMusicClockSubdivisionTriggerNoteTest, "Harmonix.Metasound.Components.MusicClockComponent.Triggers.SubdivisionNote", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	bool FMusicClockSubdivisionTriggerNoteTest::RunTest(const FString&)
	{
		FMusicTimeInterval Interval;
		Interval.Interval = EMidiClockSubdivisionQuantization::DottedEighthNote;
		Interval.IntervalMultiplier = 25;
		return RunSubdivisionTriggerTest(*this, Interval);
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMusicClockSubdivisionTriggerOffsetTest, "Harmonix.Metasound.Components.MusicClockComponent.Triggers.SubdivisionOffsets", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	bool FMusicClockSubdivisionTriggerOffsetTest::RunTest(const FString&)
	{
		FMusicTimeInterval Interval;
		Interval.Interval = EMidiClockSubdivisionQuantization::Bar;
		Interval.IntervalMultiplier = 5;
		Interval.Offset = EMidiClockSubdivisionQuantization::Beat;
		Interval.OffsetMultiplier = 3;
		return RunSubdivisionTriggerTest(*this, Interval);
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMusicClockTimestampTriggerTest, "Harmonix.Metasound.Components.MusicClockComponent.Triggers.Timestamp", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	bool FMusicClockTimestampTriggerTest::RunTest(const FString&)
	{
		TSharedRef<FMusicClockTestHelper> TestHelper = MakeShared<FMusicClockTestHelper>(this);
		TestHelper->CreateMusicClock();
		TestHelper->WhenClockIsPastSongStart([TestHelper]()
		{
			FMusicTimestamp Timestamp = TestHelper->GetCurrentTimestamp();
			Timestamp.IncrementByBeats(6.0f, TestHelper->GetTimeSignature());
			TestHelper->StartTimestampTrigger(Timestamp);
			TestHelper->WaitForTrigger(FSimpleDelegate::CreateLambda([TestHelper]()
			{
				TestHelper->TestFiredAtExpectedTime();
			}));
		});

		// Latent command, test is not over.
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMusicClockTriggerOutlastsReconnectTest, "Harmonix.Metasound.Components.MusicClockComponent.Triggers.OutlastsReconnect", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	bool FMusicClockTriggerOutlastsReconnectTest::RunTest(const FString&)
	{
		TSharedRef<FMusicClockTestHelper> TestHelper = MakeShared<FMusicClockTestHelper>(this);
		const bool bStart = false;
		TestHelper->CreateMusicClock(bStart);
		UMusicClockComponent* MusicClock = TestHelper->GetMusicClockComponent();
		UTEST_NOT_NULL("Music clock created", MusicClock);

		// Start and Stop land in one frame, so the trigger can't fire before the clock disconnects.
		MusicClock->Start();
		UTEST_TRUE("Valid trigger handle", TestHelper->AddBeatTrigger().IsValid());
		MusicClock->Stop();
		UTEST_FALSE("Stopping disconnects the music source", MusicClock->HasMusicSource());

		FMusicTimeInterval Beat;
		Beat.Interval = EMidiClockSubdivisionQuantization::Beat;
		const bool bRepeating = false;
		const FMusicSubdivisionTriggerHandle DisconnectedHandle = MusicClock->AddSubdivisionTrigger(Beat, ECalibratedMusicTimebase::AudioRenderTime, bRepeating, FOnMusicTriggerNative::CreateLambda([](const FMidiSongPos&) {}));
		UTEST_TRUE("Valid trigger handle while disconnected", DisconnectedHandle.IsValid());
		MusicClock->Start();

		TestHelper->WaitForTrigger(FSimpleDelegate::CreateLambda([this, TestHelper]()
		{
			TestTrue("Trigger added before stopping fired after reconnecting", TestHelper->WasFired());
		}));

		// Latent command, test is not over.
		return true;
	}

	// Completes once IsDone returns true, or fails the test after TimeoutSeconds of waiting.
	TFunction<bool()> MakeWaitUntil(FAutomationTestBase& Test, TFunction<bool()> IsDone, const TCHAR* Description, double TimeoutSeconds = 60.0)
	{
		// Timed from the first update, since earlier commands may run for a while before this one starts.
		return [&Test, IsDone = MoveTemp(IsDone), Description, TimeoutSeconds, StartTimeSeconds = TOptional<double>()]() mutable
		{
			if (IsDone())
			{
				return true;
			}

			const double NowSeconds = FPlatformTime::Seconds();
			if (!StartTimeSeconds)
			{
				StartTimeSeconds = NowSeconds;
			}
			if (NowSeconds - *StartTimeSeconds > TimeoutSeconds)
			{
				Test.AddError(FString::Printf(TEXT("Timed out waiting %s."), Description));
				return true;
			}
			return false;
		};
	}

	TFunction<bool()> MakeWaitUntilRunning(FAutomationTestBase& Test, const TStrongObjectPtr<UMusicClockComponent>& Clock, const TCHAR* Description)
	{
		return MakeWaitUntil(Test, [Clock]() { return Clock->GetState() == EMusicClockState::Running; }, Description);
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMusicClockExternalSourceTest, "Harmonix.Metasound.Components.MusicClockComponent.ExternalSource.OutlastsStop", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	bool FMusicClockExternalSourceTest::RunTest(const FString&)
	{
		UWorld* World = FAutomationEditorCommonUtils::CreateNewMap();
		UTEST_NOT_NULL("World created", World);

		// The test owns the clock and the source, so it keeps both alive across the latent commands.
		const bool bStart = false;
		const bool bPersistAcrossLevelTransition = false;
		const TStrongObjectPtr<UMusicClockComponent> Clock(UMusicClockComponent::CreateWallClockDrivenMusicClock(World, nullptr, bStart, bPersistAcrossLevelTransition));
		UTEST_TRUE("Music clock created", Clock.IsValid());

		const TStrongObjectPtr<UObject> Source(FManualMusicSourceSettings().CreateSource(World).GetObject());
		UTEST_TRUE("Source created", Source.IsValid());

		Clock->SetMusicSource(TScriptInterface<IMusicSource>(Source.Get()), ECalibratedMusicTimebase::ExperiencedTime);
		// Not UTEST, which would return before the commands that untrack the source are queued.
		TestTrue("The clock observes the assigned source", Clock->GetMusicSource().GetObject() == Source.Get());

		Clock->Start();

		AddCommand(new FFunctionLatentCommand(MakeWaitUntilRunning(*this, Clock, TEXT("for the clock to run after the first start"))));

		AddCommand(new FFunctionLatentCommand([this, Clock, Source]()
		{
			Clock->SetMusicSource(TScriptInterface<IMusicSource>(Source.Get()), ECalibratedMusicTimebase::ExperiencedTime);
			TestTrue("Assigning the same source again keeps the clock running", Clock->GetState() == EMusicClockState::Running);

			Clock->Stop();
			TestTrue("Stopping reports Stopped at once", Clock->GetState() == EMusicClockState::Stopped);
			TestTrue("Stopping keeps the external source", Clock->GetMusicSource().GetObject() == Source.Get());
			TestFalse("A stopped clock has no raw position", Clock->TryGetSongPos(ECalibratedMusicTimebase::RawAudioRenderTime).IsSet());
			return true;
		}));

		// The source only applies Stop when the update subsystem ticks it, so this fails if the component untracked it.
		IMusicSource* SourceInterface = CastChecked<IMusicSource>(Source.Get());
		AddCommand(new FFunctionLatentCommand(MakeWaitUntil(*this, [Source, SourceInterface]() { return SourceInterface->IsStopped(); }, TEXT("for the source to stop"))));

		AddCommand(new FFunctionLatentCommand([Clock]()
		{
			Clock->Start();
			return true;
		}));

		AddCommand(new FFunctionLatentCommand(MakeWaitUntilRunning(*this, Clock, TEXT("for the clock to run on the same source after restarting"))));

		AddCommand(new FFunctionLatentCommand([this, Clock, Source]()
		{
			Clock->ConnectToWallClockForMidi(nullptr);
			TestTrue("Connecting replaces the external source", Clock->HasMusicSource() && Clock->GetMusicSource().GetObject() != Source.Get());
			Clock->Stop();
			TestFalse("Stopping tears down a settings-built source", Clock->HasMusicSource());

			Clock->SetMusicSource(TScriptInterface<IMusicSource>(Source.Get()), ECalibratedMusicTimebase::ExperiencedTime);
			Clock->Start();
			return true;
		}));

		AddCommand(new FFunctionLatentCommand(MakeWaitUntilRunning(*this, Clock, TEXT("for the clock to run on the reassigned source"))));

		AddCommand(new FFunctionLatentCommand([this, Clock, Source]()
		{
			Clock->SetMusicSource(TScriptInterface<IMusicSource>());
			TestFalse("Assigning null detaches the source", Clock->HasMusicSource());
			TestTrue("Detaching reports Stopped", Clock->GetState() == EMusicClockState::Stopped);
			Clock->Stop();

			UMidiClockUpdateSubsystem::StopTrackingMusicSource(Source.Get());
			return true;
		}));

		// Latent command, test is not over.
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMusicClockQuantizeDirectionTest, "Harmonix.Metasound.Components.MusicClockComponent.Quantize.NeverPassesTheInput", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	bool FMusicClockQuantizeDirectionTest::RunTest(const FString&)
	{
		using EQuantizeDirection = UFrameBasedMusicMap::EQuantizeDirection;

		constexpr int32 Grid = FrameBasedMusicMap::ETripletQuantizationTicks::EighthNoteTriplet;
		constexpr int32 TicksPerBar = MusicalTime::TicksPerQuarterNote * 4;

		auto TimeAt = [](int32 Tick) { return FMusicalTime(Tick / TicksPerBar, Tick % TicksPerBar); };
		auto TickOf = [](const FMusicalTime& Time) { return Time.Bar * TicksPerBar + Time.TickInBar; };

		UWorld* World = FAutomationEditorCommonUtils::CreateNewMap();
		UTEST_NOT_NULL("World created", World);

		// Below MusicalTime::TicksPerQuarterNote, an odd tick is half a map tick, so the input is between map ticks.
		for (int32 MapTicksPerQuarterNote : { MusicalTime::TicksPerQuarterNote, MusicalTime::TicksPerQuarterNote / 2 })
		{
			UMidiFile* TempoMap = NewObject<UMidiFile>(GetTransientPackage());
			TempoMap->GetSongMaps()->EmptyAllMaps();
			TempoMap->GetSongMaps()->Init(MapTicksPerQuarterNote);
			TempoMap->GetSongMaps()->GetTempoMap().AddTempoInfoPoint(Harmonix::Midi::Constants::BPMToMidiTempo(120.0f), 0);
			TempoMap->GetSongMaps()->GetBarMap().AddTimeSignatureAtBarIncludingCountIn(0, 4, 4);

			const UMusicClockComponent* MusicClock = UMusicClockComponent::CreateWallClockDrivenMusicClock(World, TempoMap, false, false);
			UTEST_EQUAL("Clock uses the tempo map's resolution", MusicClock->GetSongMaps().GetTicksPerQuarterNote(), MapTicksPerQuarterNote);

			for (int32 GridTick = Grid; GridTick < 300 * TicksPerBar; GridTick += Grid)
			{
				const int32 Down = TickOf(MusicClock->Quantize(TimeAt(GridTick), Grid, EQuantizeDirection::Floor));
				const int32 UpFromJustBefore = TickOf(MusicClock->Quantize(TimeAt(GridTick - 1), Grid, EQuantizeDirection::Ceiling));
				const int32 DownFromJustBefore = TickOf(MusicClock->Quantize(TimeAt(GridTick - 1), Grid, EQuantizeDirection::Floor));
				const int32 UpFromJustAfter = TickOf(MusicClock->Quantize(TimeAt(GridTick + 1), Grid, EQuantizeDirection::Ceiling));

				UTEST_EQUAL(*FString::Printf(TEXT("TPQN %d, down from grid tick %d"), MapTicksPerQuarterNote, GridTick), Down, GridTick);
				UTEST_EQUAL(*FString::Printf(TEXT("TPQN %d, up from just before grid tick %d"), MapTicksPerQuarterNote, GridTick), UpFromJustBefore, GridTick);
				UTEST_EQUAL(*FString::Printf(TEXT("TPQN %d, down from just before grid tick %d"), MapTicksPerQuarterNote, GridTick), DownFromJustBefore, GridTick - Grid);
				UTEST_EQUAL(*FString::Printf(TEXT("TPQN %d, up from just after grid tick %d"), MapTicksPerQuarterNote, GridTick), UpFromJustAfter, GridTick + Grid);
			}
		}

		return true;
	}
}

#endif
