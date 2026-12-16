// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SoundContainer.h"

#include "Algo/AllOf.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/DataValidation.h"
#include "Sound/SoundWave.h"
#include "StructUtils/InstancedStruct.h"
#include "Templates/Tuple.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/UnrealType.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(SoundContainer)

namespace UE::SoundContainer::Private
{
	// Deep enough for any layout that holds a container; stops a struct that holds an instanced struct of its own type.
	constexpr int32 MaxSearchDepth = 16;

	// The wave Entry names, loaded if it is not yet, whether or not the container holds it. Null when it names none or
	// the load fails.
	USoundWave* LoadAnyEntryWave(const FSoundContainerEntry& Entry)
	{
		return Entry.SoundWave.IsNull() ? nullptr : Entry.SoundWave.LoadSynchronous();
	}

	void VisitStruct(const UStruct& Struct, const void* Memory, TFunctionRef<void(const FSoundContainer&)> Func, int32 Depth);

	void VisitValue(const FProperty& Property, const void* Value, TFunctionRef<void(const FSoundContainer&)> Func, int32 Depth)
	{
		if (const FStructProperty* StructProperty = CastField<FStructProperty>(&Property))
		{
			if (StructProperty->Struct == FSoundContainer::StaticStruct())
			{
				Func(*static_cast<const FSoundContainer*>(Value));
			}
			else if (StructProperty->Struct == TBaseStructure<FInstancedStruct>::Get())
			{
				// The instanced value may be a container itself, or hold one among its members.
				const FInstancedStruct& Instanced = *static_cast<const FInstancedStruct*>(Value);
				if (const UScriptStruct* InstancedStruct = Instanced.GetScriptStruct(); InstancedStruct == FSoundContainer::StaticStruct())
				{
					Func(*static_cast<const FSoundContainer*>(static_cast<const void*>(Instanced.GetMemory())));
				}
				else if (InstancedStruct)
				{
					VisitStruct(*InstancedStruct, Instanced.GetMemory(), Func, Depth + 1);
				}
			}
			else if (StructProperty->Struct)
			{
				VisitStruct(*StructProperty->Struct, Value, Func, Depth + 1);
			}
		}
		else if (const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(&Property))
		{
			if (CastField<FStructProperty>(ArrayProperty->Inner))
			{
				FScriptArrayHelper Elements(ArrayProperty, Value);
				for (int32 Index = 0; Index < Elements.Num(); ++Index)
				{
					VisitValue(*ArrayProperty->Inner, Elements.GetRawPtr(Index), Func, Depth + 1);
				}
			}
		}
	}

	void VisitStruct(const UStruct& Struct, const void* Memory, TFunctionRef<void(const FSoundContainer&)> Func, int32 Depth)
	{
		if (!Memory || Depth > MaxSearchDepth)
		{
			return;
		}

		for (TFieldIterator<FProperty> PropertyIterator(&Struct); PropertyIterator; ++PropertyIterator)
		{
			const FProperty* Property = *PropertyIterator;
			for (int32 ArrayIndex = 0; ArrayIndex < Property->ArrayDim; ++ArrayIndex)
			{
				VisitValue(*Property, Property->ContainerPtrToValuePtr<void>(Memory, ArrayIndex), Func, Depth);
			}
		}
	}

#if WITH_EDITOR
	void AddWarning(FDataValidationContext& OutValidationContext, const FText& Message)
	{
		OutValidationContext.AddWarning(Message);
	}
#endif // WITH_EDITOR
} // namespace UE::SoundContainer::Private

int32 FSoundContainerShuffle::Next(TConstArrayView<int32> Candidates, TConstArrayView<uint32> EntryWaveKeys)
{
	const int32 NumCandidates = Candidates.Num();
	if (NumCandidates <= 0)
	{
		return INDEX_NONE;
	}

	const auto MakeSlot = [EntryWaveKeys](int32 Candidate)
	{
		return TPair<int32, uint32>(Candidate, EntryWaveKeys.IsValidIndex(Candidate) ? EntryWaveKeys[Candidate] : 0);
	};

	// Every candidate in the pass with the wave it named, so a slot whose entry is a candidate still names its wave.
	const bool bIsSamePass = Algo::AllOf(Candidates, [this, &MakeSlot](int32 Candidate)
	{
		return Order.Contains(MakeSlot(Candidate));
	});
	if (bIsSamePass)
	{
		while (NextPosition < Order.Num() && !Candidates.Contains(Order[NextPosition].Key))
		{
			++NextPosition;
		}
	}

	if (!bIsSamePass || NextPosition >= Order.Num())
	{
		Order.Reset(NumCandidates);
		for (const int32 Candidate : Candidates)
		{
			Order.Add(MakeSlot(Candidate));
		}

		for (int32 Index = NumCandidates - 1; Index > 0; --Index)
		{
			Order.Swap(Index, FMath::RandRange(0, Index));
		}

		// A later slot naming another wave, swapped to the front, keeps the pass a permutation and moves the repeat out of
		// first place. Entries can share a wave, so a slot naming the same one would not. Without such a slot every
		// candidate names the wave that played last, and the pass begins with it.
		if (NumCandidates > 1 && LastWaveKey.IsSet() && Order[0].Value == LastWaveKey.GetValue())
		{
			TArray<int32, TInlineAllocator<16>> OtherWavePositions;
			for (int32 Position = 1; Position < NumCandidates; ++Position)
			{
				if (Order[Position].Value != LastWaveKey.GetValue())
				{
					OtherWavePositions.Add(Position);
				}
			}

			if (!OtherWavePositions.IsEmpty())
			{
				Order.Swap(0, OtherWavePositions[FMath::RandRange(0, OtherWavePositions.Num() - 1)]);
			}
		}

		NextPosition = 0;
	}

	const TPair<int32, uint32>& Slot = Order[NextPosition++];
	LastWaveKey = Slot.Value;
	return Slot.Key;
}

void FSoundContainerMode::ConformEntries(TArray<FSoundContainerEntry>& Entries) const
{
}

int32 FSoundContainerMode::PickIndex(TConstArrayView<FSoundContainerEntry> Entries, TFunctionRef<FSoundContainerShuffle&()> GetShuffleState) const
{
	return INDEX_NONE;
}

void FSoundContainerMode_Single::ConformEntries(TArray<FSoundContainerEntry>& Entries) const
{
	Entries.SetNum(1);
}

int32 FSoundContainerMode_Single::PickIndex(TConstArrayView<FSoundContainerEntry> Entries, TFunctionRef<FSoundContainerShuffle&()> GetShuffleState) const
{
	return !Entries.IsEmpty() && !Entries[0].SoundWave.IsNull() ? 0 : INDEX_NONE;
}

TArray<int32, TInlineAllocator<16>> FSoundContainerMode_Selector::GetPickableIndices(TConstArrayView<FSoundContainerEntry> Entries)
{
	TArray<int32, TInlineAllocator<16>> Indices;
	for (int32 Index = 0; Index < Entries.Num(); ++Index)
	{
		if (!Entries[Index].SoundWave.IsNull())
		{
			Indices.Add(Index);
		}
	}
	return Indices;
}

int32 FSoundContainerMode_Random::PickIndex(TConstArrayView<FSoundContainerEntry> Entries, TFunctionRef<FSoundContainerShuffle&()> GetShuffleState) const
{
	const TArray<int32, TInlineAllocator<16>> Candidates = GetPickableIndices(Entries);
	return Candidates.IsEmpty() ? INDEX_NONE : Candidates[FMath::RandRange(0, Candidates.Num() - 1)];
}

int32 FSoundContainerMode_Shuffle::PickIndex(TConstArrayView<FSoundContainerEntry> Entries, TFunctionRef<FSoundContainerShuffle&()> GetShuffleState) const
{
	const TArray<int32, TInlineAllocator<16>> Candidates = GetPickableIndices(Entries);
	if (Candidates.IsEmpty())
	{
		return INDEX_NONE;
	}

	TArray<uint32, TInlineAllocator<16>> WaveKeys;
	WaveKeys.Reserve(Entries.Num());
	for (const FSoundContainerEntry& Entry : Entries)
	{
		WaveKeys.Add(UE::SoundContainer::GetWaveKey(Entry));
	}
	return GetShuffleState().Next(Candidates, WaveKeys);
}

#if WITH_EDITOR
void FSoundContainerMode::IsDataValid(TConstArrayView<FSoundContainerEntry> Entries, TFunctionRef<bool(int32 EntryIndex)> IsWaveBound, FDataValidationContext& OutValidationContext) const
{
}

void FSoundContainerMode_Single::IsDataValid(TConstArrayView<FSoundContainerEntry> Entries, TFunctionRef<bool(int32 EntryIndex)> IsWaveBound, FDataValidationContext& OutValidationContext) const
{
	using namespace UE::SoundContainer::Private;

	// The play judges a wave a binding supplies. FSoundContainer::IsDataValid reports a wave the container does not hold.
	const bool bIsBound = !Entries.IsEmpty() && IsWaveBound(0);
	if (!bIsBound && (Entries.IsEmpty() || !LoadAnyEntryWave(Entries[0])))
	{
		AddWarning(OutValidationContext, NSLOCTEXT("SoundContainer", "SoundContainer_NoSound",
			"No sound is assigned; it will not produce audio."));
	}

	if (Entries.Num() > 1)
	{
		AddWarning(OutValidationContext, NSLOCTEXT("SoundContainer", "SoundContainer_ExtraSounds",
			"Single mode plays only its first sound; switch it to a Selector to pick among several."));
	}
}

void FSoundContainerMode_Selector::IsDataValid(TConstArrayView<FSoundContainerEntry> Entries, TFunctionRef<bool(int32 EntryIndex)> IsWaveBound, FDataValidationContext& OutValidationContext) const
{
	using namespace UE::SoundContainer::Private;

	// An entry whose wave a binding supplies counts as one a play can pick, as the play judges the wave it gets. A wave
	// the container does not hold counts as one a play cannot.
	int32 NumEmpty = 0;
	int32 NumPlayable = 0;
	int32 NumUnplayable = 0;
	for (int32 Index = 0; Index < Entries.Num(); ++Index)
	{
		const FSoundContainerEntry& Entry = Entries[Index];
		if (IsWaveBound(Index))
		{
			++NumPlayable;
		}
		else if (Entry.SoundWave.IsNull())
		{
			++NumEmpty;
		}
		else if (UE::SoundContainer::LoadEntryWave(Entry))
		{
			++NumPlayable;
		}
		else
		{
			++NumUnplayable;
		}
	}

	using namespace UE::SoundContainer::Private;
	if (NumPlayable == 0)
	{
		AddWarning(OutValidationContext, NSLOCTEXT("SoundContainer", "SoundContainer_NoPlayableEntries",
			"The Selector has no sound that can play; it will not produce audio."));
		return;
	}

	if (NumEmpty > 0)
	{
		AddWarning(OutValidationContext, NSLOCTEXT("SoundContainer", "SoundContainer_EmptyEntries",
			"The Selector has empty entries; no play picks them."));
	}

	if (NumUnplayable > 0)
	{
		AddWarning(OutValidationContext, NSLOCTEXT("SoundContainer", "SoundContainer_UnplayableEntries",
			"The Selector has sounds that cannot play or cannot load; a play passes over them."));
	}
}
#endif // WITH_EDITOR

void FSoundContainer::Conform(const FSoundContainerRules& Rules)
{
	// The mode conforms first, so no entry it drops, as Single mode drops all but the first, loads its wave for the check
	// below.
	if (const FSoundContainerMode* ContainerMode = Mode.GetPtr())
	{
		ContainerMode->ConformEntries(SoundData);
	}

	// The container holds exact SoundWaves only. An entry whose wave it does not hold keeps its index, which a binding on
	// it names.
	for (FSoundContainerEntry& Entry : SoundData)
	{
		if (const USoundWave* Wave = UE::SoundContainer::Private::LoadAnyEntryWave(Entry); Wave && !UE::SoundContainer::CanHoldWave(*Wave))
		{
			Entry.SoundWave.Reset();
		}
	}

	if (Rules.ContainerDataType && ContainerData.GetScriptStruct() != Rules.ContainerDataType)
	{
		ContainerData.InitializeAsScriptStruct(Rules.ContainerDataType);
	}

	if (Rules.EntryDataType)
	{
		for (FSoundContainerEntry& Entry : SoundData)
		{
			if (Entry.EntryData.GetScriptStruct() != Rules.EntryDataType)
			{
				Entry.EntryData.InitializeAsScriptStruct(Rules.EntryDataType);
			}
		}
	}
}

int32 FSoundContainer::PickIndex(TFunctionRef<FSoundContainerShuffle&()> GetShuffleState) const
{
	const FSoundContainerMode* ContainerMode = Mode.GetPtr();
	return ContainerMode ? ContainerMode->PickIndex(SoundData, GetShuffleState) : INDEX_NONE;
}

void FSoundContainer::SetMode(TInstancedStruct<FSoundContainerMode> NewMode, const FSoundContainerRules& Rules)
{
	Mode = MoveTemp(NewMode);
	Conform(Rules);
}

#if WITH_EDITOR
void FSoundContainer::IsDataValid(TFunctionRef<bool(int32 EntryIndex)> IsWaveBound, FDataValidationContext& OutValidationContext) const
{
	using namespace UE::SoundContainer::Private;

	// The play judges a wave a binding supplies.
	for (int32 Index = 0; Index < SoundData.Num(); ++Index)
	{
		const USoundWave* Wave = IsWaveBound(Index) ? nullptr : LoadAnyEntryWave(SoundData[Index]);
		if (Wave && !UE::SoundContainer::CanHoldWave(*Wave))
		{
			AddWarning(OutValidationContext, FText::Format(NSLOCTEXT("SoundContainer", "SoundContainer_RefusedWave",
				"Entry {0} holds '{1}', which will not produce audio: a sound container plays only assets whose class is exactly SoundWave."),
				FText::AsNumber(Index), FText::FromString(Wave->GetPathName())));
		}
	}

	if (const FSoundContainerMode* ContainerMode = Mode.GetPtr())
	{
		ContainerMode->IsDataValid(SoundData, IsWaveBound, OutValidationContext);
	}
}
#endif // WITH_EDITOR

namespace UE::SoundContainer::Private
{
	// The amount a value with a random offset above zero moves by: anywhere within the offset, either way. None for an
	// offset of zero, which leaves the value where it is.
	float PickRandomDelta(float Offset)
	{
		return Offset > 0.0f ? FMath::FRandRange(-Offset, Offset) : 0.0f;
	}

	float RandomizeValue(float Value, float Offset)
	{
		return Value + PickRandomDelta(Offset);
	}

	// A cutoff moved by Delta while it has a random offset above zero. If it is bypassed (zero or less), then it stays
	// bypassed, since a random amount would turn its filter on; a moved cutoff stays at 20 Hz or above, since one at zero
	// or below would bypass the filter instead.
	float MoveCutoff(float Hertz, float Offset, float Delta)
	{
		constexpr float MinHertz = 20.0f;
		constexpr float MaxHertz = 20000.0f;
		return Hertz > 0.0f && Offset > 0.0f ? FMath::Clamp(Hertz + Delta, MinHertz, MaxHertz) : Hertz;
	}

	// Delta held within an Offset either way, or none for an offset of zero. A play's pick is within it already; a value
	// whose offset shrank since, as after a binding replaced the values holding it, keeps to the new one.
	float LimitDelta(float Offset, float Delta)
	{
		return Offset > 0.0f ? FMath::Clamp(Delta, -Offset, Offset) : 0.0f;
	}

	// The level, pitch and filters of Values, shared or an entry's, moved by Deltas.
	template <typename DataType>
	DataType MoveLevels(const DataType& Values, const FSoundContainerRandomDeltas& Deltas)
	{
		DataType Played = Values;
		Played.Volume = Values.Volume + LimitDelta(Values.VolumeRandomOffset, Deltas.Volume);
		Played.PitchShift = Values.PitchShift + LimitDelta(Values.PitchShiftRandomOffset, Deltas.PitchShift);
		Played.LowpassCutoff = MoveCutoff(Values.LowpassCutoff, Values.LowpassCutoffRandomOffset, LimitDelta(Values.LowpassCutoffRandomOffset, Deltas.LowpassCutoff));
		Played.HighpassCutoff = MoveCutoff(Values.HighpassCutoff, Values.HighpassCutoffRandomOffset, LimitDelta(Values.HighpassCutoffRandomOffset, Deltas.HighpassCutoff));
		return Played;
	}

	// The amounts to move the level, pitch and filters of Values, shared or an entry's, by.
	template <typename DataType>
	FSoundContainerRandomDeltas PickLevelDeltas(const DataType& Values)
	{
		return FSoundContainerRandomDeltas
		{
			.Volume = PickRandomDelta(Values.VolumeRandomOffset),
			.PitchShift = PickRandomDelta(Values.PitchShiftRandomOffset),
			.LowpassCutoff = PickRandomDelta(Values.LowpassCutoffRandomOffset),
			.HighpassCutoff = PickRandomDelta(Values.HighpassCutoffRandomOffset)
		};
	}

	// A time as RandomizeValue moves it, kept at zero or above once it moves.
	float RandomizeTime(float Seconds, float Offset)
	{
		return Offset > 0.0f ? FMath::Max(0.0f, RandomizeValue(Seconds, Offset)) : Seconds;
	}
} // namespace UE::SoundContainer::Private

namespace UE::SoundContainer
{
	bool CanHoldWave(const USoundWave& Wave)
	{
		return Wave.GetClass() == USoundWave::StaticClass();
	}

	USoundWave* LoadEntryWave(const FSoundContainerEntry& Entry)
	{
		USoundWave* Wave = Private::LoadAnyEntryWave(Entry);
		return Wave && CanHoldWave(*Wave) ? Wave : nullptr;
	}

	uint32 GetWaveKey(const FSoundContainerEntry& Entry)
	{
		return GetTypeHash(Entry.SoundWave.ToSoftObjectPath());
	}

	TOptional<FWindowEndTiming> TimeWindowEnd(const FSoundContainerEntryPlaybackData& Entry, float WaveDuration, float Position, float PitchRatio)
	{
		const float Duration = FMath::Max(0.0f, WaveDuration);
		const bool bEndsBeforeTheWave = Entry.StopTime > 0.0f && Entry.StopTime < Duration;
		if (!bEndsBeforeTheWave && Entry.DecayTime <= 0.0f)
		{
			return { };
		}

		// Along the wave, then in wall seconds at the rate the wave plays.
		const float EndPosition = bEndsBeforeTheWave ? Entry.StopTime : Duration;
		const float DecayTime = FMath::Max(0.0f, Entry.DecayTime);
		const float FadeStart = FMath::Max(EndPosition - DecayTime, Position);
		const float Rate = FMath::Max(PitchRatio, UE_KINDA_SMALL_NUMBER);
		return FWindowEndTiming
		{
			.FadeDelaySeconds = FMath::Max(0.0f, FadeStart - Position) / Rate,
			.FadeSeconds = FMath::Max(0.0f, EndPosition - FadeStart) / Rate,
			.FadeFromLevel = DecayTime > 0.0f ? FMath::Clamp((EndPosition - FadeStart) / DecayTime, 0.0f, 1.0f) : 1.0f
		};
	}

	float StackDecibels(float SharedDecibels, float EntryDecibels)
	{
		return SharedDecibels + EntryDecibels;
	}

	float StackSemitones(float SharedSemitones, float EntrySemitones)
	{
		return SharedSemitones + EntrySemitones;
	}

	float StackHighpassCutoff(float SharedHertz, float EntryHertz)
	{
		if (SharedHertz <= 0.0f)
		{
			return FMath::Max(EntryHertz, 0.0f);
		}

		return EntryHertz <= 0.0f ? SharedHertz : FMath::Max(SharedHertz, EntryHertz);
	}

	float StackLowpassCutoff(float SharedHertz, float EntryHertz)
	{
		if (SharedHertz <= 0.0f)
		{
			return FMath::Max(EntryHertz, 0.0f);
		}

		return EntryHertz <= 0.0f ? SharedHertz : FMath::Min(SharedHertz, EntryHertz);
	}

	FSoundContainerPlaybackData RandomizeSharedValues(const FSoundContainerPlaybackData& Shared, FSoundContainerRandomDeltas* OutDeltas)
	{
		const FSoundContainerRandomDeltas Deltas = Private::PickLevelDeltas(Shared);
		if (OutDeltas)
		{
			*OutDeltas = Deltas;
		}
		return Private::MoveLevels(Shared, Deltas);
	}

	FSoundContainerPlaybackData ApplyRandomDeltas(const FSoundContainerPlaybackData& Shared, const FSoundContainerRandomDeltas& Deltas)
	{
		return Private::MoveLevels(Shared, Deltas);
	}

	FSoundContainerEntryPlaybackData ApplyRandomDeltas(const FSoundContainerEntryPlaybackData& Entry, const FSoundContainerRandomDeltas& Deltas)
	{
		return Private::MoveLevels(Entry, Deltas);
	}

	FSoundContainerEntryPlaybackData RandomizeEntryValues(const FSoundContainerEntryPlaybackData& Entry, float WaveDuration, ESoundContainerPlaybackMode PlaybackMode, FSoundContainerRandomDeltas* OutDeltas)
	{
		using namespace Private;

		const FSoundContainerRandomDeltas Deltas = PickLevelDeltas(Entry);
		if (OutDeltas)
		{
			*OutDeltas = Deltas;
		}
		FSoundContainerEntryPlaybackData Played = MoveLevels(Entry, Deltas);

		// If a fade or the release moves, then it stays at zero or above, since a negative time has no length.
		Played.AttackTime = RandomizeTime(Entry.AttackTime, Entry.AttackTimeRandomOffset);
		Played.DecayTime = RandomizeTime(Entry.DecayTime, Entry.DecayTimeRandomOffset);
		Played.ReleaseTime = RandomizeTime(Entry.ReleaseTime, Entry.ReleaseTimeRandomOffset);

		// If the window's end moves, then it stays above zero, since zero would play to the end of the wave instead. An end
		// of zero stays so, as a bypassed filter does, since a random amount would cut a wave that plays to its end. If the
		// container loops, then the end stays as it is, since a loop plays the whole wave and never reaches it.
		constexpr float MinWindowSeconds = 0.01f;
		const bool bLoops = PlaybackMode == ESoundContainerPlaybackMode::Loop;
		const bool bMovesStop = !bLoops && Entry.StopTime > 0.0f && Entry.StopTimeRandomOffset > 0.0f;
		if (bMovesStop)
		{
			Played.StopTime = FMath::Max(MinWindowSeconds, RandomizeValue(Entry.StopTime, Entry.StopTimeRandomOffset));
		}

		// If the window's start moves, then it stays before the window's end, which is the end of the wave for a window that
		// reaches it, or that a loop plays whole, so the play keeps something to play.
		if (Entry.StartTimeRandomOffset > 0.0f)
		{
			const float Duration = FMath::Max(0.0f, WaveDuration);
			const bool bEndsAtStop = !bLoops && Played.StopTime > 0.0f && (Duration <= 0.0f || Played.StopTime < Duration);
			const float WindowEnd = bEndsAtStop ? Played.StopTime : Duration;
			Played.StartTime = RandomizeTime(Entry.StartTime, Entry.StartTimeRandomOffset);
			if (WindowEnd > 0.0f)
			{
				Played.StartTime = FMath::Min(Played.StartTime, FMath::Max(0.0f, WindowEnd - MinWindowSeconds));
			}
		}

		// If the end moved, then it stays after the start, for the same reason.
		if (bMovesStop)
		{
			Played.StopTime = FMath::Max(Played.StopTime, Played.StartTime + MinWindowSeconds);
		}
		return Played;
	}

	void ForEachContainer(const UStruct& Struct, const void* Memory, TFunctionRef<void(const FSoundContainer&)> Func)
	{
		Private::VisitStruct(Struct, Memory, Func, 0);
	}
} // namespace UE::SoundContainer
