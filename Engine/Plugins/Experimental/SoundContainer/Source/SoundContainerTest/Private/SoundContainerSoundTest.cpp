// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CQTest.h"
#include "Containers/Array.h"
#include "Internationalization/Text.h"
#include "Misc/DataValidation.h"
#include "Sound/SoundSourceBus.h"
#include "Sound/SoundWave.h"
#include "Sound/SoundWaveProcedural.h"
#include "SoundContainer.h"
#include "StructUtils/InstancedStruct.h"
#include "UObject/Package.h"

namespace UE::SoundContainer::Test
{
	namespace SoundContainerSoundTestPrivate
	{
		USoundWave* MakeWave()
		{
			return NewObject<USoundWave>(GetTransientPackage());
		}

		// An entry that names Wave as it is, whatever its class, as C++, a Blueprint or a binding can set it.
		FSoundContainerEntry MakeEntry(USoundWave* Wave)
		{
			FSoundContainerEntry Entry;
			Entry.SoundWave = Wave;
			return Entry;
		}

		FSoundContainerRules MakePlaybackRules()
		{
			return FSoundContainerRules
			{
				.ContainerDataType = FSoundContainerPlaybackData::StaticStruct(),
				.EntryDataType = FSoundContainerEntryPlaybackData::StaticStruct()
			};
		}

		// The warnings the validation of Sounds finds, with the entries IsWaveBound names bound.
		TArray<FText> Validate(const FSoundContainer& Sounds, TFunctionRef<bool(int32 EntryIndex)> IsWaveBound)
		{
			FDataValidationContext Context;
			Sounds.IsDataValid(IsWaveBound, Context);
			TArray<FText> Warnings;
			for (const FDataValidationContext::FIssue& Issue : Context.GetIssues())
			{
				if (Issue.Severity == EMessageSeverity::Warning)
				{
					Warnings.Add(Issue.Message);
				}
			}
			return Warnings;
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

		// The localization keys of Warnings (see GetMessageKey), so the checks survive rewording.
		TArray<FString> GetKeys(TConstArrayView<FText> Warnings)
		{
			TArray<FString> Keys;
			for (const FText& Warning : Warnings)
			{
				Keys.Add(GetMessageKey(Warning));
			}
			return Keys;
		}
	} // namespace SoundContainerSoundTestPrivate

	TEST_CLASS_WITH_FLAGS(SoundContainerSoundTest, "Audio.SoundContainer.Runtime",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
	{
		TEST_METHOD(AContainerHoldsExactSoundWavesOnly)
		{
			using namespace SoundContainerSoundTestPrivate;

			USoundWave* Wave = MakeWave();
			USoundWaveProcedural* Procedural = NewObject<USoundWaveProcedural>(GetTransientPackage());
			USoundSourceBus* SourceBus = NewObject<USoundSourceBus>(GetTransientPackage());
			ASSERT_THAT(IsTrue(CanHoldWave(*Wave)));
			ASSERT_THAT(IsFalse(CanHoldWave(*Procedural)));
			ASSERT_THAT(IsFalse(CanHoldWave(*SourceBus)));

			// The reader returns only a wave the container holds.
			ASSERT_THAT(IsTrue(LoadEntryWave(MakeEntry(Wave)) == Wave));
			ASSERT_THAT(IsNull(LoadEntryWave(MakeEntry(Procedural))));
			ASSERT_THAT(IsNull(LoadEntryWave(MakeEntry(SourceBus))));
			ASSERT_THAT(IsNull(LoadEntryWave(FSoundContainerEntry())));
		}

		TEST_METHOD(ConformingClearsAWaveTheContainerDoesNotHoldAndKeepsItsEntry)
		{
			using namespace SoundContainerSoundTestPrivate;

			const FSoundContainerRules Rules = MakePlaybackRules();
			USoundWave* Wave = MakeWave();
			USoundWave* OtherWave = MakeWave();

			// Single mode keeps its one entry, with its values, and empties it.
			FSoundContainer Single;
			Single.SoundData = { MakeEntry(NewObject<USoundSourceBus>(GetTransientPackage())) };
			Single.GetMutableEntryData<FSoundContainerEntryPlaybackData>(0)->StartTime = 0.5f;
			Single.Conform(Rules);
			ASSERT_THAT(AreEqual(1, Single.SoundData.Num()));
			ASSERT_THAT(IsTrue(Single.SoundData[0].SoundWave.IsNull()));
			ASSERT_THAT(IsNear(0.5f, Single.GetEntryData<FSoundContainerEntryPlaybackData>(0)->StartTime, UE_KINDA_SMALL_NUMBER));

			// A selector keeps the entry at its index, which a binding on a later entry names.
			FSoundContainer Selector;
			Selector.SoundData = { MakeEntry(Wave), MakeEntry(NewObject<USoundWaveProcedural>(GetTransientPackage())), MakeEntry(OtherWave) };
			Selector.SetMode(TInstancedStruct<FSoundContainerMode>::Make<FSoundContainerMode_Shuffle>(), Rules);
			ASSERT_THAT(AreEqual(3, Selector.SoundData.Num()));
			ASSERT_THAT(IsTrue(Selector.SoundData[0].SoundWave.Get() == Wave));
			ASSERT_THAT(IsTrue(Selector.SoundData[1].SoundWave.IsNull()));
			ASSERT_THAT(IsTrue(Selector.SoundData[2].SoundWave.Get() == OtherWave));
		}

		TEST_METHOD(ValidationReportsAWaveTheContainerDoesNotHoldByItsEntryUnlessABindingCanSupplyIt)
		{
			using namespace SoundContainerSoundTestPrivate;

			USoundSourceBus* SourceBus = NewObject<USoundSourceBus>(GetTransientPackage());
			FSoundContainer Sounds;
			Sounds.Mode = TInstancedStruct<FSoundContainerMode>::Make<FSoundContainerMode_Random>();
			Sounds.SoundData = { MakeEntry(MakeWave()), MakeEntry(SourceBus) };

			// The warning names the entry and the asset, and the selector passes the entry over.
			const TArray<FText> Warnings = Validate(Sounds, [](int32) { return false; });
			ASSERT_THAT(AreEqual(TArray<FString>{ TEXT("SoundContainer_RefusedWave"), TEXT("SoundContainer_UnplayableEntries") }, GetKeys(Warnings)));
			const FString Message = Warnings[0].ToString();
			ASSERT_THAT(IsTrue(Message.Contains(TEXT("Entry 1"))));
			ASSERT_THAT(IsTrue(Message.Contains(SourceBus->GetPathName())));

			// A binding can supply the entry's wave, so the play judges it instead.
			ASSERT_THAT(AreEqual(0, Validate(Sounds, [](int32 EntryIndex) { return EntryIndex == 1; }).Num()));
		}
	};
} // namespace UE::SoundContainer::Test
