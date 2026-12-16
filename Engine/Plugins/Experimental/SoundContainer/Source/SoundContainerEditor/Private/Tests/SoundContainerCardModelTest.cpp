// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetRegistry/AssetData.h"
#include "CQTest.h"
#include "Internationalization/Culture.h"
#include "Internationalization/Internationalization.h"
#include "Internationalization/Text.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/Optional.h"
#include "Misc/ScopeExit.h"
#include "Sound/SoundWave.h"
#include "Sound/SoundSourceBus.h"
#include "Sound/SoundWaveProcedural.h"
#include "SoundContainer.h"
#include "SoundContainerCardModel.h"
#include "SSoundContainerWidgets.h"
#include "StructUtils/InstancedStruct.h"
#include "UObject/Class.h"
#include "UObject/NameTypes.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"
#include "WaveformLaneData.h"


namespace UE::SoundContainer::Editor::Test
{
	namespace CardModelTestPrivate
	{
		// The length of the wave the time knobs are measured against, as the card passes it.
		constexpr float WaveSeconds = 2.0f;

		// Only the class path, as the registry reports an asset that has not loaded.
		FAssetData MakeAssetData(const UClass& Class)
		{
			FAssetData AssetData;
			AssetData.AssetClassPath = Class.GetClassPathName();
			return AssetData;
		}

		USoundWave* MakeWave()
		{
			return NewObject<USoundWave>(GetTransientPackage());
		}

		CardModel::FKnobTarget MakeTarget(CardModel::EKnob Knob, int32 EntryIndex)
		{
			return CardModel::FKnobTarget{ .Knob = Knob, .EntryIndex = EntryIndex };
		}
	} // namespace CardModelTestPrivate

	TEST_CLASS_WITH_FLAGS(SoundContainerCardModelTest, "Audio.SoundContainer.Editor",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
	{
		TEST_METHOD(ApplyingASoundThroughAViewWithoutRulesSetsAWaveTheContainerHolds)
		{
			using namespace CardModel;
			using namespace CardModelTestPrivate;

			// A view without rules, as a consumer that registers none gives, sets an exact SoundWave.
			FSoundContainer Sounds;
			const FContainerView View(Sounds, nullptr, NAME_None, FContainerBindings());
			USoundWave* Wave = MakeWave();
			ApplySound(View, Sounds, Wave);
			ASSERT_THAT(IsTrue(Sounds.SoundData.Num() == 1 && Sounds.SoundData[0].SoundWave.Get() == Wave));
			ASSERT_THAT(IsTrue(LoadSound(View) == Wave));

			// A wave the container does not hold writes nothing, and a clear empties the entry and keeps it.
			ApplySound(View, Sounds, NewObject<USoundWaveProcedural>(GetTransientPackage()));
			ASSERT_THAT(IsTrue(Sounds.SoundData[0].SoundWave.Get() == Wave));
			ApplySound(View, Sounds, nullptr);
			ASSERT_THAT(IsTrue(Sounds.SoundData.Num() == 1 && Sounds.SoundData[0].SoundWave.IsNull()));

			// A wave the container does not hold that reaches the entry anyway, as from C++, reads as none, and has no lane.
			Sounds.SoundData[0].SoundWave = NewObject<USoundWaveProcedural>(GetTransientPackage());
			ASSERT_THAT(IsNull(LoadSound(View)));
			ASSERT_THAT(IsTrue(GetCardWaves(View).IsEmpty()));
			ASSERT_THAT(IsFalse(HasLane(View)));
		}

		TEST_METHOD(SelectorRuleTypesListEveryConcreteRuleByName)
		{
			using namespace CardModel;

			// The abstract selector base is left out, and the rules sort by display name.
			const TArray<const UScriptStruct*> RuleTypes = GetSelectorRuleTypes();
			const int32 RandomIndex = RuleTypes.IndexOfByKey(FSoundContainerMode_Random::StaticStruct());
			const int32 ShuffleIndex = RuleTypes.IndexOfByKey(FSoundContainerMode_Shuffle::StaticStruct());
			ASSERT_THAT(IsTrue(RandomIndex != INDEX_NONE && ShuffleIndex != INDEX_NONE));
			ASSERT_THAT(IsTrue(RandomIndex < ShuffleIndex));
			ASSERT_THAT(IsFalse(RuleTypes.Contains(FSoundContainerMode_Selector::StaticStruct())));
		}

		TEST_METHOD(IsWaveAssetMatchesOnlyExactSoundWave)
		{
			using namespace CardModel;
			using namespace CardModelTestPrivate;

			ASSERT_THAT(IsTrue(IsWaveAsset(MakeAssetData(*USoundWave::StaticClass()))));
			ASSERT_THAT(IsFalse(IsWaveAsset(MakeAssetData(*USoundWaveProcedural::StaticClass()))));
			ASSERT_THAT(IsFalse(IsWaveAsset(MakeAssetData(*USoundSourceBus::StaticClass()))));
			ASSERT_THAT(IsFalse(IsWaveAsset(FAssetData())));

			// The pickers filter by it.
			ASSERT_THAT(IsFalse(SoundContainerWidgets::ShouldFilterWaveAsset(MakeAssetData(*USoundWave::StaticClass()))));
			ASSERT_THAT(IsTrue(SoundContainerWidgets::ShouldFilterWaveAsset(MakeAssetData(*USoundWaveProcedural::StaticClass()))));
		}

		TEST_METHOD(FilterKnobsStoreZeroAtTheirBypassEnd)
		{
			using namespace CardModel;
			using namespace CardModelTestPrivate;

			const FKnobSpec LowPass = GetKnobSpec(EKnob::LowPass, WaveSeconds);
			ASSERT_THAT(IsTrue(KnobValueToArcPosition(LowPass, 0.0f) == 1.0f));
			ASSERT_THAT(IsTrue(ArcPositionToKnobValue(LowPass, 1.0f) == 0.0f));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(LowPass.MinValue, ArcPositionToKnobValue(LowPass, 0.0f), 0.01f)));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(2000.0f, ArcPositionToKnobValue(LowPass, KnobValueToArcPosition(LowPass, 2000.0f)), 0.5f)));

			const FKnobSpec HighPass = GetKnobSpec(EKnob::HighPass, WaveSeconds);
			ASSERT_THAT(IsTrue(KnobValueToArcPosition(HighPass, 0.0f) == 0.0f));
			ASSERT_THAT(IsTrue(ArcPositionToKnobValue(HighPass, 0.0f) == 0.0f));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(HighPass.MaxValue, ArcPositionToKnobValue(HighPass, 1.0f), 0.5f)));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(500.0f, ArcPositionToKnobValue(HighPass, KnobValueToArcPosition(HighPass, 500.0f)), 0.1f)));

			// A cutoff below the arc, typed in Details, pins the arc to its end but still reads as its number.
			ASSERT_THAT(IsTrue(KnobValueToArcPosition(HighPass, 10.0f) == 0.0f));
			ASSERT_THAT(IsFalse(IsKnobBypassed(HighPass, 10.0f)));
			ASSERT_THAT(IsTrue(IsKnobBypassed(HighPass, 0.0f)));
			ASSERT_THAT(IsTrue(FormatKnobValue(HighPass, 10.0f).ToString().StartsWith(TEXT("10"))));
		}

		TEST_METHOD(VolumeKnobPutsUnityGainMidArc)
		{
			using namespace CardModel;
			using namespace CardModelTestPrivate;

			// Linear in amplitude across 0 .. 2 gain, which puts unity mid-arc.
			const FKnobSpec Volume = GetKnobSpec(EKnob::Volume, WaveSeconds);
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.5f, KnobValueToArcPosition(Volume, 0.0f), 0.01f)));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(Volume.MinValue, ArcPositionToKnobValue(Volume, 0.0f), 0.01f)));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(Volume.MaxValue, ArcPositionToKnobValue(Volume, 1.0f), 0.01f)));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(-6.0f, ArcPositionToKnobValue(Volume, KnobValueToArcPosition(Volume, -6.0f)), 0.01f)));

			// An entry's own level reads the same, and says it stacks on the shared one.
			const FKnobSpec StackedVolume = GetKnobSpec(EKnob::Volume, WaveSeconds, true);
			ASSERT_THAT(IsTrue(StackedVolume.MinValue == Volume.MinValue && StackedVolume.MaxValue == Volume.MaxValue));
			ASSERT_THAT(IsFalse(StackedVolume.Tooltip.EqualTo(Volume.Tooltip)));
		}

		TEST_METHOD(PitchKnobPutsNoShiftMidArc)
		{
			using namespace CardModel;
			using namespace CardModelTestPrivate;

			const FKnobSpec Pitch = GetKnobSpec(EKnob::Pitch, WaveSeconds);
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.5f, KnobValueToArcPosition(Pitch, 0.0f))));
			ASSERT_THAT(IsTrue(ArcPositionToKnobValue(Pitch, 0.0f) == Pitch.MinValue));
			ASSERT_THAT(IsTrue(ArcPositionToKnobValue(Pitch, 1.0f) == Pitch.MaxValue));
			ASSERT_THAT(IsTrue(FormatKnobValue(Pitch, -12.0f).ToString().StartsWith(TEXT("-12"))));

			// Signed and not a time knob, so neither the floor nor the wave's length clamps it.
			ASSERT_THAT(IsTrue(ClampKnobValue(Pitch, -30.0f) == -30.0f));
			ASSERT_THAT(IsTrue(ClampKnobValue(Pitch, 30.0f) == 30.0f));
		}

		TEST_METHOD(KnobEditedStateFollowsThePlaybackDataDefaults)
		{
			using namespace CardModel;
			using namespace CardModelTestPrivate;

			// Without playback data every knob reads its default.
			FSoundContainer Sounds;
			for (const EKnob Knob : { EKnob::Volume, EKnob::Pitch, EKnob::LowPass, EKnob::HighPass })
			{
				ASSERT_THAT(IsFalse(IsKnobEdited(Sounds, MakeTarget(Knob, INDEX_NONE))));
			}
			for (const EKnob Knob : { EKnob::Volume, EKnob::Pitch, EKnob::LowPass, EKnob::HighPass, EKnob::Attack, EKnob::Decay, EKnob::Release, EKnob::Start, EKnob::Stop })
			{
				ASSERT_THAT(IsFalse(IsKnobEdited(Sounds, MakeTarget(Knob, 0))));
			}

			// A shared value gives the container its playback data.
			const FKnobTarget SharedVolume = MakeTarget(EKnob::Volume, INDEX_NONE);
			WriteKnobValue(Sounds, SharedVolume, -6.0f);
			const FSoundContainerPlaybackData* Shared = Sounds.ContainerData.GetPtr<FSoundContainerPlaybackData>();
			ASSERT_THAT(IsNotNull(Shared));
			ASSERT_THAT(IsTrue(Shared->Volume == -6.0f));
			ASSERT_THAT(IsTrue(IsKnobEdited(Sounds, SharedVolume)));
			WriteKnobValue(Sounds, SharedVolume, GetKnobDefaultValue(EKnob::Volume));
			ASSERT_THAT(IsFalse(IsKnobEdited(Sounds, SharedVolume)));

			// Only Volume and Pitch may go below zero, as the fields' ClampMin metadata says. Single mode's first value of
			// its entry makes the entry.
			WriteKnobValue(Sounds, MakeTarget(EKnob::Pitch, INDEX_NONE), -12.0f);
			ASSERT_THAT(IsTrue(Sounds.ContainerData.Get<FSoundContainerPlaybackData>().PitchShift == -12.0f));
			WriteKnobValue(Sounds, MakeTarget(EKnob::Attack, 0), -1.0f);
			const FSoundContainerEntryPlaybackData* Entry = Sounds.GetEntryData<FSoundContainerEntryPlaybackData>(0);
			ASSERT_THAT(IsNotNull(Entry));
			ASSERT_THAT(IsTrue(Entry->AttackTime == 0.0f));

			// Each envelope and window knob writes its own field, and the entry's level its own, apart from the shared one.
			WriteKnobValue(Sounds, MakeTarget(EKnob::Decay, 0), 0.75f);
			WriteKnobValue(Sounds, MakeTarget(EKnob::Release, 0), 1.5f);
			WriteKnobValue(Sounds, MakeTarget(EKnob::Start, 0), 0.25f);
			WriteKnobValue(Sounds, MakeTarget(EKnob::Stop, 0), 1.25f);
			WriteKnobValue(Sounds, MakeTarget(EKnob::Volume, 0), -3.0f);
			Entry = Sounds.GetEntryData<FSoundContainerEntryPlaybackData>(0);
			ASSERT_THAT(IsNotNull(Entry));
			ASSERT_THAT(IsTrue(Entry->DecayTime == 0.75f));
			ASSERT_THAT(IsTrue(Entry->ReleaseTime == 1.5f));
			ASSERT_THAT(IsTrue(Entry->StartTime == 0.25f));
			ASSERT_THAT(IsTrue(Entry->StopTime == 1.25f));
			ASSERT_THAT(IsTrue(Entry->Volume == -3.0f));
			ASSERT_THAT(IsFalse(IsKnobEdited(Sounds, MakeTarget(EKnob::Attack, 0))));
			ASSERT_THAT(IsFalse(IsKnobEdited(Sounds, SharedVolume)));

			// A time knob without an entry, and an entry past the others, write nothing.
			WriteKnobValue(Sounds, MakeTarget(EKnob::Attack, INDEX_NONE), 1.0f);
			WriteKnobValue(Sounds, MakeTarget(EKnob::Attack, 3), 1.0f);
			ASSERT_THAT(AreEqual(1, Sounds.SoundData.Num()));
			ASSERT_THAT(IsTrue(ReadKnobValue(Sounds, MakeTarget(EKnob::Attack, INDEX_NONE)) == GetKnobDefaultValue(EKnob::Attack)));
		}

		TEST_METHOD(StopKnobReadsEndAtTheTopOfItsArc)
		{
			using namespace CardModel;
			using namespace CardModelTestPrivate;

			// Stop stores 0 for "play to the end", which sits at the top of its arc.
			const FKnobSpec Stop = GetKnobSpec(EKnob::Stop, WaveSeconds);
			ASSERT_THAT(IsTrue(KnobValueToArcPosition(Stop, 0.0f) == 1.0f));
			ASSERT_THAT(IsTrue(ArcPositionToKnobValue(Stop, 1.0f) == 0.0f));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(1.005f, ArcPositionToKnobValue(Stop, 0.5f), 0.0001f)));

			// The bottom of the arc stops just after the wave's start, never at the 0 that means "end".
			ASSERT_THAT(IsTrue(ArcPositionToKnobValue(Stop, 0.0f) > 0.0f));
			ASSERT_THAT(IsFalse(IsKnobBypassed(Stop, ArcPositionToKnobValue(Stop, 0.0f))));
			ASSERT_THAT(IsTrue(FormatKnobValue(Stop, 0.0f).EqualTo(Stop.BypassText)));
			ASSERT_THAT(IsTrue(ParseKnobValue(Stop, Stop.BypassText).Get(-1.0f) == 0.0f));

			const FKnobSpec Start = GetKnobSpec(EKnob::Start, WaveSeconds);
			ASSERT_THAT(IsTrue(KnobValueToArcPosition(Start, 0.0f) == 0.0f));
			ASSERT_THAT(IsFalse(IsKnobBypassed(Start, 0.0f)));
		}

		TEST_METHOD(KnobsKeepTheWindowOpen)
		{
			using namespace CardModel;
			using namespace CardModelTestPrivate;

			FSoundContainerEntryPlaybackData Entry;
			Entry.StartTime = 0.5f;
			Entry.StopTime = 1.5f;
			const FKnobSpec Start = GetKnobSpec(EKnob::Start, WaveSeconds);
			const FKnobSpec Stop = GetKnobSpec(EKnob::Stop, WaveSeconds);

			// Start stays short of Stop, and Stop past Start, by the lane's minimum window.
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(1.5f - WaveformLaneMinWindowSeconds, ClampKnobToWindow(Start, Entry, 1.8f))));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.5f + WaveformLaneMinWindowSeconds, ClampKnobToWindow(Stop, Entry, 0.2f))));
			ASSERT_THAT(IsTrue(ClampKnobToWindow(Start, Entry, 1.0f) == 1.0f));

			// Stop's "end" passes through, and while Stop plays to the end, Start stays short of the wave's end.
			ASSERT_THAT(IsTrue(ClampKnobToWindow(Stop, Entry, 0.0f) == 0.0f));
			Entry.StopTime = 0.0f;
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(WaveSeconds - WaveformLaneMinWindowSeconds, ClampKnobToWindow(Start, Entry, WaveSeconds))));

			// With Start at the time limit there is no room for a window, so a set Stop plays to the end.
			Entry.StartTime = WaveSeconds;
			ASSERT_THAT(IsTrue(ClampKnobToWindow(Stop, Entry, 1.0f) == 0.0f));

			// Other knobs pass through.
			ASSERT_THAT(IsTrue(ClampKnobToWindow(GetKnobSpec(EKnob::Volume, WaveSeconds), Entry, -12.0f) == -12.0f));
		}

		TEST_METHOD(KnobsKeepTheFadesWithinTheWave)
		{
			using namespace CardModel;
			using namespace CardModelTestPrivate;

			FSoundContainerEntryPlaybackData Entry;
			Entry.StartTime = 0.5f;
			Entry.StopTime = 1.5f;
			Entry.DecayTime = 0.25f;
			const FKnobSpec Attack = GetKnobSpec(EKnob::Attack, WaveSeconds);
			const FKnobSpec Decay = GetKnobSpec(EKnob::Decay, WaveSeconds);
			const FKnobSpec Start = GetKnobSpec(EKnob::Start, WaveSeconds);
			const FKnobSpec Stop = GetKnobSpec(EKnob::Stop, WaveSeconds);

			// Each fade takes no more of the 1 s window than the other leaves it.
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.75f, ClampKnobToWindow(Attack, Entry, 2.0f))));
			Entry.AttackTime = 0.5f;
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.5f, ClampKnobToWindow(Decay, Entry, 2.0f))));
			ASSERT_THAT(IsTrue(ClampKnobToWindow(Decay, Entry, 0.4f) == 0.4f));

			// The window keeps room for both fades: Start stays short of Stop by them, and Stop past Start.
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.75f, ClampKnobToWindow(Start, Entry, 1.4f))));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(1.25f, ClampKnobToWindow(Stop, Entry, 0.8f))));

			// While Stop plays to the end, the wave's end bounds them.
			Entry.StopTime = 0.0f;
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(WaveSeconds - 0.5f - 0.25f, ClampKnobToWindow(Attack, Entry, WaveSeconds))));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(WaveSeconds - 0.75f, ClampKnobToWindow(Start, Entry, WaveSeconds))));
		}

		TEST_METHOD(KnobTextParsesNumbersUnitsAndOff)
		{
			using namespace CardModel;
			using namespace CardModelTestPrivate;

			const FKnobSpec LowPass = GetKnobSpec(EKnob::LowPass, WaveSeconds);
			ASSERT_THAT(IsTrue(ParseKnobValue(LowPass, FText::FromString(TEXT("800"))).Get(-1.0f) == 800.0f));
			ASSERT_THAT(IsTrue(ParseKnobValue(LowPass, FText::FromString(TEXT(" 800 hz "))).Get(-1.0f) == 800.0f));
			ASSERT_THAT(IsTrue(ParseKnobValue(LowPass, FormatKnobValue(LowPass, 0.0f)).Get(-1.0f) == 0.0f));
			ASSERT_THAT(IsFalse(ParseKnobValue(LowPass, FText::FromString(TEXT("loud"))).IsSet()));

			// Only a filter reads "off".
			const FKnobSpec Release = GetKnobSpec(EKnob::Release, WaveSeconds);
			ASSERT_THAT(IsFalse(ParseKnobValue(Release, FormatKnobValue(LowPass, 0.0f)).IsSet()));
			ASSERT_THAT(IsTrue(ParseKnobValue(Release, FormatKnobValue(Release, 1.5f)).Get(-1.0f) == 1.5f));
		}

		TEST_METHOD(KnobTextRoundTripsInACommaCulture)
		{
			using namespace CardModel;
			using namespace CardModelTestPrivate;

			// The language, the locale and the asset group cultures come back afterwards, as SetCurrentCulture changes them all.
			FInternationalization& Internationalization = FInternationalization::Get();
			FInternationalization::FCultureStateSnapshot OriginalCultureState;
			Internationalization.BackupCultureState(OriginalCultureState);
			ON_SCOPE_EXIT
			{
				Internationalization.RestoreCultureState(OriginalCultureState);
			};
			ASSERT_THAT(IsTrue(Internationalization.SetCurrentCulture(TEXT("de"))));

			// The readout writes "1,50 s" here, so typing it back, or a point, must give the same value.
			const FKnobSpec Release = GetKnobSpec(EKnob::Release, WaveSeconds);
			ASSERT_THAT(IsTrue(FormatKnobValue(Release, 1.5f).ToString().Contains(TEXT(","))));
			ASSERT_THAT(IsTrue(ParseKnobValue(Release, FormatKnobValue(Release, 1.5f)).Get(-1.0f) == 1.5f));
			ASSERT_THAT(IsTrue(ParseKnobValue(Release, FText::FromString(TEXT("1,5 s"))).Get(-1.0f) == 1.5f));
			ASSERT_THAT(IsTrue(ParseKnobValue(Release, FText::FromString(TEXT("1.5 s"))).Get(-1.0f) == 1.5f));
			ASSERT_THAT(IsFalse(ParseKnobValue(Release, FText::FromString(TEXT("1,5x"))).IsSet()));

			// Where a comma is not the decimal separator, a number that stops at one is refused, not read up to it.
			ASSERT_THAT(IsTrue(Internationalization.SetCurrentCulture(TEXT("en"))));
			ASSERT_THAT(IsFalse(ParseKnobValue(Release, FText::FromString(TEXT("1,5 s"))).IsSet()));
		}

		TEST_METHOD(TypedValuesAndOffsetsClampToTheKnobsBounds)
		{
			using namespace CardModel;

			// A level past either end of its arc stops there, and one within it stays.
			const FKnobSpec Volume = GetKnobSpec(EKnob::Volume, 0.0f);
			ASSERT_THAT(IsNear(6.0f, ClampKnobToBounds(Volume, 50.0f), UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(-60.0f, ClampKnobToBounds(Volume, -100.0f), UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(-3.0f, ClampKnobToBounds(Volume, -3.0f), UE_KINDA_SMALL_NUMBER));

			// A cutoff stops at its arc's ends, and "off", zero or below, stays the bypass.
			const FKnobSpec LowPass = GetKnobSpec(EKnob::LowPass, 0.0f);
			ASSERT_THAT(IsNear(20000.0f, ClampKnobToBounds(LowPass, 25000.0f), UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(200.0f, ClampKnobToBounds(LowPass, 50.0f), UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsTrue(ClampKnobToBounds(LowPass, 0.0f) == 0.0f));
			ASSERT_THAT(IsTrue(ClampKnobToBounds(LowPass, -5.0f) == 0.0f));

			// A time stops at the wave's length and at zero.
			const FKnobSpec Attack = GetKnobSpec(EKnob::Attack, 2.0f);
			ASSERT_THAT(IsNear(2.0f, ClampKnobToBounds(Attack, 5.0f), UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(0.0f, ClampKnobToBounds(Attack, -1.0f), UE_KINDA_SMALL_NUMBER));

			// An offset stops at the knob's span, beyond which its band covers the whole arc.
			ASSERT_THAT(IsNear(66.0f, ClampKnobRandomOffset(Volume, 100.0f), UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(3.0f, ClampKnobRandomOffset(Volume, 3.0f), UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(2.0f, ClampKnobRandomOffset(Attack, 5.0f), UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(0.0f, ClampKnobRandomOffset(Attack, -1.0f), UE_KINDA_SMALL_NUMBER));
		}

		TEST_METHOD(LaneEnvelopeFollowsTheEntrysWindowAndFadesAtTheSharedLevel)
		{
			using namespace CardModel;

			FSoundContainer Sounds;
			Sounds.ContainerData.InitializeAs<FSoundContainerPlaybackData>();
			Sounds.ContainerData.GetMutable<FSoundContainerPlaybackData>().Volume = -6.0f;
			FSoundContainerEntry& Entry = Sounds.SoundData.AddDefaulted_GetRef();
			Entry.EntryData.InitializeAs<FSoundContainerEntryPlaybackData>();
			FSoundContainerEntryPlaybackData& Values = Entry.EntryData.GetMutable<FSoundContainerEntryPlaybackData>();
			Values.AttackTime = 0.5f;
			Values.DecayTime = 0.75f;
			Values.ReleaseTime = 2.0f;

			FWaveformLaneEnvelope Envelope = MakeLaneEnvelope(Sounds, 0, false);
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.501f, Envelope.LevelLinear, 0.001f)));
			ASSERT_THAT(IsTrue(Envelope.FadeInSeconds == 0.5f));

			// The decay fades the end of the window; the release applies on Stop, so it is never drawn.
			ASSERT_THAT(IsTrue(Envelope.FadeOutSeconds == 0.75f));

			// Without a Stop the window runs to the end of the wave.
			ASSERT_THAT(IsTrue(Envelope.StartSeconds == 0.0f));
			ASSERT_THAT(IsTrue(Envelope.EndSeconds < 0.0f));

			Values.StartTime = 0.25f;
			Values.StopTime = 1.5f;
			Envelope = MakeLaneEnvelope(Sounds, 0, false);
			ASSERT_THAT(IsTrue(Envelope.StartSeconds == 0.25f));
			ASSERT_THAT(IsTrue(Envelope.EndSeconds == 1.5f));

			// A selector's wave draws its own level stacked on the shared one, which Single mode leaves out.
			Values.Volume = -6.0f;
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.501f, MakeLaneEnvelope(Sounds, 0, false).LevelLinear, 0.001f)));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.251f, MakeLaneEnvelope(Sounds, 0, true).LevelLinear, 0.001f)));

			// An entry without values draws the whole wave at the shared level.
			const FWaveformLaneEnvelope Missing = MakeLaneEnvelope(Sounds, 3, true);
			ASSERT_THAT(IsTrue(Missing.EndSeconds < 0.0f && Missing.StartSeconds == 0.0f && Missing.FadeInSeconds == 0.0f));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.501f, Missing.LevelLinear, 0.001f)));
		}

		TEST_METHOD(LaneHandlesDriveTheirKnobs)
		{
			using namespace CardModel;

			ASSERT_THAT(IsTrue(GetKnobForLaneHandle(EWaveformLaneHandle::FadeIn) == EKnob::Attack));
			ASSERT_THAT(IsTrue(GetKnobForLaneHandle(EWaveformLaneHandle::FadeOut) == EKnob::Decay));
			ASSERT_THAT(IsTrue(GetKnobForLaneHandle(EWaveformLaneHandle::Level) == EKnob::Volume));
			ASSERT_THAT(IsTrue(GetKnobForLaneHandle(EWaveformLaneHandle::WindowStart) == EKnob::Start));
			ASSERT_THAT(IsTrue(GetKnobForLaneHandle(EWaveformLaneHandle::WindowEnd) == EKnob::Stop));

			// The level writes decibels within the Volume knob's range; a window end dragged to the wave's end is Stop's
			// "end"; other values pass through.
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.0f, LaneHandleValueToKnobValue(EWaveformLaneHandle::Level, 1.0f), 0.001f)));
			ASSERT_THAT(IsTrue(LaneHandleValueToKnobValue(EWaveformLaneHandle::Level, 0.0f) == -60.0f));
			ASSERT_THAT(IsTrue(LaneHandleValueToKnobValue(EWaveformLaneHandle::Level, 2.0f) == 6.0f));
			ASSERT_THAT(IsTrue(LaneHandleValueToKnobValue(EWaveformLaneHandle::WindowEnd, -1.0f) == 0.0f));
			ASSERT_THAT(IsTrue(LaneHandleValueToKnobValue(EWaveformLaneHandle::WindowEnd, 1.5f) == 1.5f));
			ASSERT_THAT(IsTrue(LaneHandleValueToKnobValue(EWaveformLaneHandle::WindowStart, 0.25f) == 0.25f));

			// A selector's lane draws its wave's level on top of the shared one, which comes off what the drag writes.
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(6.0f, LaneHandleValueToKnobValue(EWaveformLaneHandle::Level, 1.0f, -6.0f), 0.001f)));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.0f, LaneHandleValueToKnobValue(EWaveformLaneHandle::Level, 0.501187f, -6.0f), 0.01f)));

			// A level typed in above the knob's range drags down from where it was at the press rather than jump to the top of
			// the range, and never past where it was.
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(11.5f, LaneHandleValueToKnobValue(EWaveformLaneHandle::Level, FMath::Pow(10.0f, 11.5f / 20.0f), 0.0f, 12.0f), 0.01f)));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(12.0f, LaneHandleValueToKnobValue(EWaveformLaneHandle::Level, FMath::Pow(10.0f, 13.0f / 20.0f), 0.0f, 12.0f), 0.01f)));
		}

		TEST_METHOD(ARandomOffsetSpansTheArcAroundItsValue)
		{
			using namespace CardModel;
			using namespace CardModelTestPrivate;

			// Every value of an entry randomizes, and of the shared values, the level, pitch and filters, the only ones there are.
			for (int32 KnobIndex = 0; KnobIndex <= static_cast<int32>(EKnob::Stop); ++KnobIndex)
			{
				ASSERT_THAT(IsTrue(CanRandomizeKnob(MakeTarget(static_cast<EKnob>(KnobIndex), 1))));
			}
			ASSERT_THAT(IsTrue(CanRandomizeKnob(MakeTarget(EKnob::Volume, INDEX_NONE))));
			ASSERT_THAT(IsTrue(CanRandomizeKnob(MakeTarget(EKnob::HighPass, INDEX_NONE))));
			ASSERT_THAT(IsFalse(CanRandomizeKnob(MakeTarget(EKnob::Attack, INDEX_NONE))));

			// The pitch knob is linear, so its span sits evenly around the value, and stops at the end of the arc.
			const FKnobSpec Pitch = GetKnobSpec(EKnob::Pitch, 0.0f);
			const TOptional<FVector2f> PitchSpan = GetKnobRandomArcSpan(Pitch, 0.0f, 12.0f);
			ASSERT_THAT(IsTrue(PitchSpan.IsSet()));
			ASSERT_THAT(IsNear(0.25f, PitchSpan->X, UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(0.75f, PitchSpan->Y, UE_KINDA_SMALL_NUMBER));
			const TOptional<FVector2f> ClampedSpan = GetKnobRandomArcSpan(Pitch, 20.0f, 12.0f);
			ASSERT_THAT(IsTrue(ClampedSpan.IsSet()));
			ASSERT_THAT(IsNear(1.0f, ClampedSpan->Y, UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsFalse(GetKnobRandomArcSpan(Pitch, 0.0f, 0.0f).IsSet()));

			// A bypassed filter has no span, as a play leaves it bypassed, and a low-pass span past the top of the arc ends at the
			// highest cutoff rather than at off.
			const FKnobSpec LowPass = GetKnobSpec(EKnob::LowPass, 0.0f);
			ASSERT_THAT(IsFalse(GetKnobRandomArcSpan(LowPass, 0.0f, 1000.0f).IsSet()));
			const TOptional<FVector2f> LowPassSpan = GetKnobRandomArcSpan(LowPass, 15000.0f, 10000.0f);
			ASSERT_THAT(IsTrue(LowPassSpan.IsSet()));
			ASSERT_THAT(IsNear(1.0f, LowPassSpan->Y, UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsTrue(LowPassSpan->X < KnobValueToArcPosition(LowPass, 15000.0f)));

			// An Alt drag's top end gives the offset above the value, never below zero.
			ASSERT_THAT(IsNear(12.0f, ArcPositionToKnobRandomOffset(Pitch, 0.0f, 0.75f), 0.001f));
			ASSERT_THAT(IsNear(0.0f, ArcPositionToKnobRandomOffset(Pitch, 0.0f, 0.25f), UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(5000.0f, ArcPositionToKnobRandomOffset(LowPass, 15000.0f, 1.0f), 0.5f));

			// The readout shows a plus-minus amount, and typing reads the sign, a plus, the units, or a minus as the size.
			// Read back through the culture's own number format, so the check holds in any culture.
			const FText PitchOffsetText = FormatKnobRandomOffset(Pitch, 12.0f);
			ASSERT_THAT(IsTrue(PitchOffsetText.ToString().StartsWith(TEXT("\u00B1")) && PitchOffsetText.ToString().EndsWith(TEXT(" st"))));
			ASSERT_THAT(IsNear(12.0f, ParseKnobRandomOffset(Pitch, PitchOffsetText).Get(0.0f), UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(3.0f, ParseKnobRandomOffset(Pitch, FText::FromString(TEXT("\u00B13 st"))).Get(0.0f), UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(3.0f, ParseKnobRandomOffset(Pitch, FText::FromString(TEXT("+3"))).Get(0.0f), UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(3.0f, ParseKnobRandomOffset(Pitch, FText::FromString(TEXT("-3"))).Get(0.0f), UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsFalse(ParseKnobRandomOffset(LowPass, FText::FromString(TEXT("off"))).IsSet()));
		}
	};
} // namespace UE::SoundContainer::Editor::Test
