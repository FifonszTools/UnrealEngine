// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "Misc/CoreMiscDefines.h"
#include "Misc/Optional.h"
#include "StructUtils/InstancedStruct.h"
#include "Templates/Function.h"
#include "Templates/Tuple.h"
#include "UObject/ObjectMacros.h"
#include "UObject/SoftObjectPtr.h"

#include "SoundContainer.generated.h"

class FDataValidationContext;
class UScriptStruct;
class USoundWave;

#define UE_API SOUNDCONTAINER_API

// When a sound container's waves load.
//~ See FSoundContainer. The value says what the container asks of its consumer, which does the loading.
UENUM(BlueprintType)
enum class ESoundContainerLoadBehavior : uint8
{
	// Loads a wave when a play picks it. A wave that is not loaded yet can delay that play.
	//~ The consumer loads the pick as the play picks it, and decides how long the wave then stays loaded.
	OnExecution UMETA(DisplayName = "Load on Execution"),

	// Loads all the waves with what holds the container, rather than as plays pick them. A wave a parameter supplies
	// loads when a play picks it.
	//~ The consumer requests every wave of the container as what holds the container is set up, without waiting for
	//~ them, and lets them go as that ends. A wave a binding supplies at a play loads as that play picks it, since no
	//~ request can know it.
	WithParent UMETA(DisplayName = "Load with Parent")
};

// Whether a wave plays once or loops.
//~ A container decides it for every wave it plays (see FSoundContainer::PlaybackMode).
UENUM(BlueprintType)
enum class ESoundContainerPlaybackMode : uint8
{
	// Plays the wave once, whether or not it loops by itself.
	OneShot UMETA(DisplayName = "One Shot"),

	// Loops the wave until it is stopped, whether or not it loops by itself.
	//~ A loop never ends by itself, so the consumer stops it.
	Loop
};

// Values a container holds for all of its entries. A consumer reads the subtype its rules name (see
// FSoundContainerRules).
USTRUCT(MinimalAPI, meta = (Abstract, Hidden))
struct FSoundContainerDataBase
{
	GENERATED_BODY()
};

// Values one entry of a container holds for its own wave. A consumer reads the subtype its rules name.
USTRUCT(MinimalAPI, meta = (Abstract, Hidden))
struct FSoundContainerEntryDataBase
{
	GENERATED_BODY()
};

// The level, pitch and filter values a container applies to every wave it plays.
//~ The built-in playback values. A value whose random offset is above zero moves by a random amount within it, either
//~ way, at each play (see UE::SoundContainer::RandomizeSharedValues); an offset of zero leaves it where it is.
USTRUCT(MinimalAPI, BlueprintType, DisplayName = "Playback")
struct FSoundContainerPlaybackData : public FSoundContainerDataBase
{
	GENERATED_BODY()
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Parameters", meta = (Units = "Decibels", UIMin = "-60", UIMax = "6"))
	float Volume = 0.0f;

	// How far a play can move Volume either way.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Parameters", meta = (NoBinding, Units = "Decibels", ClampMin = "0", UIMax = "24"))
	float VolumeRandomOffset = 0.0f;

	// In semitones. Also changes playback speed, so each entry's times and fades pass faster or slower.
	//~ The window and fades are measured along the wave.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Parameters", meta = (UIMin = "-24", UIMax = "24"))
	float PitchShift = 0.0f;

	// In semitones: how far a play can move Pitch Shift either way.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Parameters", meta = (NoBinding, ClampMin = "0", UIMax = "24"))
	float PitchShiftRandomOffset = 0.0f;

	// Zero bypasses the filter.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Parameters", meta = (Units = "Hertz", ClampMin = "0", UIMax = "20000"))
	float LowpassCutoff = 0.0f;

	// How far a play can move Lowpass Cutoff either way. A bypassed filter stays bypassed.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Parameters", meta = (NoBinding, Units = "Hertz", ClampMin = "0", UIMax = "10000"))
	float LowpassCutoffRandomOffset = 0.0f;

	// Zero bypasses the filter.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Parameters", meta = (Units = "Hertz", ClampMin = "0", UIMax = "20000"))
	float HighpassCutoff = 0.0f;

	// How far a play can move Highpass Cutoff either way. A bypassed filter stays bypassed.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Parameters", meta = (NoBinding, Units = "Hertz", ClampMin = "0", UIMax = "4000"))
	float HighpassCutoffRandomOffset = 0.0f;

#if WITH_EDITORONLY_DATA
	// Whether the card shows each value's random offset while it is zero, as Randomize in the knob's menu leaves it. A
	// play reads only the offsets, so a cook drops these.
	UPROPERTY(meta = (NoBinding))
	bool bRandomizeVolume = false;

	UPROPERTY(meta = (NoBinding))
	bool bRandomizePitchShift = false;

	UPROPERTY(meta = (NoBinding))
	bool bRandomizeLowpassCutoff = false;

	UPROPERTY(meta = (NoBinding))
	bool bRandomizeHighpassCutoff = false;
#endif // WITH_EDITORONLY_DATA
};

// One wave's start and stop times and fades, and level, pitch and filter values that combine with the container's.
//~ The built-in playback values of one entry. Its level, pitch and filters stack on the container's (see
//~ UE::SoundContainer::StackDecibels and its siblings) wherever the consumer stacks them. A value whose random offset
//~ is above zero moves by a random amount within it, either way, at each play (see
//~ UE::SoundContainer::RandomizeEntryValues); an offset of zero leaves it where it is.
USTRUCT(MinimalAPI, BlueprintType, DisplayName = "Playback")
struct FSoundContainerEntryPlaybackData : public FSoundContainerEntryDataBase
{
	GENERATED_BODY()

	// Adds to the container's Volume.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Parameters", meta = (Units = "Decibels", UIMin = "-60", UIMax = "6"))
	float Volume = 0.0f;

	// How far a play can move Volume either way.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Parameters", meta = (NoBinding, Units = "Decibels", ClampMin = "0", UIMax = "24"))
	float VolumeRandomOffset = 0.0f;

	// In semitones. Adds to the container's Pitch Shift.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Parameters", meta = (UIMin = "-24", UIMax = "24"))
	float PitchShift = 0.0f;

	// In semitones: how far a play can move Pitch Shift either way.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Parameters", meta = (NoBinding, ClampMin = "0", UIMax = "24"))
	float PitchShiftRandomOffset = 0.0f;

	// Zero bypasses this filter. Otherwise the lower of this and the container's cutoff applies.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Parameters", meta = (Units = "Hertz", ClampMin = "0", UIMax = "20000"))
	float LowpassCutoff = 0.0f;

	// How far a play can move Lowpass Cutoff either way. A bypassed filter stays bypassed.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Parameters", meta = (NoBinding, Units = "Hertz", ClampMin = "0", UIMax = "10000"))
	float LowpassCutoffRandomOffset = 0.0f;

	// Zero bypasses this filter. Otherwise the higher of this and the container's cutoff applies.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Parameters", meta = (Units = "Hertz", ClampMin = "0", UIMax = "20000"))
	float HighpassCutoff = 0.0f;

	// How far a play can move Highpass Cutoff either way. A bypassed filter stays bypassed.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Parameters", meta = (NoBinding, Units = "Hertz", ClampMin = "0", UIMax = "4000"))
	float HighpassCutoffRandomOffset = 0.0f;

	// Where in the wave playback begins. Changing it after the sound starts has no effect.
	//~ Read at the onset, so a later write through Set Parameters has no effect.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Parameters", meta = (Units = "Seconds", ClampMin = "0"))
	float StartTime = 0.0f;

	// How far a play can move Start Time either way, keeping it before playback ends.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Parameters", meta = (NoBinding, Units = "Seconds", ClampMin = "0"))
	float StartTimeRandomOffset = 0.0f;

	// Where in the wave playback ends. Zero plays to the end. A loop plays the whole wave, so it never applies.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Parameters", meta = (Units = "Seconds", ClampMin = "0"))
	float StopTime = 0.0f;

	// How far a play can move Stop Time either way, keeping it after Start Time. A Stop Time of zero stays zero.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Parameters", meta = (NoBinding, Units = "Seconds", ClampMin = "0"))
	float StopTimeRandomOffset = 0.0f;

	// Fade in from Start Time. Changing it after the sound starts has no effect.
	//~ Shapes only the onset, so a later write through Set Parameters has no effect.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Parameters", meta = (Units = "Seconds", ClampMin = "0"))
	float AttackTime = 0.0f;

	// How far a play can move Attack Time either way, never below zero.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Parameters", meta = (NoBinding, Units = "Seconds", ClampMin = "0"))
	float AttackTimeRandomOffset = 0.0f;

	// Fade out that ends at Stop Time, or at the end of the wave. Zero means no fade. A loop never fades.
	//~ The fade runs whether or not the sound is stopped.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Parameters", meta = (Units = "Seconds", ClampMin = "0"))
	float DecayTime = 0.0f;

	// How far a play can move Decay Time either way, never below zero.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Parameters", meta = (NoBinding, Units = "Seconds", ClampMin = "0"))
	float DecayTimeRandomOffset = 0.0f;

	// Fade taken when the sound is stopped, unless the stop sets its own. Zero stops at once.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Parameters", meta = (Units = "Seconds", ClampMin = "0"))
	float ReleaseTime = 0.0f;

	// How far a play can move Release Time either way, never below zero.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Parameters", meta = (NoBinding, Units = "Seconds", ClampMin = "0"))
	float ReleaseTimeRandomOffset = 0.0f;

#if WITH_EDITORONLY_DATA
	// Whether the card shows each value's random offset while it is zero, as Randomize in the knob's menu leaves it. A
	// play reads only the offsets, so a cook drops these.
	UPROPERTY(meta = (NoBinding))
	bool bRandomizeVolume = false;

	UPROPERTY(meta = (NoBinding))
	bool bRandomizePitchShift = false;

	UPROPERTY(meta = (NoBinding))
	bool bRandomizeLowpassCutoff = false;

	UPROPERTY(meta = (NoBinding))
	bool bRandomizeHighpassCutoff = false;

	UPROPERTY(meta = (NoBinding))
	bool bRandomizeStartTime = false;

	UPROPERTY(meta = (NoBinding))
	bool bRandomizeStopTime = false;

	UPROPERTY(meta = (NoBinding))
	bool bRandomizeAttackTime = false;

	UPROPERTY(meta = (NoBinding))
	bool bRandomizeDecayTime = false;

	UPROPERTY(meta = (NoBinding))
	bool bRandomizeReleaseTime = false;
#endif // WITH_EDITORONLY_DATA
};

// One wave of a container, and the values it holds for that wave.
USTRUCT(MinimalAPI, BlueprintType)
struct FSoundContainerEntry
{
	GENERATED_BODY()

	// The wave this entry plays. Its class must be exactly SoundWave: a MetaSound Source, a procedural wave or a source
	// bus never plays.
	//~ The container holds exact USoundWave assets only (see UE::SoundContainer::CanHoldWave), whatever the consumer:
	//~ FSoundContainer::Conform clears any other, FSoundContainer::IsDataValid reports it, and a consumer's play sets it
	//~ aside. The member's type alone cannot refuse them, since UMetaSoundSource, USoundWaveProcedural and
	//~ USoundSourceBus derive from USoundWave, so one can still reach it from C++, a Blueprint or a binding; the asset
	//~ picker reads ExactClass and offers exact USoundWave assets alone. A MetaSound plays through the consumer, not the
	//~ container.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Sound Container", meta = (ExactClass))
	TSoftObjectPtr<USoundWave> SoundWave;

	// The values this entry plays its wave with.
	//~ The Inspector shows it as Parameters. Starts with the built-in playback values, as
	//~ FSoundContainer::ContainerData does.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Sound Container", meta = (ExcludeBaseStruct, DisplayName = "Parameters"))
	TInstancedStruct<FSoundContainerEntryDataBase> EntryData = TInstancedStruct<FSoundContainerEntryDataBase>::Make<FSoundContainerEntryPlaybackData>();
};

// The amounts a play moved its randomized level, pitch and filters by, either way (see
// UE::SoundContainer::RandomizeSharedValues and RandomizeEntryValues): zero for a value that does not randomize. A play
// keeps them, so a value a binding changes during the play moves by the same amount, rather than by a new pick that
// would make it jump (see UE::SoundContainer::ApplyRandomDeltas).
struct FSoundContainerRandomDeltas
{
	float Volume = 0.0f;
	float PitchShift = 0.0f;
	float LowpassCutoff = 0.0f;
	float HighpassCutoff = 0.0f;
};

// Container shuffle state, including the order of the current pass, and how far plays have got through it.
struct FSoundContainerShuffle
{
	// The entry index, one of Candidates, the next play takes. EntryWaveKeys holds a key of the wave each entry of the
	// container names, by entry index (see UE::SoundContainer::GetWaveKey). A pass takes each candidate once in random
	// order, and the next pass never starts with the wave that played last unless every candidate names it. A pass
	// follows the waves entries name, not positions: it goes on while every candidate is an entry it holds, naming the
	// wave it named as the pass began, passing over an entry that is not a candidate now, as when a binding takes its
	// wave away. A candidate it does not hold, or one that names another wave, as after an edit that moves entries or a
	// binding that swaps a wave, starts a new one. INDEX_NONE without candidates, which leaves the pass as it is:
	// nothing played, so it resumes when they return. A caller that sets a pick aside unplayed calls this on a copy, so
	// only a pick that plays moves the pass on.
	UE_INTERNAL UE_API int32 Next(TConstArrayView<int32> Candidates, TConstArrayView<uint32> EntryWaveKeys);

private:
	// The pass: each entry index in the order it plays, with the key of the wave it named as the pass began.
	TArray<TPair<int32, uint32>> Order;
	int32 NextPosition = 0;

	// The key of the wave that played last; unset before the first play.
	TOptional<uint32> LastWaveKey;
};

// The data types a container consumer reads, and the values it applies. A null data type changes nothing.
struct FSoundContainerRules
{
	// The data types conforming gives the container and each entry it keeps (see FSoundContainer::Conform).
	const UScriptStruct* ContainerDataType = nullptr;
	const UScriptStruct* EntryDataType = nullptr;

	// Whether the consumer ends a wave at its entry's StopTime, fades it out over DecayTime, and releases it over
	// ReleaseTime when stopped. An editor leaves out a value its consumer does not apply.
	bool bAppliesWindowEnd = true;
	bool bAppliesFadeOut = true;
	bool bAppliesRelease = true;
};

// How a play picks the entry it uses from a container. A hierarchy apart from the container's data: each subtype is
// one mode.
USTRUCT(MinimalAPI)
struct FSoundContainerMode
{
	GENERATED_BODY()

	virtual ~FSoundContainerMode() = default;

	// Removes from Entries what the mode never plays. An entry the mode keeps stays at its index, as a binding on an
	// entry names its index.
	UE_INTERNAL UE_API virtual void ConformEntries(TArray<FSoundContainerEntry>& Entries) const;

	// The index into Entries of the entry a play uses; INDEX_NONE plays nothing. GetShuffleState returns the consumer's
	// shuffle for the container, for a mode that needs one.
	UE_INTERNAL UE_API virtual int32 PickIndex(TConstArrayView<FSoundContainerEntry> Entries, TFunctionRef<FSoundContainerShuffle&()> GetShuffleState) const;

#if WITH_EDITOR
	// Warns about the entries the mode will not play. Loads any wave it checks. An entry whose wave IsWaveBound says a
	// binding can supply is left to the play, which sees the wave validation cannot.
	UE_INTERNAL UE_API virtual void IsDataValid(TConstArrayView<FSoundContainerEntry> Entries, TFunctionRef<bool(int32 EntryIndex)> IsWaveBound, FDataValidationContext& OutValidationContext) const;
#endif // WITH_EDITOR
};

// Plays the container's one entry.
USTRUCT(MinimalAPI, BlueprintType, DisplayName = "Single")
struct FSoundContainerMode_Single : public FSoundContainerMode
{
	GENERATED_BODY()

	// Keeps exactly one entry: the first, or a new empty one when there is none, so the values and bindings of Single
	// mode's one wave always have an entry to live in.
	UE_INTERNAL UE_API virtual void ConformEntries(TArray<FSoundContainerEntry>& Entries) const override;

	// The first entry while it holds a wave. Resolve the container's bindings first, so a wave a binding supplies
	// counts.
	UE_INTERNAL UE_API virtual int32 PickIndex(TConstArrayView<FSoundContainerEntry> Entries, TFunctionRef<FSoundContainerShuffle&()> GetShuffleState) const override;

#if WITH_EDITOR
	UE_INTERNAL UE_API virtual void IsDataValid(TConstArrayView<FSoundContainerEntry> Entries, TFunctionRef<bool(int32 EntryIndex)> IsWaveBound, FDataValidationContext& OutValidationContext) const override;
#endif // WITH_EDITOR
};

// Picks one of several entries each play. Each subtype is one selection rule, picking among the entries whose wave is
// set; this base picks nothing, and the type picker lists only its subtypes.
USTRUCT(MinimalAPI, meta = (Abstract, Hidden), DisplayName = "Selector")
struct FSoundContainerMode_Selector : public FSoundContainerMode
{
	GENERATED_BODY()

#if WITH_EDITOR
	UE_INTERNAL UE_API virtual void IsDataValid(TConstArrayView<FSoundContainerEntry> Entries, TFunctionRef<bool(int32 EntryIndex)> IsWaveBound, FDataValidationContext& OutValidationContext) const override;
#endif // WITH_EDITOR

protected:
	// The indices into Entries of those whose wave is set, the only entries a selector picks.
	UE_INTERNAL UE_API static TArray<int32, TInlineAllocator<16>> GetPickableIndices(TConstArrayView<FSoundContainerEntry> Entries);
};

// Any of the entries, each as likely as the others.
USTRUCT(MinimalAPI, BlueprintType, DisplayName = "Random")
struct FSoundContainerMode_Random : public FSoundContainerMode_Selector
{
	GENERATED_BODY()

	UE_INTERNAL UE_API virtual int32 PickIndex(TConstArrayView<FSoundContainerEntry> Entries, TFunctionRef<FSoundContainerShuffle&()> GetShuffleState) const override;
};

// Every entry once, in random order, then a new shuffle, which avoids starting with the wave that just played.
USTRUCT(MinimalAPI, BlueprintType, DisplayName = "Shuffle")
struct FSoundContainerMode_Shuffle : public FSoundContainerMode_Selector
{
	GENERATED_BODY()

	// A new pass never begins with the wave that played last unless every entry names it, so a wave plays twice in a
	// row only when two entries name it and play back to back within a pass, or when no other wave is there to play. A
	// pass follows the waves the entries name, as the play reads them with their bindings applied, so an edit or a
	// binding that moves or swaps them starts a new pass, which does not begin with the wave that just played either.
	UE_INTERNAL UE_API virtual int32 PickIndex(TConstArrayView<FSoundContainerEntry> Entries, TFunctionRef<FSoundContainerShuffle&()> GetShuffleState) const override;
};

// The waves to play, how each play picks one, and the levels they play with.
//~ Picking. Mode picks the entry each play uses: Single mode its one entry, a selection rule (Random, Shuffle) one
//~ of several. The modes are a hierarchy of their own and need no playback data.
//~
//~ Waves. The container holds exact USoundWave assets only (UE::SoundContainer::CanHoldWave): conforming clears any
//~ other, validation reports it, and a consumer sets a pick of one aside. A MetaSound plays through its consumer, which
//~ holds it beside the container rather than in it (see FSoundContainerEntry::SoundWave).
//~
//~ Values. ContainerData holds what applies to every entry, and each entry's EntryData what applies to its own
//~ wave; the consumer's rules name the types it reads, and conforming sets them. FSoundContainerPlaybackData and
//~ FSoundContainerEntryPlaybackData carry the built-in playback values: level, pitch and filters for every entry;
//~ each entry's window, fades and release; and per-entry level, pitch and filters a consumer can stack on the shared
//~ ones (UE::SoundContainer::StackDecibels and its siblings). Each value, shared or an entry's, can randomize, so a
//~ play picks within a random offset of it either way (UE::SoundContainer::RandomizeSharedValues and
//~ RandomizeEntryValues), which takes no binding. The offset alone decides: zero leaves the value where it is, and
//~ the Randomize toggles an editor keeps beside the offsets are editor-only data that a cook drops. A play can keep
//~ the amounts it picked for the level, pitch and filters (FSoundContainerRandomDeltas), so a value that a binding
//~ changes during the play moves by them again rather than by a new pick (UE::SoundContainer::ApplyRandomDeltas). A
//~ new container and its entries start with the built-in types, so one a parameter or a Blueprint makes has them
//~ before any consumer conforms it.
//~
//~ Playback. PlaybackMode plays each wave once, or loops the whole wave until the sound is stopped.
//~
//~ Loading. Entries hold their waves softly, and LoadBehavior decides when they load: as a play picks one, or every
//~ one of them with the container's parent, as what holds the container is set up. The consumer does the loading.
//~ UE::SoundContainer::ForEachContainer finds by reflection the containers a UStruct holds, in members, nested
//~ UStructs, instanced structs and arrays, so a consumer can gather the waves of any value that holds one.
//~
//~ Adopting it. A consumer holds an FSoundContainer, conforms it under its rules (Conform, SetMode) as its editors
//~ change the mode or the entries, picks with PickIndex on a copy of its shuffle, so only a pick that plays moves the
//~ pass on, loads the pick, and reads the data types its rules name. A consumer that cannot end a wave at a point in
//~ it times its window's end with UE::SoundContainer::TimeWindowEnd. A consumer that drives values by property path
//~ leaves alone the members marked NoBinding: the load behavior, the mode, the playback mode and every random offset.
USTRUCT(MinimalAPI, BlueprintType)
struct FSoundContainer
{
	GENERATED_BODY()

	// Removes what Mode does not play (see FSoundContainerMode::ConformEntries), then clears the wave of each entry left
	// that the container does not hold (see UE::SoundContainer::CanHoldWave), keeping the entry, then gives the
	// container and each entry left the data types Rules names, keeping data of those types. Loads each wave it checks,
	// and none of an entry Mode removes.
	UE_INTERNAL UE_API void Conform(const FSoundContainerRules& Rules);

	// The entry data at Index as DataType, or null if there is no such entry or it holds another
	// type.
	template <typename DataType>
	const DataType* GetEntryData(int32 Index) const
	{
		return SoundData.IsValidIndex(Index) ? SoundData[Index].EntryData.GetPtr<DataType>() : nullptr;
	}

	template <typename DataType>
	DataType* GetMutableEntryData(int32 Index)
	{
		return SoundData.IsValidIndex(Index) ? SoundData[Index].EntryData.GetMutablePtr<DataType>() : nullptr;
	}

	// Whether Mode is a ModeType or one of its subtypes, so FSoundContainerMode_Selector matches every rule.
	template <typename ModeType>
	bool IsMode() const
	{
		return Mode.GetPtr<ModeType>() != nullptr;
	}

	// The index into SoundData of the entry a play uses, as Mode picks it; INDEX_NONE plays nothing, as does a container
	// without a mode.
	UE_INTERNAL UE_API int32 PickIndex(TFunctionRef<FSoundContainerShuffle&()> GetShuffleState) const;

	// Sets Mode, then conforms to it under Rules.
	UE_INTERNAL UE_API void SetMode(TInstancedStruct<FSoundContainerMode> NewMode, const FSoundContainerRules& Rules);

#if WITH_EDITOR
	// Warns about each entry whose wave the container does not hold, then about the entries Mode will not play, leaving
	// to the play an entry whose wave IsWaveBound says a binding can supply. Loads each wave it checks.
	UE_INTERNAL UE_API void IsDataValid(TFunctionRef<bool(int32 EntryIndex)> IsWaveBound, FDataValidationContext& OutValidationContext) const;
#endif // WITH_EDITOR

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Sound Container", meta = (NoBinding))
	ESoundContainerLoadBehavior LoadBehavior = ESoundContainerLoadBehavior::WithParent;

	// How each play picks a wave: Single plays its one wave, and Random and Shuffle pick one of several.
	//~ Set it through SetMode, which conforms SoundData.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, NoClear, Category = "Sound Container", meta = (NoBinding, ExcludeBaseStruct))
	TInstancedStruct<FSoundContainerMode> Mode = TInstancedStruct<FSoundContainerMode>::Make<FSoundContainerMode_Single>();

	// Plays each wave once, or loops it until the sound is stopped. A loop ignores Stop Time and Decay Time.
	//~ A loop plays the whole wave: an entry's StartTime and fade in apply to its first pass only.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Sound Container", meta = (NoBinding))
	ESoundContainerPlaybackMode PlaybackMode = ESoundContainerPlaybackMode::OneShot;

	// The level, pitch and filter values every wave plays with.
	//~ Starts with the built-in playback values, so a container a parameter or a Blueprint makes has values for a
	//~ binding to drive before any consumer conforms it.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Sound Container", meta = (ExcludeBaseStruct))
	TInstancedStruct<FSoundContainerDataBase> ContainerData = TInstancedStruct<FSoundContainerDataBase>::Make<FSoundContainerPlaybackData>();

	// The waves to play. Single mode keeps exactly one.
	//~ Single mode: always one entry, which conforming adds and editors empty rather than remove, so a binding on it
	//~ keeps an entry to drive. A selector: the entries it picks among. Bindings name entries by index, so editors
	//~ keep the order fixed and remove an entry only through a path that moves its successors' bindings.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Sound Container", meta = (EditFixedOrder))
	TArray<FSoundContainerEntry> SoundData;
};

namespace UE::SoundContainer
{
	// Whether a container holds Wave: its class is exactly USoundWave. A MetaSound Source, a procedural wave and a source
	// bus derive from USoundWave, and a container holds none of them.
	UE_INTERNAL UE_API bool CanHoldWave(const USoundWave& Wave);

	// The wave Entry names, loaded if it is not yet. Null when it names none, when the load fails, and when the container
	// does not hold the wave (see CanHoldWave).
	UE_INTERNAL UE_API USoundWave* LoadEntryWave(const FSoundContainerEntry& Entry);

	// A key of the wave Entry names, the same for every entry that names it, which FSoundContainerShuffle follows.
	UE_INTERNAL UE_API uint32 GetWaveKey(const FSoundContainerEntry& Entry);

	// When the window of an entry ends its wave, for a consumer that times the end itself: in wall seconds from now,
	// while the wave plays at PitchRatio and is at Position along it, when the fade out begins and how long it lasts.
	struct FWindowEndTiming
	{
		float FadeDelaySeconds = 0.0f;
		float FadeSeconds = 0.0f;

		// The level the fade out begins from: below one when it would have begun before the position it was timed from,
		// which the window's fade out has already lowered.
		float FadeFromLevel = 1.0f;
	};

	// The FWindowEndTiming of Entry's window in a wave of WaveDuration seconds. The window ends at StopTime, or with the
	// wave at zero, and the fade out takes the DecayTime before it, both measured along the wave, as a consumer that
	// plays the window measures them, so the pitch scales them into wall time. A fade out that would have begun before
	// Position begins now, from the level it has reached there, and runs out the rest. Unset when the window ends with
	// the wave and has no fade out, as the wave plays to its own end.
	UE_INTERNAL UE_API TOptional<FWindowEndTiming> TimeWindowEnd(const FSoundContainerEntryPlaybackData& Entry, float WaveDuration, float Position, float PitchRatio);

	// The level an entry plays at: its decibels added to the container's.
	UE_INTERNAL UE_API float StackDecibels(float SharedDecibels, float EntryDecibels);

	// The pitch shift an entry plays at: its semitones added to the container's.
	UE_INTERNAL UE_API float StackSemitones(float SharedSemitones, float EntrySemitones);

	// The high-pass cutoff an entry plays at: the higher of the two, where a cutoff of zero or less is a bypass that
	// gives way to the other.
	UE_INTERNAL UE_API float StackHighpassCutoff(float SharedHertz, float EntryHertz);

	// The low-pass cutoff an entry plays at: the lower of the two, where a cutoff of zero or less is a bypass that gives
	// way to the other.
	UE_INTERNAL UE_API float StackLowpassCutoff(float SharedHertz, float EntryHertz);

	// The shared values one play uses: each value whose random offset is above zero (VolumeRandomOffset and its siblings)
	// moves by an amount picked uniformly within it, either way. A bypassed cutoff (zero or less) stays bypassed, and a
	// randomized one stays within 20 Hz to 20 kHz. OutDeltas, if set, takes the amounts picked for the level, pitch and
	// filters, so a value that changes during the play moves by them again (see ApplyRandomDeltas).
	UE_INTERNAL UE_API FSoundContainerPlaybackData RandomizeSharedValues(const FSoundContainerPlaybackData& Shared, FSoundContainerRandomDeltas* OutDeltas = nullptr);

	// The values one play of an entry uses, as RandomizeSharedValues picks the shared ones, over a wave WaveDuration
	// seconds long, played as PlaybackMode says. A time value that moves stays at zero or above, and the window keeps a
	// length within the wave: a moved StartTime stays before the window's end, and a moved StopTime after its start. A
	// StopTime of zero, which plays to the end, stays so. A loop plays the whole wave, so its StopTime neither moves nor
	// ends the window. OutDeltas, if set, takes the amounts picked for the level, pitch and filters, as for the shared
	// values; the times shape only the play's start, so none is kept for them.
	UE_INTERNAL UE_API FSoundContainerEntryPlaybackData RandomizeEntryValues(const FSoundContainerEntryPlaybackData& Entry, float WaveDuration, ESoundContainerPlaybackMode PlaybackMode, FSoundContainerRandomDeltas* OutDeltas = nullptr);

	// The level, pitch and filters a play that picked Deltas plays, for values that changed since: each value with a random
	// offset above zero moves by its delta, held within the offset it has now, under RandomizeSharedValues' rules, with no
	// new pick. A value whose offset is now zero, as after a binding replaced the values holding it, plays as given, as do
	// the other values.
	UE_INTERNAL UE_API FSoundContainerPlaybackData ApplyRandomDeltas(const FSoundContainerPlaybackData& Shared, const FSoundContainerRandomDeltas& Deltas);
	UE_INTERNAL UE_API FSoundContainerEntryPlaybackData ApplyRandomDeltas(const FSoundContainerEntryPlaybackData& Entry, const FSoundContainerRandomDeltas& Deltas);

	// Calls Func for each container held in the value of Struct at Memory: in a member, in a nested UStruct or an
	// FInstancedStruct, or in an array of them.
	UE_INTERNAL UE_API void ForEachContainer(const UStruct& Struct, const void* Memory, TFunctionRef<void(const FSoundContainer&)> Func);
} // namespace UE::SoundContainer

#undef UE_API
