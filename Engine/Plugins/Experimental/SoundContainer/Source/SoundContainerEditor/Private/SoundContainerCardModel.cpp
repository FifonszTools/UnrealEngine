// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SoundContainerCardModel.h"

#include "Algo/AnyOf.h"
#include "AssetRegistry/AssetData.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "DSP/Dsp.h"
#include "Internationalization/Culture.h"
#include "Internationalization/FastDecimalFormat.h"
#include "Internationalization/Internationalization.h"
#include "Internationalization/Text.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/StringBuilder.h"
#include "Sound/SoundWave.h"
#include "SoundContainer.h"
#include "UObject/Class.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectIterator.h"

#define LOCTEXT_NAMESPACE "SoundContainerCardModel"


namespace UE::SoundContainer::Editor::CardModel
{
	namespace CardModelPrivate
	{
		// Where a knob's value lives: in the container's shared values for a level knob, and in each entry's values for
		// every knob. Both structs name a value the same way.
		struct FKnobField
		{
			float FSoundContainerPlaybackData::* Shared = nullptr;
			float FSoundContainerEntryPlaybackData::* Entry = nullptr;
			FName FieldName;
		};

		const FKnobField& GetKnobField(EKnob Knob)
		{
			static const FKnobField Fields[] =
			{
				{ &FSoundContainerPlaybackData::Volume, &FSoundContainerEntryPlaybackData::Volume, GET_MEMBER_NAME_CHECKED(FSoundContainerPlaybackData, Volume) },
				{ &FSoundContainerPlaybackData::PitchShift, &FSoundContainerEntryPlaybackData::PitchShift, GET_MEMBER_NAME_CHECKED(FSoundContainerPlaybackData, PitchShift) },
				{ &FSoundContainerPlaybackData::LowpassCutoff, &FSoundContainerEntryPlaybackData::LowpassCutoff, GET_MEMBER_NAME_CHECKED(FSoundContainerPlaybackData, LowpassCutoff) },
				{ &FSoundContainerPlaybackData::HighpassCutoff, &FSoundContainerEntryPlaybackData::HighpassCutoff, GET_MEMBER_NAME_CHECKED(FSoundContainerPlaybackData, HighpassCutoff) },
				{ nullptr, &FSoundContainerEntryPlaybackData::AttackTime, GET_MEMBER_NAME_CHECKED(FSoundContainerEntryPlaybackData, AttackTime) },
				{ nullptr, &FSoundContainerEntryPlaybackData::DecayTime, GET_MEMBER_NAME_CHECKED(FSoundContainerEntryPlaybackData, DecayTime) },
				{ nullptr, &FSoundContainerEntryPlaybackData::ReleaseTime, GET_MEMBER_NAME_CHECKED(FSoundContainerEntryPlaybackData, ReleaseTime) },
				{ nullptr, &FSoundContainerEntryPlaybackData::StartTime, GET_MEMBER_NAME_CHECKED(FSoundContainerEntryPlaybackData, StartTime) },
				{ nullptr, &FSoundContainerEntryPlaybackData::StopTime, GET_MEMBER_NAME_CHECKED(FSoundContainerEntryPlaybackData, StopTime) }
			};
			static_assert(UE_ARRAY_COUNT(Fields) == static_cast<int32>(EKnob::Stop) + 1, "Fields are indexed by EKnob");

			return Fields[static_cast<int32>(Knob)];
		}

		// Where a knob's randomizing lives, beside its value (see FKnobField): how far, which alone randomizes a play, and the
		// editor-only toggle that keeps a zero offset shown, in the container's shared values for a level knob and in each
		// entry's values for every knob. Both structs name them the same way.
		struct FKnobRandomField
		{
			bool FSoundContainerPlaybackData::* SharedFlag = nullptr;
			float FSoundContainerPlaybackData::* SharedOffset = nullptr;
			bool FSoundContainerEntryPlaybackData::* EntryFlag = nullptr;
			float FSoundContainerEntryPlaybackData::* EntryOffset = nullptr;
		};

		const FKnobRandomField& GetKnobRandomField(EKnob Knob)
		{
			using FShared = FSoundContainerPlaybackData;
			using FEntry = FSoundContainerEntryPlaybackData;
			static const FKnobRandomField Fields[] =
			{
				{ &FShared::bRandomizeVolume, &FShared::VolumeRandomOffset, &FEntry::bRandomizeVolume, &FEntry::VolumeRandomOffset },
				{ &FShared::bRandomizePitchShift, &FShared::PitchShiftRandomOffset, &FEntry::bRandomizePitchShift, &FEntry::PitchShiftRandomOffset },
				{ &FShared::bRandomizeLowpassCutoff, &FShared::LowpassCutoffRandomOffset, &FEntry::bRandomizeLowpassCutoff, &FEntry::LowpassCutoffRandomOffset },
				{ &FShared::bRandomizeHighpassCutoff, &FShared::HighpassCutoffRandomOffset, &FEntry::bRandomizeHighpassCutoff, &FEntry::HighpassCutoffRandomOffset },
				{ nullptr, nullptr, &FEntry::bRandomizeAttackTime, &FEntry::AttackTimeRandomOffset },
				{ nullptr, nullptr, &FEntry::bRandomizeDecayTime, &FEntry::DecayTimeRandomOffset },
				{ nullptr, nullptr, &FEntry::bRandomizeReleaseTime, &FEntry::ReleaseTimeRandomOffset },
				{ nullptr, nullptr, &FEntry::bRandomizeStartTime, &FEntry::StartTimeRandomOffset },
				{ nullptr, nullptr, &FEntry::bRandomizeStopTime, &FEntry::StopTimeRandomOffset }
			};
			static_assert(UE_ARRAY_COUNT(Fields) == static_cast<int32>(EKnob::Stop) + 1, "Fields are indexed by EKnob");

			return Fields[static_cast<int32>(Knob)];
		}

		// The binding path of FieldName in the container's shared values, or with an EntryIndex, in that entry's values:
		// "Sounds.ContainerData.Volume", "Sounds.SoundData[2].EntryData.AttackTime".
		FName MakeValuePath(FName ContainerPath, int32 EntryIndex, FName FieldName)
		{
			TStringBuilder<160> Path;
			Path << ContainerPath << TEXT('.');
			if (EntryIndex == INDEX_NONE)
			{
				Path << GET_MEMBER_NAME_CHECKED(FSoundContainer, ContainerData);
			}
			else
			{
				Path << GET_MEMBER_NAME_CHECKED(FSoundContainer, SoundData) << TEXT('[') << EntryIndex << TEXT("].")
					<< GET_MEMBER_NAME_CHECKED(FSoundContainerEntry, EntryData);
			}
			Path << TEXT('.') << FieldName;
			return FName(Path);
		}

		// The shared values, made at their defaults first if the container has none.
		FSoundContainerPlaybackData& FindOrMakeSharedValues(FSoundContainer& Sounds)
		{
			if (!Sounds.ContainerData.GetPtr<FSoundContainerPlaybackData>())
			{
				Sounds.ContainerData.InitializeAs<FSoundContainerPlaybackData>();
			}
			return Sounds.ContainerData.GetMutable<FSoundContainerPlaybackData>();
		}

		// The values of the entry at EntryIndex, made at their defaults first if it has none. Single mode keeps one
		// entry, which a clear empties rather than removes, so its first value may need the entry made too. Null for
		// any other entry the container does not hold.
		FSoundContainerEntryPlaybackData* FindOrMakeEntryValues(FSoundContainer& Sounds, int32 EntryIndex)
		{
			if (EntryIndex == 0 && Sounds.SoundData.IsEmpty() && Sounds.IsMode<FSoundContainerMode_Single>())
			{
				Sounds.SoundData.AddDefaulted();
			}

			if (!Sounds.SoundData.IsValidIndex(EntryIndex))
			{
				return nullptr;
			}

			TInstancedStruct<FSoundContainerEntryDataBase>& EntryData = Sounds.SoundData[EntryIndex].EntryData;
			if (!EntryData.GetPtr<FSoundContainerEntryPlaybackData>())
			{
				EntryData.InitializeAs<FSoundContainerEntryPlaybackData>();
			}
			return &EntryData.GetMutable<FSoundContainerEntryPlaybackData>();
		}

		// Spec without its bypass end, so the top of a low-pass arc maps to its highest cutoff rather than to off, for a span
		// that reaches it.
		FKnobSpec WithoutBypass(const FKnobSpec& Spec)
		{
			FKnobSpec Unbypassed = Spec;
			Unbypassed.BypassEnd = EKnobBypassEnd::None;
			return Unbypassed;
		}

		// The time knobs' range while there is no wave to measure.
		constexpr float DefaultTimeLimitSeconds = 10.0f;

		// Mirrors the fields' ClampMin metadata.
		float ClampToField(EKnob Knob, float Value)
		{
			return Knob == EKnob::Volume || Knob == EKnob::Pitch ? Value : FMath::Max(0.0f, Value);
		}

		// Readout precision by range: two digits over a short range, one over a wider one, none over a range of
		// a thousand units or more.
		int32 GetFractionalDigits(const FKnobSpec& Spec)
		{
			const float Range = Spec.MaxValue - Spec.MinValue;
			if (Range >= 1000.0f)
			{
				return 0;
			}

			return Range > 20.0f ? 1 : 2;
		}

		// Single mode's wave if it is loaded, without loading it, for a check made every frame.
		const USoundWave* GetResidentSound(const FContainerView& View)
		{
			const FSoundContainer& Sounds = View.Sounds;
			return Sounds.IsMode<FSoundContainerMode_Single>() && !Sounds.SoundData.IsEmpty() ? Sounds.SoundData[0].SoundWave.Get() : nullptr;
		}

		// Whether Wave is set and a wave the container holds (see UE::SoundContainer::CanHoldWave).
		bool IsHeldWave(const USoundWave* Wave)
		{
			return Wave && UE::SoundContainer::CanHoldWave(*Wave);
		}

		// Whether a play of Sounds applies ValueName, a member of FSoundContainerEntryPlaybackData: a loop plays
		// the whole wave, so it never reaches its window's end, or the fade out to it.
		bool AppliesEntryValue(const FSoundContainer& Sounds, const FName ValueName)
		{
			return Sounds.PlaybackMode != ESoundContainerPlaybackMode::Loop
				|| (ValueName != GET_MEMBER_NAME_CHECKED(FSoundContainerEntryPlaybackData, StopTime)
					&& ValueName != GET_MEMBER_NAME_CHECKED(FSoundContainerEntryPlaybackData, DecayTime));
		}

		// Reads Input as one number written with Rules, refusing any text after it. Grouping is off because a knob never
		// shows it, and it would turn a point into a thousands separator in some cultures.
		bool TryParseWholeNumber(const FString& Input, const FDecimalNumberFormattingRules& Rules, float& OutValue)
		{
			int32 ParsedLength = 0;
			return FastDecimalFormat::StringToNumber(*Input, Input.Len(), Rules, FNumberParsingOptions().SetUseGrouping(false), OutValue, &ParsedLength)
				&& ParsedLength == Input.Len();
		}

		// The binding path of the entry at EntryIndex in the container at ContainerPath, "<ContainerPath>.SoundData[N]".
		FName MakeEntryPath(FName ContainerPath, int32 EntryIndex)
		{
			TStringBuilder<96> Path;
			Path << ContainerPath << TEXT('.') << GET_MEMBER_NAME_CHECKED(FSoundContainer, SoundData) << TEXT('[') << EntryIndex << TEXT(']');
			return FName(Path);
		}
	} // namespace CardModelPrivate

	float ArcPositionToKnobRandomOffset(const FKnobSpec& Spec, float Value, float UpperArcPosition)
	{
		const float Upper = ArcPositionToKnobValue(CardModelPrivate::WithoutBypass(Spec), UpperArcPosition);
		return FMath::Max(0.0f, Upper - FMath::Clamp(Value, Spec.MinValue, Spec.MaxValue));
	}

	float ArcPositionToKnobValue(const FKnobSpec& Spec, float ArcPosition)
	{
		const float Position = FMath::Clamp(ArcPosition, 0.0f, 1.0f);
		if ((Spec.BypassEnd == EKnobBypassEnd::Min && Position <= 0.0f) || (Spec.BypassEnd == EKnobBypassEnd::Max && Position >= 1.0f))
		{
			return 0.0f;
		}

		if (Spec.Scale == EKnobScale::Decibels)
		{
			const float Linear = FMath::Lerp(::Audio::ConvertToLinear(Spec.MinValue), ::Audio::ConvertToLinear(Spec.MaxValue), Position);
			return FMath::Clamp(::Audio::ConvertToDecibels(Linear), Spec.MinValue, Spec.MaxValue);
		}

		if (Spec.Scale == EKnobScale::Frequency)
		{
			return Spec.MinValue * FMath::Pow(Spec.MaxValue / Spec.MinValue, Position);
		}

		return FMath::Lerp(Spec.MinValue, Spec.MaxValue, Position);
	}

	bool CanAcceptWave(const FContainerView& View, bool bIsReadOnly)
	{
		return !bIsReadOnly && !IsSoundBound(View);
	}

	bool CanRandomizeKnob(const FKnobTarget& Target)
	{
		const CardModelPrivate::FKnobRandomField& Field = CardModelPrivate::GetKnobRandomField(Target.Knob);
		return Target.EntryIndex == INDEX_NONE ? Field.SharedFlag != nullptr : Field.EntryFlag != nullptr;
	}

	float ClampKnobToBounds(const FKnobSpec& Spec, float Value)
	{
		return IsKnobBypassed(Spec, Value) ? 0.0f : FMath::Clamp(Value, Spec.MinValue, Spec.MaxValue);
	}

	float ClampKnobRandomOffset(const FKnobSpec& Spec, float Offset)
	{
		return FMath::Clamp(Offset, 0.0f, FMath::Max(0.0f, Spec.MaxValue - Spec.MinValue));
	}

	float ClampKnobValue(const FKnobSpec& Spec, float Value)
	{
		const float FieldValue = CardModelPrivate::ClampToField(Spec.Knob, Value);
		return IsTimeKnob(Spec.Knob) ? FMath::Min(FieldValue, Spec.MaxValue) : FieldValue;
	}

	float ClampKnobToWindow(const FKnobSpec& Spec, const FSoundContainerEntryPlaybackData& Entry, float Value)
	{
		const float EndSeconds = Entry.StopTime > 0.0f ? Entry.StopTime : Spec.MaxValue;
		const float FadesSeconds = FMath::Max(0.0f, Entry.AttackTime) + FMath::Max(0.0f, Entry.DecayTime);
		const float MinWindowSeconds = FMath::Max(WaveformLaneMinWindowSeconds, FadesSeconds);
		switch (Spec.Knob)
		{
			case EKnob::Start:
				return FMath::Clamp(Value, 0.0f, FMath::Max(0.0f, EndSeconds - MinWindowSeconds));

			case EKnob::Stop:
			{
				if (Value <= 0.0f)
				{
					return Value;
				}

				// With no room for the window between Start and the top of the arc, Stop plays to the end rather than
				// landing at or before Start.
				const float MinStopSeconds = Entry.StartTime + MinWindowSeconds;
				return MinStopSeconds > Spec.MaxValue ? 0.0f : FMath::Clamp(Value, MinStopSeconds, Spec.MaxValue);
			}

			case EKnob::Attack:
				return FMath::Clamp(Value, 0.0f, FMath::Max(0.0f, EndSeconds - Entry.StartTime - FMath::Max(0.0f, Entry.DecayTime)));

			case EKnob::Decay:
				return FMath::Clamp(Value, 0.0f, FMath::Max(0.0f, EndSeconds - Entry.StartTime - FMath::Max(0.0f, Entry.AttackTime)));

			default:
				return Value;
		}
	}

	FSoundContainerEntryPlaybackData GetEditableEntryTimes(const FContainerView& View, const int32 EntryIndex)
	{
		const FSoundContainerEntryPlaybackData* Entry = View.Sounds.GetEntryData<FSoundContainerEntryPlaybackData>(EntryIndex);
		FSoundContainerEntryPlaybackData Times = Entry ? *Entry : FSoundContainerEntryPlaybackData();
		const auto CountsAsNone = [&View, EntryIndex](const EKnob Knob)
		{
			return !IsKnobApplied(View, Knob) || IsKnobBound(View, FKnobTarget{ .Knob = Knob, .EntryIndex = EntryIndex });
		};

		if (CountsAsNone(EKnob::Start))
		{
			Times.StartTime = 0.0f;
		}
		if (CountsAsNone(EKnob::Stop))
		{
			Times.StopTime = 0.0f;
		}
		if (CountsAsNone(EKnob::Attack))
		{
			Times.AttackTime = 0.0f;
		}
		if (CountsAsNone(EKnob::Decay))
		{
			Times.DecayTime = 0.0f;
		}
		return Times;
	}

	TArray<FAssetData> FindWavesToAdd(const FContainerView& View, TConstArrayView<FAssetData> Assets)
	{
		TSet<FSoftObjectPath> HeldPaths;
		for (const FSoundContainerEntry& Entry : View.Sounds.SoundData)
		{
			if (!Entry.SoundWave.IsNull())
			{
				// The stored path, and the loaded object's, which a redirect from a renamed asset leads to.
				HeldPaths.Add(Entry.SoundWave.ToSoftObjectPath());
				if (const USoundWave* Loaded = Entry.SoundWave.Get())
				{
					HeldPaths.Add(FSoftObjectPath(Loaded));
				}
			}
		}

		TArray<FAssetData> WavesToAdd;
		for (const FAssetData& Asset : Assets)
		{
			bool bIsAlreadyHeld = false;
			if (IsWaveAsset(Asset))
			{
				HeldPaths.Add(Asset.GetSoftObjectPath(), &bIsAlreadyHeld);
				if (!bIsAlreadyHeld)
				{
					WavesToAdd.Add(Asset);
				}
			}
		}

		return WavesToAdd;
	}

	FText FormatKnobRandomOffset(const FKnobSpec& Spec, float Offset)
	{
		const int32 FractionalDigits = CardModelPrivate::GetFractionalDigits(Spec);
		const FNumberFormattingOptions Format = FNumberFormattingOptions()
			.SetUseGrouping(false)
			.SetMinimumFractionalDigits(FractionalDigits)
			.SetMaximumFractionalDigits(FractionalDigits);

		return FText::Format(LOCTEXT("KnobRandomOffset", "\u00B1{0} {1}"), FText::AsNumber(FMath::Max(0.0f, Offset), &Format), Spec.Units);
	}

	FText FormatKnobValue(const FKnobSpec& Spec, float Value)
	{
		if (IsKnobBypassed(Spec, Value))
		{
			return Spec.BypassText;
		}

		const int32 FractionalDigits = CardModelPrivate::GetFractionalDigits(Spec);
		const FNumberFormattingOptions Format = FNumberFormattingOptions()
			.SetUseGrouping(false)
			.SetMinimumFractionalDigits(FractionalDigits)
			.SetMaximumFractionalDigits(FractionalDigits);

		// Adding zero turns a negative zero, which would print with its sign, into a positive one.
		return FText::Format(LOCTEXT("KnobValue", "{0} {1}"), FText::AsNumber(Value + 0.0f, &Format), Spec.Units);
	}

	TOptional<FKnobTarget> GetBankKnobTarget(const FContainerView& View, EKnob Knob)
	{
		if (!IsKnobAppliedByRules(View, Knob))
		{
			return { };
		}

		if (!IsTimeKnob(Knob))
		{
			return FKnobTarget{ .Knob = Knob, .EntryIndex = INDEX_NONE };
		}

		if (View.Sounds.IsMode<FSoundContainerMode_Selector>())
		{
			return { };
		}

		return FKnobTarget{ .Knob = Knob, .EntryIndex = 0 };
	}

	TArray<const USoundWave*> GetCardWaves(const FContainerView& View)
	{
		TArray<const USoundWave*> Waves;
		if (View.Sounds.IsMode<FSoundContainerMode_Selector>())
		{
			for (int32 Index = 0; Index < View.Sounds.SoundData.Num(); ++Index)
			{
				if (const USoundWave* Wave = GetEntryWave(View, Index))
				{
					Waves.Add(Wave);
				}
			}
		}
		else if (const USoundWave* Sound = LoadSound(View))
		{
			Waves.Add(Sound);
		}

		return Waves;
	}

	const USoundWave* GetEntryWave(const FContainerView& View, int32 Index)
	{
		const TArray<FSoundContainerEntry>& Entries = View.Sounds.SoundData;
		return Entries.IsValidIndex(Index) ? UE::SoundContainer::LoadEntryWave(Entries[Index]) : nullptr;
	}

	float GetKnobDefaultValue(EKnob Knob)
	{
		return FSoundContainerEntryPlaybackData().*CardModelPrivate::GetKnobField(Knob).Entry;
	}

	EKnob GetKnobForLaneHandle(EWaveformLaneHandle Handle)
	{
		constexpr EKnob Knobs[] = { EKnob::Attack, EKnob::Decay, EKnob::Volume, EKnob::Start, EKnob::Stop };
		static_assert(UE_ARRAY_COUNT(Knobs) == static_cast<int32>(EWaveformLaneHandle::WindowEnd) + 1, "Knobs are indexed by EWaveformLaneHandle");

		return Knobs[static_cast<int32>(Handle)];
	}

	FName GetKnobPropertyPath(FName ContainerPath, const FKnobTarget& Target)
	{
		return CardModelPrivate::MakeValuePath(ContainerPath, Target.EntryIndex, CardModelPrivate::GetKnobField(Target.Knob).FieldName);
	}

	FName GetWavePropertyPath(FName ContainerPath, int32 EntryIndex)
	{
		TStringBuilder<128> Path;
		Path << CardModelPrivate::MakeEntryPath(ContainerPath, EntryIndex) << TEXT('.') << GET_MEMBER_NAME_CHECKED(FSoundContainerEntry, SoundWave);
		return FName(Path);
	}

	const FProperty* GetKnobProperty(const FKnobTarget& Target)
	{
		const UScriptStruct* DataStruct = Target.EntryIndex == INDEX_NONE ? FSoundContainerPlaybackData::StaticStruct() : FSoundContainerEntryPlaybackData::StaticStruct();
		return DataStruct->FindPropertyByName(CardModelPrivate::GetKnobField(Target.Knob).FieldName);
	}

	TOptional<FVector2f> GetKnobRandomArcSpan(const FKnobSpec& Spec, float Value, float Offset)
	{
		// If the filter is bypassed, then a play leaves it so, and there is no span to show.
		if (!(Offset > 0.0f) || IsKnobBypassed(Spec, Value))
		{
			return { };
		}

		const FKnobSpec Unbypassed = CardModelPrivate::WithoutBypass(Spec);
		const float Low = KnobValueToArcPosition(Unbypassed, Value - Offset);
		const float High = KnobValueToArcPosition(Unbypassed, Value + Offset);
		return High > Low ? FVector2f(Low, High) : TOptional<FVector2f>();
	}

	FKnobSpec GetKnobSpec(EKnob Knob, float TimeLimitSeconds, bool bStacked)
	{
		FKnobSpec Spec;
		Spec.Knob = Knob;

		switch (Knob)
		{
			case EKnob::Volume:
				Spec.Caption = LOCTEXT("VolumeKnobCaption", "Volume");
				Spec.Tooltip = bStacked
					? LOCTEXT("StackedVolumeKnobTooltip", "This wave's level, added to the shared Volume.")
					: LOCTEXT("VolumeKnobTooltip", "Level of the sound.");
				Spec.Units = LOCTEXT("DecibelUnits", "dB");
				Spec.Scale = EKnobScale::Decibels;
				Spec.MinValue = -60.0f;
				Spec.MaxValue = 6.0f;
				break;

			case EKnob::Pitch:
				Spec.Caption = LOCTEXT("PitchKnobCaption", "Pitch");
				Spec.Tooltip = bStacked
					? LOCTEXT("StackedPitchKnobTooltip", "This wave's pitch shift in semitones, added to the shared Pitch. Playback speeds up or slows down with it, and so do the window and the fades.")
					: LOCTEXT("PitchKnobTooltip", "Pitch shift in semitones. Playback speeds up or slows down with it, and so do the window and the fades.");
				Spec.Units = LOCTEXT("SemitoneUnits", "st");
				Spec.MinValue = -24.0f;
				Spec.MaxValue = 24.0f;
				break;

			case EKnob::LowPass:
				Spec.Caption = LOCTEXT("LowPassKnobCaption", "Low Pass");
				Spec.Tooltip = bStacked
					? LOCTEXT("StackedLowPassKnobTooltip", "This wave's low-pass cutoff: the lower of it and the shared Low Pass applies. The top of the arc bypasses this one.")
					: LOCTEXT("LowPassKnobTooltip", "Low-pass filter cutoff. The top of the arc bypasses the filter.");
				Spec.Units = LOCTEXT("HertzUnits", "Hz");
				Spec.Scale = EKnobScale::Frequency;
				Spec.MinValue = 200.0f;
				Spec.MaxValue = 20000.0f;
				Spec.BypassEnd = EKnobBypassEnd::Max;
				Spec.BypassText = LOCTEXT("FilterBypassed", "off");
				break;

			case EKnob::HighPass:
				Spec.Caption = LOCTEXT("HighPassKnobCaption", "High Pass");
				Spec.Tooltip = bStacked
					? LOCTEXT("StackedHighPassKnobTooltip", "This wave's high-pass cutoff: the higher of it and the shared High Pass applies. The bottom of the arc bypasses this one.")
					: LOCTEXT("HighPassKnobTooltip", "High-pass filter cutoff. The bottom of the arc bypasses the filter.");
				Spec.Units = LOCTEXT("HertzUnits", "Hz");
				Spec.Scale = EKnobScale::Frequency;
				Spec.MinValue = 20.0f;
				Spec.MaxValue = 8000.0f;
				Spec.BypassEnd = EKnobBypassEnd::Min;
				Spec.BypassText = LOCTEXT("FilterBypassed", "off");
				break;

			case EKnob::Attack:
				Spec.Caption = LOCTEXT("AttackKnobCaption", "Attack");
				Spec.Tooltip = LOCTEXT("AttackKnobTooltip", "Fade in from Start. A change is heard the next time the event plays.");
				Spec.Units = LOCTEXT("SecondUnits", "s");
				Spec.MaxValue = TimeLimitSeconds;
				break;

			case EKnob::Decay:
				Spec.Caption = LOCTEXT("DecayKnobCaption", "Decay");
				Spec.Tooltip = LOCTEXT("DecayKnobTooltip", "Fade out up to Stop, or the end of the wave, whether or not the sound is stopped.");
				Spec.Units = LOCTEXT("SecondUnits", "s");
				Spec.MaxValue = TimeLimitSeconds;
				break;

			case EKnob::Release:
				Spec.Caption = LOCTEXT("ReleaseKnobCaption", "Release");
				Spec.Tooltip = LOCTEXT("ReleaseKnobTooltip", "Fade taken when the sound is stopped, unless the Stop Source action sets its own. A change applies to the next stop.");
				Spec.Units = LOCTEXT("SecondUnits", "s");
				Spec.MaxValue = TimeLimitSeconds;
				break;

			case EKnob::Start:
				Spec.Caption = LOCTEXT("StartKnobCaption", "Start");
				Spec.Tooltip = LOCTEXT("StartKnobTooltip", "Where in the wave playback begins. A change is heard the next time the event plays.");
				Spec.Units = LOCTEXT("SecondUnits", "s");
				Spec.MaxValue = TimeLimitSeconds;
				break;

			case EKnob::Stop:
				Spec.Caption = LOCTEXT("StopKnobCaption", "Stop");
				Spec.Tooltip = LOCTEXT("StopKnobTooltip", "Where in the wave playback ends. The top of the arc plays to the end.");
				Spec.Units = LOCTEXT("SecondUnits", "s");
				// Above zero, which is the top of the arc's "end", so the bottom stops just after the wave's start.
				Spec.MinValue = WaveformLaneMinWindowSeconds;
				Spec.MaxValue = TimeLimitSeconds;
				Spec.BypassEnd = EKnobBypassEnd::Max;
				Spec.BypassText = LOCTEXT("StopAtEnd", "end");
				break;
		}

		return Spec;
	}

	float GetKnobTimeLimit(const FContainerView& View, int32 EntryIndex)
	{
		if (EntryIndex != INDEX_NONE)
		{
			return GetWaveTimeLimit(GetEntryWave(View, EntryIndex));
		}

		float LongestSeconds = 0.0f;
		for (const USoundWave* Wave : GetCardWaves(View))
		{
			LongestSeconds = FMath::Max(LongestSeconds, Wave->Duration);
		}
		return LongestSeconds > 0.0f ? LongestSeconds : CardModelPrivate::DefaultTimeLimitSeconds;
	}

	float GetWaveTimeLimit(const USoundWave* Wave)
	{
		return Wave && Wave->Duration > 0.0f ? Wave->Duration : CardModelPrivate::DefaultTimeLimitSeconds;
	}

	FKnobTarget GetLaneHandleTarget(const FContainerView& View, EWaveformLaneHandle Handle, int32 EntryIndex)
	{
		const EKnob Knob = GetKnobForLaneHandle(Handle);
		const bool bEditsSharedLevel = Knob == EKnob::Volume && !View.Sounds.IsMode<FSoundContainerMode_Selector>();
		return FKnobTarget{ .Knob = Knob, .EntryIndex = bEditsSharedLevel ? INDEX_NONE : EntryIndex };
	}

	TArray<const UScriptStruct*> GetSelectorRuleTypes()
	{
		static const FName AbstractName = "Abstract";
		static const FName HiddenName = "Hidden";

		const UScriptStruct* SelectorStruct = FSoundContainerMode_Selector::StaticStruct();
		TArray<const UScriptStruct*> RuleTypes;
		for (TObjectIterator<UScriptStruct> StructIt; StructIt; ++StructIt)
		{
			const UScriptStruct* CandidateStruct = *StructIt;
			if (CandidateStruct->IsChildOf(SelectorStruct) && !CandidateStruct->HasMetaData(AbstractName) && !CandidateStruct->HasMetaData(HiddenName))
			{
				RuleTypes.Add(CandidateStruct);
			}
		}

		RuleTypes.Sort([](const UScriptStruct& A, const UScriptStruct& B)
		{
			return A.GetDisplayNameText().CompareTo(B.GetDisplayNameText()) < 0;
		});
		return RuleTypes;
	}

	FName GetSoundPropertyPath(const FContainerView& View)
	{
		return GetWavePropertyPath(View.ContainerPath, 0);
	}

	USoundWave* LoadSound(const FContainerView& View)
	{
		const FSoundContainer& Sounds = View.Sounds;
		return Sounds.IsMode<FSoundContainerMode_Single>() && !Sounds.SoundData.IsEmpty() ? UE::SoundContainer::LoadEntryWave(Sounds.SoundData[0]) : nullptr;
	}

	const FAssetData* FindReplacementWave(const FContainerView& View, const int32 EntryIndex, TConstArrayView<FAssetData> Assets, const bool bIsReadOnly)
	{
		if (bIsReadOnly || !View.Sounds.IsMode<FSoundContainerMode_Selector>() || !View.Sounds.SoundData.IsValidIndex(EntryIndex)
			|| !FindBoundParameter(View, GetWavePropertyPath(View.ContainerPath, EntryIndex)).IsNone())
		{
			return nullptr;
		}

		for (const FAssetData& Asset : Assets)
		{
			if (IsWaveAsset(Asset))
			{
				return &Asset;
			}
		}
		return nullptr;
	}

	bool HasLane(const FContainerView& View)
	{
		if (!View.Sounds.IsMode<FSoundContainerMode_Selector>())
		{
			return CardModelPrivate::IsHeldWave(CardModelPrivate::GetResidentSound(View));
		}

		for (const FSoundContainerEntry& Entry : View.Sounds.SoundData)
		{
			if (CardModelPrivate::IsHeldWave(Entry.SoundWave.Get()))
			{
				return true;
			}
		}
		return false;
	}

	FName FindBoundParameter(const FContainerView& View, FName PropertyPath, FName* OutBoundPath)
	{
		return View.Bindings.FindBoundParameter ? View.Bindings.FindBoundParameter(PropertyPath, OutBoundPath) : NAME_None;
	}

	bool IsKnobBound(const FContainerView& View, const FKnobTarget& Target)
	{
		return !FindBoundParameter(View, GetKnobPropertyPath(View.ContainerPath, Target)).IsNone();
	}

	bool IsKnobApplied(const FContainerView& View, EKnob Knob)
	{
		return IsKnobAppliedByRules(View, Knob)
			&& CardModelPrivate::AppliesEntryValue(View.Sounds, CardModelPrivate::GetKnobField(Knob).FieldName);
	}

	bool IsKnobAppliedByRules(const FContainerView& View, EKnob Knob)
	{
		const FSoundContainerRules* Rules = View.Rules;
		if (Knob == EKnob::Stop)
		{
			return !Rules || Rules->bAppliesWindowEnd;
		}

		if (Knob == EKnob::Decay)
		{
			return !Rules || Rules->bAppliesFadeOut;
		}

		if (Knob == EKnob::Release)
		{
			return !Rules || Rules->bAppliesRelease;
		}

		return true;
	}

	bool IsKnobBypassed(const FKnobSpec& Spec, float Value)
	{
		return Spec.BypassEnd != EKnobBypassEnd::None && Value <= 0.0f;
	}

	bool IsKnobEdited(const FSoundContainer& Sounds, const FKnobTarget& Target)
	{
		return !FMath::IsNearlyEqual(ReadKnobValue(Sounds, Target), GetKnobDefaultValue(Target.Knob));
	}

	bool IsWaveAsset(const FAssetData& Asset)
	{
		return Asset.AssetClassPath == USoundWave::StaticClass()->GetClassPathName();
	}

	bool IsSoundBound(const FContainerView& View)
	{
		return !FindBoundParameter(View, GetSoundPropertyPath(View)).IsNone();
	}

	bool IsContainerBound(const FContainerView& View)
	{
		// The container's own path, which the search for a binding starts and ends at.
		return !FindBoundParameter(View, View.ContainerPath).IsNone();
	}

	bool IsEntryBound(const FContainerView& View, int32 EntryIndex)
	{
		// The entry's own path, "<Container>.SoundData[N]", or one under it, such as its wave's or a value's.
		return View.Bindings.IsBoundWithin && View.Bindings.IsBoundWithin(CardModelPrivate::MakeEntryPath(View.ContainerPath, EntryIndex));
	}

	bool IsKnobHeldAtDefault(const FContainerView& View, const FKnobTarget& Target)
	{
		if (Target.EntryIndex == INDEX_NONE)
		{
			return false;
		}

		// A binding of the wave's own, not one on what holds the wave.
		const FName WavePath = GetWavePropertyPath(View.ContainerPath, Target.EntryIndex);
		FName BoundPath;
		return !FindBoundParameter(View, WavePath, &BoundPath).IsNone() && BoundPath == WavePath;
	}

	bool IsKnobRandomized(const FSoundContainer& Sounds, const FKnobTarget& Target)
	{
		const CardModelPrivate::FKnobRandomField& Field = CardModelPrivate::GetKnobRandomField(Target.Knob);
		if (Target.EntryIndex == INDEX_NONE)
		{
			const FSoundContainerPlaybackData* Shared = Sounds.ContainerData.GetPtr<FSoundContainerPlaybackData>();
			return Field.SharedFlag && Shared && (Shared->*Field.SharedFlag || Shared->*Field.SharedOffset > 0.0f);
		}

		const FSoundContainerEntryPlaybackData* Entry = Sounds.GetEntryData<FSoundContainerEntryPlaybackData>(Target.EntryIndex);
		return Entry && (Entry->*Field.EntryFlag || Entry->*Field.EntryOffset > 0.0f);
	}

	bool IsTimeKnob(EKnob Knob)
	{
		return Knob == EKnob::Attack || Knob == EKnob::Decay || Knob == EKnob::Release || Knob == EKnob::Start || Knob == EKnob::Stop;
	}

	float KnobValueToArcPosition(const FKnobSpec& Spec, float Value)
	{
		if (IsKnobBypassed(Spec, Value))
		{
			return Spec.BypassEnd == EKnobBypassEnd::Min ? 0.0f : 1.0f;
		}

		const float ClampedValue = FMath::Clamp(Value, Spec.MinValue, Spec.MaxValue);
		float Position = 0.0f;
		if (Spec.Scale == EKnobScale::Decibels)
		{
			Position = FMath::GetRangePct(::Audio::ConvertToLinear(Spec.MinValue), ::Audio::ConvertToLinear(Spec.MaxValue), ::Audio::ConvertToLinear(ClampedValue));
		}
		else if (Spec.Scale == EKnobScale::Frequency)
		{
			Position = FMath::Loge(ClampedValue / Spec.MinValue) / FMath::Loge(Spec.MaxValue / Spec.MinValue);
		}
		else
		{
			Position = FMath::GetRangePct(Spec.MinValue, Spec.MaxValue, ClampedValue);
		}

		return FMath::Clamp(Position, 0.0f, 1.0f);
	}

	float LaneHandleValueToKnobValue(EWaveformLaneHandle Handle, float Value, float LevelOffsetDecibels, float LevelAtPressDecibels)
	{
		if (Handle == EWaveformLaneHandle::Level)
		{
			const FKnobSpec Volume = GetKnobSpec(EKnob::Volume, 0.0f);
			return FMath::Clamp(::Audio::ConvertToDecibels(Value) - LevelOffsetDecibels, Volume.MinValue, FMath::Max(Volume.MaxValue, LevelAtPressDecibels));
		}

		return Handle == EWaveformLaneHandle::WindowEnd ? FMath::Max(0.0f, Value) : Value;
	}

	FWaveformLaneEnvelope MakeLaneEnvelope(const FSoundContainer& Sounds, int32 EntryIndex, bool bStacked)
	{
		const FSoundContainerPlaybackData* SharedValues = Sounds.ContainerData.GetPtr<FSoundContainerPlaybackData>();
		const FSoundContainerEntryPlaybackData* EntryValues = Sounds.GetEntryData<FSoundContainerEntryPlaybackData>(EntryIndex);
		const FSoundContainerPlaybackData Shared = SharedValues ? *SharedValues : FSoundContainerPlaybackData();
		const FSoundContainerEntryPlaybackData Entry = EntryValues ? *EntryValues : FSoundContainerEntryPlaybackData();

		FWaveformLaneEnvelope Envelope;
		Envelope.EndSeconds = Entry.StopTime > 0.0f ? Entry.StopTime : -1.0f;
		Envelope.FadeInSeconds = FMath::Max(0.0f, Entry.AttackTime);
		Envelope.FadeOutSeconds = FMath::Max(0.0f, Entry.DecayTime);
		Envelope.LevelLinear = ::Audio::ConvertToLinear(bStacked ? UE::SoundContainer::StackDecibels(Shared.Volume, Entry.Volume) : Shared.Volume);
		Envelope.StartSeconds = FMath::Max(0.0f, Entry.StartTime);
		return Envelope;
	}

	FWaveformLaneEnvelope MakeCardLaneEnvelope(const FContainerView& View, int32 EntryIndex)
	{
		FWaveformLaneEnvelope Envelope = MakeLaneEnvelope(View.Sounds, EntryIndex, View.Sounds.IsMode<FSoundContainerMode_Selector>());
		if (!IsKnobApplied(View, EKnob::Stop))
		{
			Envelope.EndSeconds = -1.0f;
			Envelope.bHasWindowEnd = false;
		}

		if (!IsKnobApplied(View, EKnob::Decay))
		{
			Envelope.FadeOutSeconds = 0.0f;
			Envelope.bHasFadeOut = false;
		}

		Envelope.bPlaysBeforeStart = View.Sounds.PlaybackMode == ESoundContainerPlaybackMode::Loop;
		return Envelope;
	}

	TOptional<float> ParseKnobRandomOffset(const FKnobSpec& Spec, const FText& Text)
	{
		// If the text starts with the sign the readout shows, or a plus typed in its place, then the sign comes off first, since
		// the number reader takes neither. A minus stays for the reader, and the size is the offset.
		FString Input = Text.ToString().TrimStartAndEnd();
		if (Input.StartsWith(TEXT("\u00B1")) || Input.StartsWith(TEXT("+")))
		{
			Input.RightChopInline(1);
		}

		const TOptional<float> Value = ParseKnobValue(CardModelPrivate::WithoutBypass(Spec), FText::FromString(Input));
		return Value.IsSet() ? FMath::Abs(*Value) : TOptional<float>();
	}

	TOptional<float> ParseKnobValue(const FKnobSpec& Spec, const FText& Text)
	{
		FString Input = Text.ToString().TrimStartAndEnd();
		if (Spec.BypassEnd != EKnobBypassEnd::None && Input.Equals(Spec.BypassText.ToString(), ESearchCase::IgnoreCase))
		{
			return 0.0f;
		}

		const FString Units = Spec.Units.ToString();
		if (!Units.IsEmpty() && Input.EndsWith(Units, ESearchCase::IgnoreCase))
		{
			Input.LeftChopInline(Units.Len());
			Input.TrimEndInline();
		}

		// The current culture's format, as FormatKnobValue writes it, then the invariant one, so a point typed in a comma
		// culture still reads as a decimal point.
		const FDecimalNumberFormattingRules& CultureRules = FInternationalization::Get().GetCurrentCulture()->GetDecimalNumberFormattingRules();
		float Value = 0.0f;
		if (Input.IsEmpty()
			|| !(CardModelPrivate::TryParseWholeNumber(Input, CultureRules, Value)
				|| CardModelPrivate::TryParseWholeNumber(Input, FastDecimalFormat::GetCultureAgnosticFormattingRules(), Value)))
		{
			return { };
		}

		return Value;
	}

	float ReadKnobRandomOffset(const FSoundContainer& Sounds, const FKnobTarget& Target)
	{
		const CardModelPrivate::FKnobRandomField& Field = CardModelPrivate::GetKnobRandomField(Target.Knob);
		if (Target.EntryIndex == INDEX_NONE)
		{
			const FSoundContainerPlaybackData* Shared = Sounds.ContainerData.GetPtr<FSoundContainerPlaybackData>();
			return Field.SharedOffset && Shared ? Shared->*Field.SharedOffset : 0.0f;
		}

		const FSoundContainerEntryPlaybackData* Entry = Sounds.GetEntryData<FSoundContainerEntryPlaybackData>(Target.EntryIndex);
		return Entry ? Entry->*Field.EntryOffset : 0.0f;
	}

	float ReadKnobValue(const FSoundContainer& Sounds, const FKnobTarget& Target)
	{
		const CardModelPrivate::FKnobField& Field = CardModelPrivate::GetKnobField(Target.Knob);
		if (Target.EntryIndex == INDEX_NONE)
		{
			const FSoundContainerPlaybackData* Shared = Sounds.ContainerData.GetPtr<FSoundContainerPlaybackData>();
			return Field.Shared && Shared ? Shared->*Field.Shared : GetKnobDefaultValue(Target.Knob);
		}

		const FSoundContainerEntryPlaybackData* Entry = Sounds.GetEntryData<FSoundContainerEntryPlaybackData>(Target.EntryIndex);
		return Entry ? Entry->*Field.Entry : GetKnobDefaultValue(Target.Knob);
	}

	ESoundDrop ResolveSoundDrop(const FContainerView& View, TConstArrayView<FAssetData> Assets, bool bIsReadOnly)
	{
		// If a binding drives the whole container, then a drop adds nothing, since the binding supplies every entry.
		if (bIsReadOnly || IsContainerBound(View))
		{
			return ESoundDrop::None;
		}

		if (View.Sounds.IsMode<FSoundContainerMode_Single>())
		{
			// Several waves would make a selector whose first entry keeps the binding, where the card no longer shows it.
			if (IsSoundBound(View))
			{
				return ESoundDrop::None;
			}

			if (Assets.Num() == 1)
			{
				return IsWaveAsset(Assets[0]) ? ESoundDrop::SetSound : ESoundDrop::None;
			}
		}

		return FindWavesToAdd(View, Assets).IsEmpty() ? ESoundDrop::None : ESoundDrop::AddWaves;
	}

	void ScaleEntryTimeValues(const FContainerView& View, FSoundContainer& Sounds, const int32 EntryIndex, const float OldSeconds, const float NewSeconds)
	{
		if (!(OldSeconds > 0.0f) || !(NewSeconds > 0.0f) || OldSeconds == NewSeconds || !Sounds.SoundData.IsValidIndex(EntryIndex))
		{
			return;
		}

		// If a value is zero, then it stays so without a write, since scaling leaves it there, so an entry without playback
		// values of its own gains none.
		const float Ratio = NewSeconds / OldSeconds;
		for (const EKnob Knob : { EKnob::Attack, EKnob::Decay, EKnob::Release, EKnob::Start, EKnob::Stop })
		{
			const FKnobTarget Target{ .Knob = Knob, .EntryIndex = EntryIndex };
			const float Value = ReadKnobValue(Sounds, Target);
			if (Value != 0.0f && !IsKnobBound(View, Target))
			{
				WriteKnobValue(Sounds, Target, Value * Ratio);
			}

			// The random offset keeps its share of the wave too, so the span a play picks within covers the same part of the new
			// wave.
			const float Offset = ReadKnobRandomOffset(Sounds, Target);
			if (Offset != 0.0f)
			{
				WriteKnobRandomOffset(Sounds, Target, Offset * Ratio);
			}
		}
	}

	namespace CardModelPrivate
	{
		// Makes Sound the one sound of Sounds in Single mode, under View's rules. View is the view of Sounds, whose
		// bindings keep the values they drive. Writes nothing for a wave the container does not hold.
		void SetOnlySound(const FContainerView& View, FSoundContainer& Sounds, USoundWave* Sound)
		{
			if (Sound && !UE::SoundContainer::CanHoldWave(*Sound))
			{
				return;
			}

			// A clear empties the one entry rather than removing it, so a binding on it keeps an entry to drive, and the entry
			// keeps the values it played with.
			FSoundContainerEntry Entry = Sounds.SoundData.IsEmpty() ? FSoundContainerEntry() : Sounds.SoundData[0];
			const USoundWave* OldWave = Entry.SoundWave.IsNull() ? nullptr : Entry.SoundWave.LoadSynchronous();
			Entry.SoundWave = Sound;
			Sounds.Mode.InitializeAs<FSoundContainerMode_Single>();
			Sounds.SoundData = { MoveTemp(Entry) };

			// If the view has no rules, then rules without data types conform the container, since those change nothing, as a
			// view without rules does; the container still clears a wave it does not hold.
			Sounds.Conform(View.Rules ? *View.Rules : FSoundContainerRules());

			// A wave in place of a wave, or of no sound, keeps the window, fades and release where they were on the knobs, which
			// span the old wave, or with no sound the default limit (see GetWaveTimeLimit).
			if (Sound && (!OldWave || CardModelPrivate::IsHeldWave(OldWave)))
			{
				ScaleEntryTimeValues(View, Sounds, 0, GetWaveTimeLimit(OldWave), Sound->Duration);
			}
		}
	} // namespace CardModelPrivate

	void ApplySound(FSoundContainer& Sounds, USoundWave* Sound)
	{
		CardModelPrivate::SetOnlySound(FContainerView(Sounds), Sounds, Sound);
	}

	void ApplySound(const FContainerView& View, FSoundContainer& Sounds, USoundWave* Sound)
	{
		CardModelPrivate::SetOnlySound(View, Sounds, Sound);
	}

	void SwitchMode(const FContainerView& View, FSoundContainer& Sounds, const UScriptStruct& ModeType)
	{
		const FSoundContainerRules* Rules = View.Rules;
		if (!Rules)
		{
			return;
		}

		const bool bWasSingleMode = Sounds.IsMode<FSoundContainerMode_Single>();
		if (Sounds.Mode.GetScriptStruct() != &ModeType)
		{
			TInstancedStruct<FSoundContainerMode> NewMode;
			NewMode.InitializeAsScriptStruct(&ModeType);
			Sounds.SetMode(MoveTemp(NewMode), *Rules);
		}
		else
		{
			Sounds.Conform(*Rules);
		}

		// Single mode's entry is left empty by a clear, and conforming clears a wave the container does not hold in
		// place; either would stay first in the selector as a row that never plays.
		TArray<FSoundContainerEntry>& Entries = Sounds.SoundData;
		if (bWasSingleMode && Sounds.IsMode<FSoundContainerMode_Selector>() && Entries.Num() == 1 && Entries[0].SoundWave.IsNull()
			&& !IsEntryBound(View, 0))
		{
			Entries.Reset();
		}
	}

	void WriteEntryWave(const FContainerView& View, FSoundContainer& Sounds, int32 Index, USoundWave* Wave)
	{
		if (!Sounds.SoundData.IsValidIndex(Index))
		{
			return;
		}

		if (Wave && !UE::SoundContainer::CanHoldWave(*Wave))
		{
			return;
		}

		FSoundContainerEntry& Entry = Sounds.SoundData[Index];
		const USoundWave* OldWave = Entry.SoundWave.IsNull() ? nullptr : Entry.SoundWave.LoadSynchronous();
		Entry.SoundWave = Wave;

		// The new wave keeps the window, fades and release where they were on the knobs, over the old wave or, for an entry with
		// none, the default limit.
		if (Wave && (!OldWave || CardModelPrivate::IsHeldWave(OldWave)))
		{
			ScaleEntryTimeValues(View, Sounds, Index, GetWaveTimeLimit(OldWave), Wave->Duration);
		}
	}

	TArray<USoundWave*> FindNewWaves(const FContainerView& View, TConstArrayView<USoundWave*> Waves)
	{
		TArray<USoundWave*> NewWaves;
		for (USoundWave* Wave : Waves)
		{
			// By the loaded object too, which a redirect from a renamed asset leads to where the stored path does not.
			const bool bIsHeld = Algo::AnyOf(View.Sounds.SoundData, [Wave](const FSoundContainerEntry& Entry)
			{
				return Entry.SoundWave.Get() == Wave || Entry.SoundWave.ToSoftObjectPath() == FSoftObjectPath(Wave);
			});
			if (CardModelPrivate::IsHeldWave(Wave) && !bIsHeld && !NewWaves.Contains(Wave))
			{
				NewWaves.Add(Wave);
			}
		}
		return NewWaves;
	}

	void WriteKnobRandomized(FSoundContainer& Sounds, const FKnobTarget& Target, bool bRandomize)
	{
		// If randomizing stops, then the offset goes back to zero too, since a play reads only the offset.
		const CardModelPrivate::FKnobRandomField& Field = CardModelPrivate::GetKnobRandomField(Target.Knob);
		if (Target.EntryIndex == INDEX_NONE)
		{
			if (Field.SharedFlag)
			{
				FSoundContainerPlaybackData& Shared = CardModelPrivate::FindOrMakeSharedValues(Sounds);
				Shared.*Field.SharedFlag = bRandomize;
				if (!bRandomize)
				{
					Shared.*Field.SharedOffset = 0.0f;
				}
			}
		}
		else if (FSoundContainerEntryPlaybackData* Entry = CardModelPrivate::FindOrMakeEntryValues(Sounds, Target.EntryIndex))
		{
			Entry->*Field.EntryFlag = bRandomize;
			if (!bRandomize)
			{
				Entry->*Field.EntryOffset = 0.0f;
			}
		}
	}

	void WriteKnobRandomOffset(FSoundContainer& Sounds, const FKnobTarget& Target, float Offset)
	{
		const CardModelPrivate::FKnobRandomField& Field = CardModelPrivate::GetKnobRandomField(Target.Knob);
		const float FieldOffset = FMath::Max(0.0f, Offset);
		if (Target.EntryIndex == INDEX_NONE)
		{
			if (Field.SharedOffset)
			{
				CardModelPrivate::FindOrMakeSharedValues(Sounds).*Field.SharedOffset = FieldOffset;
			}
		}
		else if (FSoundContainerEntryPlaybackData* Entry = CardModelPrivate::FindOrMakeEntryValues(Sounds, Target.EntryIndex))
		{
			Entry->*Field.EntryOffset = FieldOffset;
		}
	}

	void WriteKnobValue(FSoundContainer& Sounds, const FKnobTarget& Target, float Value)
	{
		const CardModelPrivate::FKnobField& Field = CardModelPrivate::GetKnobField(Target.Knob);
		const float FieldValue = CardModelPrivate::ClampToField(Target.Knob, Value);
		if (Target.EntryIndex == INDEX_NONE)
		{
			if (Field.Shared)
			{
				CardModelPrivate::FindOrMakeSharedValues(Sounds).*Field.Shared = FieldValue;
			}
		}
		else if (FSoundContainerEntryPlaybackData* Entry = CardModelPrivate::FindOrMakeEntryValues(Sounds, Target.EntryIndex))
		{
			Entry->*Field.Entry = FieldValue;
		}
	}
} // namespace UE::SoundContainer::Editor::CardModel

#undef LOCTEXT_NAMESPACE
