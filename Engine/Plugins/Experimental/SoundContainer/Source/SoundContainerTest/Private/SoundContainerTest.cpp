// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CQTest.h"
#include "Containers/Array.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "Internationalization/Text.h"
#include "Misc/DataValidation.h"
#include "Sound/SoundWave.h"
#include "Sound/SoundWaveProcedural.h"
#include "SoundContainer.h"
#include "StructUtils/InstancedStruct.h"
#include "StructUtils/PropertyBag.h"
#include "UObject/Package.h"
#include "UObject/SoftObjectPtr.h"
#include "UObject/UnrealType.h"

namespace UE::SoundContainer::Test
{
	namespace SoundContainerTestPrivate
	{
		USoundWave* MakeWave()
		{
			return NewObject<USoundWave>(GetTransientPackage());
		}

		FSoundContainerEntry MakeEntry(USoundWave* Wave)
		{
			FSoundContainerEntry Entry;
			Entry.SoundWave = Wave;
			return Entry;
		}

		template <typename ModeType>
		TInstancedStruct<FSoundContainerMode> MakeMode()
		{
			return TInstancedStruct<FSoundContainerMode>::Make<ModeType>();
		}

		// A consumer that reads the built-in playback values.
		FSoundContainerRules MakePlaybackRules()
		{
			return FSoundContainerRules
			{
				.ContainerDataType = FSoundContainerPlaybackData::StaticStruct(),
				.EntryDataType = FSoundContainerEntryPlaybackData::StaticStruct()
			};
		}

		// The key of a message, or of the pattern a formatted message was made from, which has none of its own: the last
		// format data, since GetHistoricFormatData lists the formats of its arguments first.
		FString GetMessageKey(const FText& Message)
		{
			TArray<FHistoricTextFormatData> FormatData;
			FTextInspector::GetHistoricFormatData(Message, FormatData);
			const FText Source = FormatData.IsEmpty() ? Message : FormatData.Last().SourceFmt.GetSourceText();
			return FTextInspector::GetKey(Source).Get(FString());
		}
	} // namespace SoundContainerTestPrivate

	TEST_CLASS_WITH_FLAGS(SoundContainerTest, "Audio.SoundContainer.Runtime",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
	{
		TEST_METHOD(TimeWindowEndFadesOutAlongTheWaveAtItsPitch)
		{
			using namespace SoundContainer;

			// A window of a 4 s wave that ends at 2 s, fading out over the 0.5 s before, played from 1 s.
			FSoundContainerEntryPlaybackData Entry;
			Entry.StopTime = 2.0f;
			Entry.DecayTime = 0.5f;
			TOptional<FWindowEndTiming> Timing = TimeWindowEnd(Entry, 4.0f, 1.0f, 1.0f);
			ASSERT_THAT(IsTrue(Timing.IsSet()));
			ASSERT_THAT(IsNear(0.5f, Timing->FadeDelaySeconds, UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(0.5f, Timing->FadeSeconds, UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(1.0f, Timing->FadeFromLevel, UE_KINDA_SMALL_NUMBER));

			// An octave up plays the wave twice as fast, so both take half the wall time.
			Timing = TimeWindowEnd(Entry, 4.0f, 1.0f, 2.0f);
			ASSERT_THAT(IsTrue(Timing.IsSet()));
			ASSERT_THAT(IsNear(0.25f, Timing->FadeDelaySeconds, UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(0.25f, Timing->FadeSeconds, UE_KINDA_SMALL_NUMBER));

			// Past where the fade out begins, it begins now, from the level it has reached, and runs out the rest; past the
			// window's end, the wave stops now.
			Timing = TimeWindowEnd(Entry, 4.0f, 1.75f, 1.0f);
			ASSERT_THAT(IsTrue(Timing.IsSet()));
			ASSERT_THAT(IsNear(0.0f, Timing->FadeDelaySeconds, UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(0.25f, Timing->FadeSeconds, UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(0.5f, Timing->FadeFromLevel, UE_KINDA_SMALL_NUMBER));
			Timing = TimeWindowEnd(Entry, 4.0f, 2.5f, 1.0f);
			ASSERT_THAT(IsTrue(Timing.IsSet()));
			ASSERT_THAT(IsNear(0.0f, Timing->FadeDelaySeconds, UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(0.0f, Timing->FadeSeconds, UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(0.0f, Timing->FadeFromLevel, UE_KINDA_SMALL_NUMBER));

			// A window end with no fade out stops the wave there.
			Entry.DecayTime = 0.0f;
			Timing = TimeWindowEnd(Entry, 4.0f, 1.0f, 1.0f);
			ASSERT_THAT(IsTrue(Timing.IsSet()));
			ASSERT_THAT(IsNear(1.0f, Timing->FadeDelaySeconds, UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(0.0f, Timing->FadeSeconds, UE_KINDA_SMALL_NUMBER));

			// With no StopTime, or one past the wave's end, the window ends with the wave: only a fade out times an end, over
			// the wave's last DecayTime, and without one the wave plays to its own end.
			Entry.StopTime = 0.0f;
			ASSERT_THAT(IsFalse(TimeWindowEnd(Entry, 4.0f, 1.0f, 1.0f).IsSet()));
			Entry.StopTime = 5.0f;
			ASSERT_THAT(IsFalse(TimeWindowEnd(Entry, 4.0f, 1.0f, 1.0f).IsSet()));
			Entry.DecayTime = 0.5f;
			Timing = TimeWindowEnd(Entry, 4.0f, 1.0f, 1.0f);
			ASSERT_THAT(IsTrue(Timing.IsSet()));
			ASSERT_THAT(IsNear(2.5f, Timing->FadeDelaySeconds, UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(0.5f, Timing->FadeSeconds, UE_KINDA_SMALL_NUMBER));
		}
		TEST_METHOD(ModesPickAmongTheEntriesThatHoldAWave)
		{
			using namespace SoundContainerTestPrivate;

			FSoundContainerShuffle ShuffleState;
			bool bAskedForShuffle = false;
			const auto GetShuffleState = [&ShuffleState, &bAskedForShuffle]() -> FSoundContainerShuffle&
			{
				bAskedForShuffle = true;
				return ShuffleState;
			};

			// A new container is in Single mode, which picks its one entry once it holds a wave. A wave a binding
			// supplies counts, as a consumer picks from the container ResolveParameter gives it.
			FSoundContainer Container;
			ASSERT_THAT(IsTrue(Container.IsMode<FSoundContainerMode_Single>()));
			ASSERT_THAT(AreEqual(INDEX_NONE, Container.PickIndex(GetShuffleState)));
			Container.SoundData = { FSoundContainerEntry() };
			ASSERT_THAT(AreEqual(INDEX_NONE, Container.PickIndex(GetShuffleState)));
			Container.SoundData = { MakeEntry(MakeWave()) };
			ASSERT_THAT(AreEqual(0, Container.PickIndex(GetShuffleState)));
			ASSERT_THAT(IsFalse(bAskedForShuffle));

			// Without a mode nothing plays, and the selector base has no rule of its own.
			Container.Mode.Reset();
			ASSERT_THAT(AreEqual(INDEX_NONE, Container.PickIndex(GetShuffleState)));
			Container.Mode = MakeMode<FSoundContainerMode_Selector>();
			ASSERT_THAT(AreEqual(INDEX_NONE, Container.PickIndex(GetShuffleState)));

			// An empty entry is never picked, under either rule.
			Container.SoundData = { FSoundContainerEntry(), MakeEntry(MakeWave()) };
			for (const TInstancedStruct<FSoundContainerMode>& Rule : { MakeMode<FSoundContainerMode_Random>(), MakeMode<FSoundContainerMode_Shuffle>() })
			{
				Container.Mode = Rule;
				for (int32 Pick = 0; Pick < 16; ++Pick)
				{
					ASSERT_THAT(AreEqual(1, Container.PickIndex(GetShuffleState)));
				}
			}

			// Random reaches every entry: 300 picks miss one of three with odds of about 1 in 10^52. It never asks for the
			// shuffle, so the consumer keeps none for it.
			Container.Mode = MakeMode<FSoundContainerMode_Random>();
			Container.SoundData = { MakeEntry(MakeWave()), MakeEntry(MakeWave()), MakeEntry(MakeWave()) };
			bAskedForShuffle = false;
			TSet<int32> Picked;
			for (int32 Pick = 0; Pick < 300; ++Pick)
			{
				const int32 Index = Container.PickIndex(GetShuffleState);
				ASSERT_THAT(IsTrue(Container.SoundData.IsValidIndex(Index)));
				Picked.Add(Index);
			}
			ASSERT_THAT(AreEqual(3, Picked.Num()));
			ASSERT_THAT(IsFalse(bAskedForShuffle));
		}

		TEST_METHOD(ShufflePlaysEveryEntryOncePerPassAndNeverTwiceInARow)
		{
			constexpr int32 NumEntries = 5;
			constexpr int32 NumPasses = 50;
			const int32 Candidates[NumEntries] = { 0, 1, 2, 3, 4 };

			// A key per entry's wave, each entry naming a wave of its own.
			const uint32 WaveKeys[NumEntries] = { 10, 11, 12, 13, 14 };

			FSoundContainerShuffle Shuffle;
			int32 PreviousIndex = INDEX_NONE;
			TSet<FString> PassOrders;
			for (int32 Pass = 0; Pass < NumPasses; ++Pass)
			{
				TSet<int32> Played;
				FString PassOrder;
				for (int32 Play = 0; Play < NumEntries; ++Play)
				{
					const int32 Index = Shuffle.Next(Candidates, WaveKeys);
					ASSERT_THAT(IsTrue(Index >= 0 && Index < NumEntries));
					ASSERT_THAT(IsTrue(Index != PreviousIndex));
					Played.Add(Index);
					PassOrder.AppendInt(Index);
					PreviousIndex = Index;
				}

				ASSERT_THAT(AreEqual(NumEntries, Played.Num()));
				PassOrders.Add(PassOrder);
			}

			// Each pass is shuffled again: 50 passes of five entries all in one order is out of reach.
			ASSERT_THAT(IsTrue(PassOrders.Num() > 1));

			// One entry has nothing to alternate with, none gives nothing, and new candidates start a pass among them.
			const int32 OnlyEntry[] = { 3 };
			FSoundContainerShuffle OneEntry;
			ASSERT_THAT(AreEqual(3, OneEntry.Next(OnlyEntry, WaveKeys)));
			ASSERT_THAT(AreEqual(3, OneEntry.Next(OnlyEntry, WaveKeys)));
			ASSERT_THAT(AreEqual(INDEX_NONE, OneEntry.Next({ }, WaveKeys)));
			const int32 TwoEntries[] = { 0, 1 };
			const int32 Index = Shuffle.Next(TwoEntries, WaveKeys);
			ASSERT_THAT(IsTrue(Index == 0 || Index == 1));

			// The pass follows entries, not positions: once entry 1 has played, other candidates that still hold it start a
			// pass that never begins with it, though the count stays two.
			FSoundContainerShuffle Swapped;
			int32 Last = INDEX_NONE;
			for (int32 Play = 0; Play < 100 && Last != 1; ++Play)
			{
				Last = Swapped.Next(TwoEntries, WaveKeys);
			}
			ASSERT_THAT(AreEqual(1, Last));
			const int32 OtherTwoEntries[] = { 1, 2 };
			ASSERT_THAT(AreEqual(2, Swapped.Next(OtherTwoEntries, WaveKeys)));
		}

		TEST_METHOD(ShuffleNeverBeginsAPassWithTheWaveThatPlayedLastWhenEntriesShareIt)
		{
			// Entries 0 and 1 name one wave and entry 2 another, so a pass can begin with either entry of the wave that
			// just played.
			constexpr int32 NumEntries = 3;
			constexpr int32 NumPasses = 100;
			const int32 Candidates[NumEntries] = { 0, 1, 2 };
			const uint32 WaveKeys[NumEntries] = { 10, 10, 11 };

			FSoundContainerShuffle Shuffle;
			uint32 PreviousKey = 0;
			for (int32 Pass = 0; Pass < NumPasses; ++Pass)
			{
				for (int32 Play = 0; Play < NumEntries; ++Play)
				{
					const int32 Index = Shuffle.Next(Candidates, WaveKeys);
					ASSERT_THAT(IsTrue(Index >= 0 && Index < NumEntries));
					CA_ASSUME(Index >= 0 && Index < NumEntries);

					// Each pass takes the three once, so a pass begins every third play.
					if (Play == 0 && Pass > 0)
					{
						ASSERT_THAT(IsTrue(WaveKeys[Index] != PreviousKey));
					}
					PreviousKey = WaveKeys[Index];
				}
			}

			// When every entry names the wave that played last, a pass begins with it, as nothing else can.
			const uint32 OneWave[NumEntries] = { 10, 10, 10 };
			FSoundContainerShuffle SameWave;
			for (int32 Play = 0; Play < 2 * NumEntries; ++Play)
			{
				ASSERT_THAT(IsTrue(SameWave.Next(Candidates, OneWave) != INDEX_NONE));
			}
		}

		TEST_METHOD(ShuffleGoesOnPastAnEntryTakenAwayAndStartsOverWhenAnEntryNamesAnotherWave)
		{
			constexpr int32 NumEntries = 4;
			const int32 AllEntries[NumEntries] = { 0, 1, 2, 3 };
			const uint32 WaveKeys[NumEntries] = { 20, 21, 22, 23 };

			// The order of the pass under way, read off a copy, which goes on through it as the original would.
			FSoundContainerShuffle Shuffle;
			const int32 First = Shuffle.Next(AllEntries, WaveKeys);
			FSoundContainerShuffle Peek = Shuffle;
			const int32 Second = Peek.Next(AllEntries, WaveKeys);
			const int32 Third = Peek.Next(AllEntries, WaveKeys);
			const int32 Fourth = Peek.Next(AllEntries, WaveKeys);
			ASSERT_THAT(AreEqual(NumEntries, TSet<int32>({ First, Second, Third, Fourth }).Num()));

			// With the third taken away, as a binding that clears its wave does, the pass goes on past it rather than start
			// over: the next two plays are the second and the fourth.
			TArray<int32> WithoutThird(AllEntries, NumEntries);
			WithoutThird.Remove(Third);
			ASSERT_THAT(AreEqual(Second, Shuffle.Next(WithoutThird, WaveKeys)));
			ASSERT_THAT(AreEqual(Fourth, Shuffle.Next(WithoutThird, WaveKeys)));

			// The pass done, the next never begins with the wave that played last, nor does one an added entry starts.
			const int32 FiveEntries[] = { 0, 1, 2, 3, 4 };
			const uint32 FiveWaveKeys[] = { 20, 21, 22, 23, 24 };
			for (int32 Try = 0; Try < 20; ++Try)
			{
				FSoundContainerShuffle Copy = Shuffle;
				ASSERT_THAT(IsTrue(Copy.Next(AllEntries, WaveKeys) != Fourth));
				FSoundContainerShuffle Grown = Shuffle;
				ASSERT_THAT(IsTrue(Grown.Next(FiveEntries, FiveWaveKeys) != Fourth));
			}

			// The count kept, an entry that names another wave starts a new pass, which plays every entry once, beginning
			// with any but the wave that played last, wherever it moved. Here, one play into a pass, the wave that played
			// trades entries with the one the pass names next.
			FSoundContainerShuffle MidPass;
			const int32 Played = MidPass.Next(AllEntries, WaveKeys);
			FSoundContainerShuffle MidPassPeek = MidPass;
			const int32 NamedNext = MidPassPeek.Next(AllEntries, WaveKeys);
			TArray<uint32> MovedKeys(WaveKeys, NumEntries);
			const uint32 PlayedKey = MovedKeys[Played];
			MovedKeys.Swap(Played, NamedNext);
			TSet<int32> NewPass;
			for (int32 Play = 0; Play < NumEntries; ++Play)
			{
				const int32 Index = MidPass.Next(AllEntries, MovedKeys);
				ASSERT_THAT(IsTrue(MovedKeys.IsValidIndex(Index)));
				ASSERT_THAT(IsTrue(Play > 0 || MovedKeys[Index] != PlayedKey));
				NewPass.Add(Index);
			}
			ASSERT_THAT(AreEqual(NumEntries, NewPass.Num()));
		}

		TEST_METHOD(ShuffleNeverPlaysAWaveTwiceInARowWhenAnEditMovesItThoughTheCountHolds)
		{
			using namespace SoundContainerTestPrivate;

			FSoundContainerShuffle ShuffleState;
			const auto GetShuffleState = [&ShuffleState]() -> FSoundContainerShuffle&
			{
				return ShuffleState;
			};

			FSoundContainer Container;
			Container.SoundData = { MakeEntry(MakeWave()), MakeEntry(MakeWave()), MakeEntry(MakeWave()) };
			Container.Mode = MakeMode<FSoundContainerMode_Shuffle>();

			// The pass under way plays First now and Second next, as a copy of it shows.
			const int32 First = Container.PickIndex(GetShuffleState);
			ASSERT_THAT(IsTrue(Container.SoundData.IsValidIndex(First)));
			FSoundContainerShuffle Peek = ShuffleState;
			const int32 Second = Container.PickIndex([&Peek]() -> FSoundContainerShuffle& { return Peek; });
			ASSERT_THAT(IsTrue(Container.SoundData.IsValidIndex(Second) && Second != First));

			// Two waves trade entries between plays, as a removal and an addition, or a binding that swaps them, can make
			// them do: the entry the pass names next now holds the wave that just played, and the next play is another.
			const TSoftObjectPtr<USoundWave> JustPlayed = Container.SoundData[First].SoundWave;
			Swap(Container.SoundData[First].SoundWave, Container.SoundData[Second].SoundWave);
			const int32 Next = Container.PickIndex(GetShuffleState);
			ASSERT_THAT(IsTrue(Container.SoundData.IsValidIndex(Next)));
			ASSERT_THAT(IsTrue(Container.SoundData[Next].SoundWave != JustPlayed));
		}

		TEST_METHOD(ConformingFollowsTheModeAndTheConsumersDataTypes)
		{
			using namespace SoundContainerTestPrivate;

			const FSoundContainerRules Rules = MakePlaybackRules();
			USoundWave* Wave = MakeWave();
			USoundWave* OtherWave = MakeWave();

			// Conforming clears, in place, a wave the container does not hold, so later entries keep the indices their bindings
			// name. Every entry, and the container, gets the data type the rules name.
			FSoundContainer Container;
			Container.SoundData = { MakeEntry(Wave), MakeEntry(NewObject<USoundWaveProcedural>(GetTransientPackage())), MakeEntry(OtherWave) };
			Container.SetMode(MakeMode<FSoundContainerMode_Random>(), Rules);
			ASSERT_THAT(AreEqual(3, Container.SoundData.Num()));
			ASSERT_THAT(IsTrue(Container.SoundData[0].SoundWave.Get() == Wave));
			ASSERT_THAT(IsTrue(Container.SoundData[1].SoundWave.IsNull()));
			ASSERT_THAT(IsTrue(Container.SoundData[2].SoundWave.Get() == OtherWave));
			ASSERT_THAT(IsNotNull(Container.ContainerData.GetPtr<FSoundContainerPlaybackData>()));
			for (int32 Index = 0; Index < Container.SoundData.Num(); ++Index)
			{
				ASSERT_THAT(IsNotNull(Container.GetEntryData<FSoundContainerEntryPlaybackData>(Index)));
			}

			// Data already of the named type keeps its values; Single mode keeps only the first entry.
			Container.GetMutableEntryData<FSoundContainerEntryPlaybackData>(0)->StartTime = 0.5f;
			Container.SetMode(MakeMode<FSoundContainerMode_Single>(), Rules);
			ASSERT_THAT(AreEqual(1, Container.SoundData.Num()));
			ASSERT_THAT(IsNear(0.5f, Container.GetEntryData<FSoundContainerEntryPlaybackData>(0)->StartTime, UE_KINDA_SMALL_NUMBER));

			// A new container and its entries start with the built-in playback values, as one a parameter or a Blueprint makes
			// has them before any consumer conforms it.
			FSoundContainer Untyped;
			Untyped.SoundData = { MakeEntry(Wave) };
			ASSERT_THAT(IsNotNull(Untyped.ContainerData.GetPtr<FSoundContainerPlaybackData>()));
			ASSERT_THAT(IsNotNull(Untyped.GetEntryData<FSoundContainerEntryPlaybackData>(0)));

			// Rules naming no types leave the data as it is: values stay, and none, once taken away, stays none.
			Untyped.ContainerData.GetMutable<FSoundContainerPlaybackData>().Volume = -3.0f;
			Untyped.SoundData[0].EntryData.GetMutable<FSoundContainerEntryPlaybackData>().StartTime = 0.25f;
			Untyped.Conform(FSoundContainerRules());
			ASSERT_THAT(IsNotNull(Untyped.ContainerData.GetPtr<FSoundContainerPlaybackData>()));
			ASSERT_THAT(IsNear(-3.0f, Untyped.ContainerData.Get<FSoundContainerPlaybackData>().Volume, UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNotNull(Untyped.GetEntryData<FSoundContainerEntryPlaybackData>(0)));
			ASSERT_THAT(IsNear(0.25f, Untyped.GetEntryData<FSoundContainerEntryPlaybackData>(0)->StartTime, UE_KINDA_SMALL_NUMBER));

			Untyped.ContainerData.Reset();
			Untyped.SoundData[0].EntryData.Reset();
			Untyped.Conform(FSoundContainerRules());
			ASSERT_THAT(IsFalse(Untyped.ContainerData.IsValid()));
			ASSERT_THAT(IsFalse(Untyped.SoundData[0].EntryData.IsValid()));
		}

		TEST_METHOD(EntryValuesStackOnTheSharedOnes)
		{
			using namespace SoundContainer;

			ASSERT_THAT(IsNear(-9.0f, StackDecibels(-6.0f, -3.0f), UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(5.0f, StackSemitones(7.0f, -2.0f), UE_KINDA_SMALL_NUMBER));

			// The stricter filter wins, and a bypass, zero or less, gives way to the other cutoff.
			ASSERT_THAT(IsNear(400.0f, StackHighpassCutoff(200.0f, 400.0f), UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(400.0f, StackHighpassCutoff(400.0f, 200.0f), UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(300.0f, StackHighpassCutoff(0.0f, 300.0f), UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(300.0f, StackHighpassCutoff(300.0f, 0.0f), UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(0.0f, StackHighpassCutoff(0.0f, -10.0f), UE_KINDA_SMALL_NUMBER));

			ASSERT_THAT(IsNear(2000.0f, StackLowpassCutoff(2000.0f, 8000.0f), UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(2000.0f, StackLowpassCutoff(8000.0f, 2000.0f), UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(5000.0f, StackLowpassCutoff(0.0f, 5000.0f), UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(5000.0f, StackLowpassCutoff(5000.0f, 0.0f), UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(0.0f, StackLowpassCutoff(0.0f, 0.0f), UE_KINDA_SMALL_NUMBER));
		}

		TEST_METHOD(OnlyTheRandomOffsetsReachACookAsAPlayReadsNothingElseToRandomize)
		{
			// Each value's Randomize toggle only keeps a zero offset shown on the card, so a cook drops it; each offset stays.
			for (const UScriptStruct* ValuesStruct : { FSoundContainerPlaybackData::StaticStruct(), FSoundContainerEntryPlaybackData::StaticStruct() })
			{
				int32 NumToggles = 0;
				int32 NumOffsets = 0;
				for (TFieldIterator<FProperty> PropertyIt(ValuesStruct); PropertyIt; ++PropertyIt)
				{
					if (PropertyIt->GetName().StartsWith(TEXT("bRandomize")))
					{
						++NumToggles;
						ASSERT_THAT(IsTrue(PropertyIt->IsEditorOnlyProperty()));
					}
					else if (PropertyIt->GetName().EndsWith(TEXT("RandomOffset")))
					{
						++NumOffsets;
						ASSERT_THAT(IsFalse(PropertyIt->IsEditorOnlyProperty()));
					}
				}
				ASSERT_THAT(IsTrue(NumOffsets > 0));
				ASSERT_THAT(AreEqual(NumOffsets, NumToggles));
			}
		}

		TEST_METHOD(EachPlayPicksARandomizedSharedValueWithinItsOffset)
		{
			using namespace SoundContainer;

			// Every value with an offset moves: the level, a low-pass near the bottom of the audible range, and a bypassed
			// high-pass, which stays bypassed. The pitch, with no offset, stays.
			FSoundContainerPlaybackData Shared;
			Shared.Volume = -6.0f;
			Shared.VolumeRandomOffset = 3.0f;
			Shared.PitchShift = 2.0f;
			Shared.LowpassCutoff = 100.0f;
			Shared.LowpassCutoffRandomOffset = 500.0f;
			Shared.HighpassCutoff = 0.0f;
			Shared.HighpassCutoffRandomOffset = 100.0f;

			float LowestVolume = TNumericLimits<float>::Max();
			float HighestVolume = TNumericLimits<float>::Lowest();
			for (int32 Play = 0; Play < 200; ++Play)
			{
				const FSoundContainerPlaybackData Played = RandomizeSharedValues(Shared);
				ASSERT_THAT(IsTrue(Played.Volume >= -9.0f && Played.Volume <= -3.0f));
				ASSERT_THAT(IsTrue(Played.PitchShift == 2.0f));

				// A low-pass cutoff below 20 Hz stops there, as zero would bypass the filter.
				ASSERT_THAT(IsTrue(Played.LowpassCutoff >= 20.0f && Played.LowpassCutoff <= 600.0f));
				ASSERT_THAT(IsTrue(Played.HighpassCutoff == 0.0f));

				LowestVolume = FMath::Min(LowestVolume, Played.Volume);
				HighestVolume = FMath::Max(HighestVolume, Played.Volume);
			}

			// The plays spread across the range rather than repeat one value.
			ASSERT_THAT(IsTrue(HighestVolume - LowestVolume > 3.0f));
		}

		TEST_METHOD(EachPlayPicksRandomizedEntryValuesWithinTheirOffsetsAndTheWindow)
		{
			using namespace SoundContainer;

			// On a 1 s wave: a level that moves, a pitch with no offset, which does not, a bypassed low-pass, a fade in that
			// could fall below zero, and a window from 0.3 s to 0.6 s whose ends both move.
			constexpr float Tolerance = 1.0e-4f;
			FSoundContainerEntryPlaybackData Entry;
			Entry.Volume = -6.0f;
			Entry.VolumeRandomOffset = 3.0f;
			Entry.PitchShift = 2.0f;
			Entry.LowpassCutoffRandomOffset = 500.0f;
			Entry.AttackTime = 0.1f;
			Entry.AttackTimeRandomOffset = 0.2f;
			Entry.StartTime = 0.3f;
			Entry.StartTimeRandomOffset = 0.5f;
			Entry.StopTime = 0.6f;
			Entry.StopTimeRandomOffset = 0.3f;

			float LowestStart = TNumericLimits<float>::Max();
			float HighestStart = TNumericLimits<float>::Lowest();
			for (int32 Play = 0; Play < 200; ++Play)
			{
				const FSoundContainerEntryPlaybackData Played = RandomizeEntryValues(Entry, 1.0f, ESoundContainerPlaybackMode::OneShot);
				ASSERT_THAT(IsTrue(Played.Volume >= -9.0f && Played.Volume <= -3.0f));
				ASSERT_THAT(IsTrue(Played.PitchShift == 2.0f));
				ASSERT_THAT(IsTrue(Played.LowpassCutoff == 0.0f));

				// A fade in below zero stops there.
				ASSERT_THAT(IsTrue(Played.AttackTime >= 0.0f && Played.AttackTime <= 0.3f + Tolerance));

				// The window keeps a length: the end moves within its offset, and the start stays at zero or above, before it.
				ASSERT_THAT(IsTrue(Played.StopTime >= 0.3f - Tolerance && Played.StopTime <= 0.9f + Tolerance));
				ASSERT_THAT(IsTrue(Played.StartTime >= 0.0f && Played.StartTime < Played.StopTime));

				LowestStart = FMath::Min(LowestStart, Played.StartTime);
				HighestStart = FMath::Max(HighestStart, Played.StartTime);
			}
			ASSERT_THAT(IsTrue(HighestStart - LowestStart > 0.2f));

			// An end of zero, which plays to the end of the wave, stays so, and a start that moves stays before the wave's end.
			FSoundContainerEntryPlaybackData ToTheEnd;
			ToTheEnd.StartTime = 0.9f;
			ToTheEnd.StartTimeRandomOffset = 0.5f;
			ToTheEnd.StopTimeRandomOffset = 0.5f;
			for (int32 Play = 0; Play < 100; ++Play)
			{
				const FSoundContainerEntryPlaybackData Played = RandomizeEntryValues(ToTheEnd, 1.0f, ESoundContainerPlaybackMode::OneShot);
				ASSERT_THAT(IsTrue(Played.StopTime == 0.0f));
				ASSERT_THAT(IsTrue(Played.StartTime >= 0.4f - Tolerance && Played.StartTime < 1.0f));
			}

			// A loop plays the whole wave, so a start that moves stays within its offset past an end it never reaches, and that
			// end stays as it is.
			FSoundContainerEntryPlaybackData Looped;
			Looped.StartTime = 0.8f;
			Looped.StartTimeRandomOffset = 0.1f;
			Looped.StopTime = 0.2f;
			Looped.StopTimeRandomOffset = 0.1f;
			for (int32 Play = 0; Play < 100; ++Play)
			{
				const FSoundContainerEntryPlaybackData Played = RandomizeEntryValues(Looped, 1.0f, ESoundContainerPlaybackMode::Loop);
				ASSERT_THAT(IsTrue(Played.StartTime >= 0.7f - Tolerance && Played.StartTime <= 0.9f + Tolerance));
				ASSERT_THAT(IsTrue(Played.StopTime == 0.2f));
			}

			// Values with no offset stay as they are, even a start past the window's end.
			FSoundContainerEntryPlaybackData Fixed;
			Fixed.StartTime = 2.0f;
			Fixed.StopTime = 0.5f;
			Fixed.ReleaseTime = 0.25f;
			const FSoundContainerEntryPlaybackData PlayedFixed = RandomizeEntryValues(Fixed, 1.0f, ESoundContainerPlaybackMode::OneShot);
			ASSERT_THAT(IsTrue(PlayedFixed.StartTime == 2.0f && PlayedFixed.StopTime == 0.5f && PlayedFixed.ReleaseTime == 0.25f));
		}

		TEST_METHOD(AValueThatChangesDuringAPlayMovesByTheAmountThePlayPicked)
		{
			using namespace SoundContainer;

			// A play's pick keeps its value moved as a bound value changes: it reports the amounts, and they move the new value.
			FSoundContainerPlaybackData Shared;
			Shared.Volume = -6.0f;
			Shared.VolumeRandomOffset = 3.0f;
			FSoundContainerRandomDeltas Picked;
			const FSoundContainerPlaybackData Played = RandomizeSharedValues(Shared, &Picked);
			ASSERT_THAT(IsNear(Shared.Volume + Picked.Volume, Played.Volume, UE_KINDA_SMALL_NUMBER));
			Shared.Volume = -12.0f;
			ASSERT_THAT(IsNear(-12.0f + Picked.Volume, ApplyRandomDeltas(Shared, Picked).Volume, UE_KINDA_SMALL_NUMBER));

			// Each value with an offset moves by its amount, held within the offset it has now; one with no offset, as when a
			// binding replaced the values holding it, and a bypassed filter, stay as they are; a cutoff stays within 20 Hz to
			// 20 kHz.
			const FSoundContainerRandomDeltas Deltas{ .Volume = 2.5f, .PitchShift = -1.0f, .LowpassCutoff = 400.0f, .HighpassCutoff = 50.0f };
			FSoundContainerPlaybackData Moved;
			Moved.Volume = -6.0f;
			Moved.VolumeRandomOffset = 1.0f;
			Moved.PitchShift = 2.0f;
			Moved.LowpassCutoff = 19900.0f;
			Moved.LowpassCutoffRandomOffset = 500.0f;
			Moved.HighpassCutoffRandomOffset = 100.0f;
			const FSoundContainerPlaybackData MovedShared = ApplyRandomDeltas(Moved, Deltas);
			ASSERT_THAT(IsNear(-5.0f, MovedShared.Volume, UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(2.0f, MovedShared.PitchShift, UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(20000.0f, MovedShared.LowpassCutoff, UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(0.0f, MovedShared.HighpassCutoff, UE_KINDA_SMALL_NUMBER));

			// An entry's level moves alike, and its times, which shape only the play's start, stay as they are.
			FSoundContainerEntryPlaybackData Entry;
			Entry.Volume = 1.0f;
			Entry.VolumeRandomOffset = 3.0f;
			Entry.StartTime = 0.5f;
			Entry.StartTimeRandomOffset = 0.25f;
			const FSoundContainerEntryPlaybackData MovedEntry = ApplyRandomDeltas(Entry, Deltas);
			ASSERT_THAT(IsNear(3.5f, MovedEntry.Volume, UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(0.5f, MovedEntry.StartTime, UE_KINDA_SMALL_NUMBER));
		}

		TEST_METHOD(AContainerAnInstancedStructHoldsIsFound)
		{
			// A bag whose one member is an instanced struct holding a container itself, not a UStruct around one.
			FSoundContainer Container;
			Container.SoundData.SetNum(2);
			FInstancedPropertyBag Bag;
			Bag.AddProperty("Holder", EPropertyBagPropertyType::Struct, TBaseStructure<FInstancedStruct>::Get());
			const FInstancedStruct Holder = FInstancedStruct::Make(Container);
			Bag.SetValueStruct("Holder", FConstStructView(TBaseStructure<FInstancedStruct>::Get(), reinterpret_cast<const uint8*>(&Holder)));

			int32 NumFound = 0;
			int32 NumEntries = 0;
			SoundContainer::ForEachContainer(*Bag.GetPropertyBagStruct(), Bag.GetValue().GetMemory(), [&NumFound, &NumEntries](const FSoundContainer& Found)
			{
				++NumFound;
				NumEntries = Found.SoundData.Num();
			});
			ASSERT_THAT(AreEqual(1, NumFound));
			ASSERT_THAT(AreEqual(2, NumEntries));
		}

#if WITH_EDITOR
		TEST_METHOD(ValidationWarnsOfTheEntriesTheModeWillNotPlay)
		{
			using namespace SoundContainerTestPrivate;

			// Keys rather than messages, so the checks survive rewording.
			const auto Validate = [](const FSoundContainer& Container, TFunctionRef<bool(int32 EntryIndex)> IsWaveBound)
			{
				FDataValidationContext Context;
				Container.IsDataValid(IsWaveBound, Context);
				TArray<FString> Keys;
				for (const FDataValidationContext::FIssue& Issue : Context.GetIssues())
				{
					if (Issue.Severity == EMessageSeverity::Warning)
					{
						Keys.Add(GetMessageKey(Issue.Message));
					}
				}
				return Keys;
			};
			const auto IsNotBound = [](int32) { return false; };
			const auto IsBound = [](int32) { return true; };

			// Single mode with no sound warns, unless a binding can supply it.
			FSoundContainer Container;
			Container.SoundData = { FSoundContainerEntry() };
			ASSERT_THAT(AreEqual(TArray<FString>{ TEXT("SoundContainer_NoSound") }, Validate(Container, IsNotBound)));
			ASSERT_THAT(AreEqual(0, Validate(Container, IsBound).Num()));
			Container.SoundData = { MakeEntry(MakeWave()) };
			ASSERT_THAT(AreEqual(0, Validate(Container, IsNotBound).Num()));

			// A wave the container does not hold warns by its entry, and Single mode does not call it missing too.
			Container.SoundData = { MakeEntry(NewObject<USoundWaveProcedural>(GetTransientPackage())) };
			ASSERT_THAT(AreEqual(TArray<FString>{ TEXT("SoundContainer_RefusedWave") }, Validate(Container, IsNotBound)));

			// A selector warns of an empty entry, and of a wave the container does not hold, which a play passes over.
			Container.Mode = MakeMode<FSoundContainerMode_Random>();
			Container.SoundData = { MakeEntry(MakeWave()), FSoundContainerEntry(), MakeEntry(NewObject<USoundWaveProcedural>(GetTransientPackage())) };
			ASSERT_THAT(AreEqual(TArray<FString>{ TEXT("SoundContainer_RefusedWave"), TEXT("SoundContainer_EmptyEntries"), TEXT("SoundContainer_UnplayableEntries") }, Validate(Container, IsNotBound)));

			// With nothing to play, it says only that.
			Container.SoundData = { FSoundContainerEntry() };
			ASSERT_THAT(AreEqual(TArray<FString>{ TEXT("SoundContainer_NoPlayableEntries") }, Validate(Container, IsNotBound)));
		}
#endif // WITH_EDITOR
	};
} // namespace UE::SoundContainer::Test
