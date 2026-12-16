// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Internationalization/Text.h"
#include "Math/NumericLimits.h"
#include "Math/Vector2D.h"
#include "Misc/Optional.h"
#include "SoundContainer.h"
#include "SoundContainerEditorHooks.h"
#include "Templates/Function.h"
#include "UObject/NameTypes.h"
#include "WaveformLaneData.h"

#define UE_API SOUNDCONTAINEREDITOR_API

class FProperty;
class UScriptStruct;
class USoundWave;
struct FAssetData;

// Helpers behind the sound container's editors, its knob banks, lanes and details, and the card of an editor that hosts
// them, over a container view (see FContainerView): its Sound or selector waves, and the playback values the container
// and each entry hold.
namespace UE::SoundContainer::Editor::CardModel
{
	// What a drop of assets on the card or its row does.
	enum class ESoundDrop : uint8
	{
		None,

		// Replaces Single mode's wave.
		SetSound,

		// Adds waves to the selector, switching to Selector mode.
		AddWaves
	};

	// One knob per built-in playback value (see FSoundContainerPlaybackData and
	// FSoundContainerEntryPlaybackData).
	enum class EKnob : uint8
	{
		Volume,
		Pitch,
		LowPass,
		HighPass,
		Attack,
		Decay,
		Release,
		Start,
		Stop
	};

	// How a knob's arc position maps to its value.
	enum class EKnobScale : uint8
	{
		Linear,

		// Linear in amplitude between the decibel limits, so unity gain sits mid-arc on a -60 .. +6 dB knob.
		Decibels,

		// Logarithmic in frequency.
		Frequency
	};

	// The end of a knob's arc that stores 0, where 0 turns the parameter off: a filter's bypass, or Stop's
	// "play to the end".
	enum class EKnobBypassEnd : uint8
	{
		None,
		Min,
		Max
	};

	struct FKnobSpec
	{
		EKnob Knob = EKnob::Volume;
		FText Caption;
		FText Tooltip;
		FText Units;
		EKnobScale Scale = EKnobScale::Linear;

		// The arc's range. The field may hold values outside it, from the Details panel, or from the readout on
		// all but the time knobs.
		float MinValue = 0.0f;
		float MaxValue = 1.0f;

		EKnobBypassEnd BypassEnd = EKnobBypassEnd::None;

		// The readout at the bypass end: "off" for a filter, "end" for Stop.
		FText BypassText;
	};

	// The value a knob edits: which one (Knob), and whose (EntryIndex). INDEX_NONE is the container's shared playback
	// values, which hold Volume, Pitch and the filters. An index names an entry, which holds the time values and, in
	// Selector mode, Volume, Pitch and filters of its own that stack on the shared ones.
	struct FKnobTarget
	{
		EKnob Knob = EKnob::Volume;
		int32 EntryIndex = INDEX_NONE;
	};

	// The callbacks a container view answers its bindings with, for an editor whose container takes bindings by property
	// path. Unset, nothing in the container reads as bound, as for a container held anywhere that takes no binding.
	struct FContainerBindings
	{
		// The parameter a binding drives the value at PropertyPath with: one on the path itself, else on the nearest UStruct
		// that holds it, up to and including the container. OutBoundPath, if set, takes the path the binding is on. None
		// while neither is bound.
		TFunction<FName(FName PropertyPath, FName* OutBoundPath)> FindBoundParameter;

		// Whether a binding is on the value at PropertyPath or on a value inside it, such as an entry's wave or one of its
		// values.
		TFunction<bool(FName PropertyPath)> IsBoundWithin;
	};

	// What the container's editors show: a sound container, the rules its holder plays it under, where the holder keeps it,
	// and what binds values in it. An editor makes one each time it reads, as the editors outlive the memory they were
	// built over.
	struct FContainerView
	{
		// A container held where no binding reaches it, such as a parameter's value or a Blueprint variable: it plays under
		// the default rules (see GetDefaultRules), and nothing in it reads as bound.
		explicit FContainerView(const FSoundContainer& InSounds)
			: Sounds(InSounds)
			, Rules(&GetDefaultRules())
		{
		}

		FContainerView(const FSoundContainer& InSounds, const FSoundContainerRules* InRules, FName InContainerPath, FContainerBindings InBindings)
			: Sounds(InSounds)
			, Rules(InRules)
			, ContainerPath(InContainerPath)
			, Bindings(MoveTemp(InBindings))
		{
		}

		const FSoundContainer& Sounds;

		// The rules the container plays under. Null changes nothing.
		const FSoundContainerRules* Rules = nullptr;

		// Binding path of the container relative to its holder, e.g. "Context.Sound.Container", which the binding paths of
		// the values in it start with. None for a container that takes no binding.
		FName ContainerPath;

		FContainerBindings Bindings;
	};

	// The random offset an Alt drag of the knob sets: how far above Value, kept within the arc, the top of the span a play
	// picks within lies when it is at UpperArcPosition, in the knob's units and never below zero. The top of a filter's arc
	// is its highest cutoff here, not its bypass.
	UE_INTERNAL UE_API float ArcPositionToKnobRandomOffset(const FKnobSpec& Spec, float Value, float UpperArcPosition);

	// Value a drag to ArcPosition (0 at the start of the arc, 1 at its end) writes; a filter's bypass end
	// writes 0.
	UE_INTERNAL UE_API float ArcPositionToKnobValue(const FKnobSpec& Spec, float ArcPosition);

	// Whether a pick or a drop may write View's Single mode wave: an editable row whose wave no binding drives.
	UE_INTERNAL UE_API bool CanAcceptWave(const FContainerView& View, bool bIsReadOnly);

	// Whether the knob's value can randomize, so a play moves it within a random offset of it either way: every value of an
	// entry (see UE::SoundContainer::RandomizeEntryValues), and the container's shared Volume, Pitch and filters (see
	// UE::SoundContainer::RandomizeSharedValues), the shared values a knob shows.
	UE_INTERNAL UE_API bool CanRandomizeKnob(const FKnobTarget& Target);

	// A value typed into a knob's readout, kept within the knob's bounds, Spec's MinValue to its MaxValue. On a knob with a
	// bypass end, a value of zero or less stays zero, its bypass, as "off" and "end" read.
	UE_INTERNAL UE_API float ClampKnobToBounds(const FKnobSpec& Spec, float Value);

	// A random offset typed into a knob's offset readout, kept from zero to the knob's span, Spec's MaxValue less its
	// MinValue, past which the band a play picks within covers the whole arc.
	UE_INTERNAL UE_API float ClampKnobRandomOffset(const FKnobSpec& Spec, float Offset);

	// Value as the knob writes it: only Volume and Pitch may go below zero, and a time knob stops at its MaxValue,
	// the wave's length.
	UE_INTERNAL UE_API float ClampKnobValue(const FKnobSpec& Spec, float Value);

	// Value as Entry's window allows it, after ClampKnobValue, so the window and its fades stay within the wave. The window
	// runs from Start to Stop, or to the wave's end while Stop plays to it, and holds the fade in and the fade out end to
	// end, and WaveformLaneMinWindowSeconds at least: Start stays that far short of the window's end, a set Stop that far
	// past Start, and each fade within what the other leaves of the window. With no room for that below the knob's top, a
	// set Stop plays to the end. Other knobs pass Value through. Weigh an edit against GetEditableEntryTimes, not the
	// stored values, so a bound value holds none back.
	UE_INTERNAL UE_API float ClampKnobToWindow(const FKnobSpec& Spec, const FSoundContainerEntryPlaybackData& Entry, float Value);

	// The time values of the entry at EntryIndex as an edit of one of them weighs them (see ClampKnobToWindow): a value a
	// binding drives, or one the container leaves out, as a loop leaves out its window's end, counts as none, so it neither
	// holds the others back nor is held back by them. A stored Stop that counts as none plays to the wave's end.
	UE_INTERNAL UE_API FSoundContainerEntryPlaybackData GetEditableEntryTimes(const FContainerView& View, int32 EntryIndex);

	// The exact USoundWaves among Assets that View's entries do not hold yet, in drop order and without repeats. Reads
	// only the class and path, so nothing loads.
	UE_INTERNAL UE_API TArray<FAssetData> FindWavesToAdd(const FContainerView& View, TConstArrayView<FAssetData> Assets);

	// The readout of a random offset: the amount after a plus-minus sign (U+00B1), with the knob's units.
	UE_INTERNAL UE_API FText FormatKnobRandomOffset(const FKnobSpec& Spec, float Offset);

	// BypassText at the bypass end, else the value with the knob's units, even outside the knob's range.
	UE_INTERNAL UE_API FText FormatKnobValue(const FKnobSpec& Spec, float Value);

	// The knob a card's bank shows for Knob, apart from the lanes: the shared value for a level knob, and in Single
	// mode the one entry's for a time knob. Unset for a time knob in Selector mode, which each wave's lane holds, and
	// for a knob whose value the view's rules never apply (see IsKnobAppliedByRules).
	UE_INTERNAL UE_API TOptional<FKnobTarget> GetBankKnobTarget(const FContainerView& View, EKnob Knob);

	// The exact waves a play of View's container can use, which the card draws: the sound in Single mode, the waves in
	// Selector mode, loaded if they are not yet. Empty entries and other classes are left out.
	UE_INTERNAL UE_API TArray<const USoundWave*> GetCardWaves(const FContainerView& View);

	// The wave of View's entry at Index, loaded if it is not yet, if it is an exact wave; null otherwise.
	UE_INTERNAL UE_API const USoundWave* GetEntryWave(const FContainerView& View, int32 Index);

	UE_INTERNAL UE_API float GetKnobDefaultValue(EKnob Knob);

	// The knob a drag on that lane handle edits: Attack and Decay for the fades, Volume for the level, Start and Stop
	// for the window's bounds.
	UE_INTERNAL UE_API EKnob GetKnobForLaneHandle(EWaveformLaneHandle Handle);

	// Binding path of the knob's value within the container at ContainerPath, e.g.
	// "<ContainerPath>.ContainerData.Volume" or "<ContainerPath>.SoundData[2].EntryData.AttackTime".
	UE_INTERNAL UE_API FName GetKnobPropertyPath(FName ContainerPath, const FKnobTarget& Target);

	// Binding path of the wave of the entry at EntryIndex in the container at ContainerPath,
	// "<ContainerPath>.SoundData[EntryIndex].SoundWave".
	UE_INTERNAL UE_API FName GetWavePropertyPath(FName ContainerPath, int32 EntryIndex);

	// The property the knob's value is, in FSoundContainerPlaybackData for a shared value or in
	// FSoundContainerEntryPlaybackData for an entry's, which decides the parameters that can drive it. Null for
	// a time knob without an entry.
	UE_INTERNAL UE_API const FProperty* GetKnobProperty(const FKnobTarget& Target);

	// The span of the arc a play can pick the knob's value within, in arc positions: Value moved by Offset either way, kept
	// within the arc. Unset with no offset, and for a bypassed filter, which a play leaves bypassed.
	UE_INTERNAL UE_API TOptional<FVector2f> GetKnobRandomArcSpan(const FKnobSpec& Spec, float Value, float Offset);

	// TimeLimitSeconds is the top of the Start, Stop, Attack, Decay and Release arcs (see GetKnobTimeLimit); the other
	// knobs ignore it. bStacked words a level knob's tooltip for an entry's own value, which stacks on the shared one.
	UE_INTERNAL UE_API FKnobSpec GetKnobSpec(EKnob Knob, float TimeLimitSeconds, bool bStacked = false);

	// The longest time a time knob of the entry at EntryIndex means anything: its wave's length. INDEX_NONE takes the
	// longest of View's card waves (see GetCardWaves). 10 s without a wave.
	UE_INTERNAL UE_API float GetKnobTimeLimit(const FContainerView& View, int32 EntryIndex);

	// The length an entry's time knobs span over Wave: the wave's length, or 10 s with no wave, as before a sound is picked.
	// A wave taking the place of Wave, or of none, scales the entry's time values from it (see ScaleEntryTimeValues).
	UE_INTERNAL UE_API float GetWaveTimeLimit(const USoundWave* Wave);

	// The knob a drag of Handle on the lane of the entry at EntryIndex edits: the shared Volume for the level in Sound
	// mode, the entry's own in Selector mode, and the entry's value for every other handle.
	UE_INTERNAL UE_API FKnobTarget GetLaneHandleTarget(const FContainerView& View, EWaveformLaneHandle Handle, int32 EntryIndex);

	// Every selection rule a selector can use: the FSoundContainerMode_Selector subtypes not marked Abstract or Hidden,
	// sorted by display name, so a rule struct added anywhere is listed.
	UE_INTERNAL UE_API TArray<const UScriptStruct*> GetSelectorRuleTypes();

	// Binding path of View's Single mode sound, the first entry's wave of its container (see GetWavePropertyPath).
	UE_INTERNAL UE_API FName GetSoundPropertyPath(const FContainerView& View);

	// The wave Single mode plays: the first entry's, loaded if it is not yet. Null in Selector mode, and for a wave the
	// container does not hold (see UE::SoundContainer::LoadEntryWave).
	UE_INTERNAL UE_API USoundWave* LoadSound(const FContainerView& View);

	// Whether the card has a lane, and with it the Loop toggle (see FSoundContainer::PlaybackMode): Single mode's wave,
	// or a selector entry's, once loaded, as the card loads them to draw them. Never loads a wave, as the Inspector
	// asks every frame.
	UE_INTERNAL UE_API bool HasLane(const FContainerView& View);

	// The parameter a binding drives the value at PropertyPath with, as View's bindings answer (see
	// FContainerBindings::FindBoundParameter): one on the path itself, else on the nearest UStruct that holds it, such as
	// its entry or the container, whose binding drives every value inside. OutBoundPath is the path the binding is on.
	// None while neither is bound, as always for a view without bindings.
	UE_INTERNAL UE_API FName FindBoundParameter(const FContainerView& View, FName PropertyPath, FName* OutBoundPath = nullptr);

	// Whether a binding drives the knob's value, on its path or one that holds it (see FindBoundParameter). Cheap enough to
	// evaluate per frame.
	UE_INTERNAL UE_API bool IsKnobBound(const FContainerView& View, const FKnobTarget& Target);

	// Whether the view's rules apply the knob's value: every one but Stop for a consumer that does not end a wave at its
	// window, Decay for one that does not fade it out and Release for one that does not release it (see
	// FSoundContainerRules). A card leaves out a knob its rules never apply.
	UE_INTERNAL UE_API bool IsKnobAppliedByRules(const FContainerView& View, EKnob Knob);

	// Whether the container, as it is set now, applies the knob's value: its rules apply it, and its settings do not leave it
	// out, as a loop leaves out a fade out to its window's end (see FSoundContainer::PlaybackMode). A card
	// grays out a knob its rules apply but its settings leave out.
	UE_INTERNAL UE_API bool IsKnobApplied(const FContainerView& View, EKnob Knob);

	// Whether Value is the knob's bypass value (see EKnobBypassEnd).
	UE_INTERNAL UE_API bool IsKnobBypassed(const FKnobSpec& Spec, float Value);

	// Whether the knob's value differs from its default.
	UE_INTERNAL UE_API bool IsKnobEdited(const FSoundContainer& Sounds, const FKnobTarget& Target);

	// Whether Asset is an exact USoundWave, the only asset a container holds (see UE::SoundContainer::CanHoldWave). Reads
	// only the class path, so nothing loads.
	UE_INTERNAL UE_API bool IsWaveAsset(const FAssetData& Asset);

	// Whether a binding drives the Single mode wave, on its path or one that holds it (see FindBoundParameter). Cheap
	// enough to evaluate per frame.
	UE_INTERNAL UE_API bool IsSoundBound(const FContainerView& View);

	// Whether a binding drives View's whole container, on the container's own path: the card then shows the
	// binding's default and disables every control, the shared knobs' bindings included, as the binding supplies all of
	// it. Cheap enough to evaluate per frame.
	UE_INTERNAL UE_API bool IsContainerBound(const FContainerView& View);

	// Whether a binding names the entry at EntryIndex: its wave, or one of its values.
	UE_INTERNAL UE_API bool IsEntryBound(const FContainerView& View, int32 EntryIndex);

	// Whether the knob's value stays at its default, taking no edit or binding, while a binding of its own supplies the wave
	// of the entry the value belongs to, since the wave can then be any wave. A shared value never does.
	UE_INTERNAL UE_API bool IsKnobHeldAtDefault(const FContainerView& View, const FKnobTarget& Target);

	// Whether the knob's value randomizes (see CanRandomizeKnob): its random offset is above zero, which alone moves a play,
	// or Randomize is on with the offset still at zero, which the card shows to set. False while the container, or the
	// knob's entry, holds no playback data.
	UE_INTERNAL UE_API bool IsKnobRandomized(const FSoundContainer& Sounds, const FKnobTarget& Target);

	// Whether Knob is a time value: Start, Stop, Attack, Decay or Release, which belong to an entry's wave.
	UE_INTERNAL UE_API bool IsTimeKnob(EKnob Knob);

	// Arc position that draws Value. A bypassed filter sits at its bypass end; any other value outside the
	// knob's range sits at the nearer end.
	UE_INTERNAL UE_API float KnobValueToArcPosition(const FKnobSpec& Spec, float Value);

	// What a lane drag of Handle writes to its knob, the inverse of MakeLaneEnvelope: the level's linear gain as decibels,
	// less LevelOffsetDecibels (the shared Volume an entry's own stacks on), within the Volume knob's range, whose top
	// rises to LevelAtPressDecibels, the value as the drag began, so a level typed in above the range drags down from where
	// it is rather than jump; a window end at the wave's end (-1, as FWaveformLaneEnvelope has it) as Stop's 0, "end"; and
	// anything else as the lane reports it.
	UE_INTERNAL UE_API float LaneHandleValueToKnobValue(EWaveformLaneHandle Handle, float Value, float LevelOffsetDecibels = 0.0f, float LevelAtPressDecibels = TNumericLimits<float>::Lowest());

	// What the lane of the entry at EntryIndex draws of Sounds: the entry's StartTime and StopTime as the window, its
	// AttackTime as the ramp from the window's start and DecayTime as the ramp up to its end, and the shared Volume as the
	// level, with the entry's own added while bStacked. ReleaseTime is left out because it applies on Stop, not at a place
	// in the asset.
	UE_INTERNAL UE_API FWaveformLaneEnvelope MakeLaneEnvelope(const FSoundContainer& Sounds, int32 EntryIndex, bool bStacked);

	// The lane of the entry at EntryIndex as the container plays it: MakeLaneEnvelope, stacked in Selector mode, without a
	// window end or a fade out the container does not apply, and with the wave before the start playing when the container
	// plays it there too, as a loop's later passes do (see FSoundContainer::PlaybackMode).
	UE_INTERNAL UE_API FWaveformLaneEnvelope MakeCardLaneEnvelope(const FContainerView& View, int32 EntryIndex);

	// A random offset as ParseKnobValue reads a value, after a plus-minus sign, a plus or a minus, and as its size, since it
	// reaches both ways. The BypassText reads as nothing.
	UE_INTERNAL UE_API TOptional<float> ParseKnobRandomOffset(const FKnobSpec& Spec, const FText& Text);

	// A number in the current culture's decimal format or with a point, optionally followed by the knob's units, or
	// the knob's BypassText. Unset for anything else.
	UE_INTERNAL UE_API TOptional<float> ParseKnobValue(const FKnobSpec& Spec, const FText& Text);

	// The random offset of the knob's value; zero for a knob that cannot randomize, for one that does not, or while the
	// container, or the knob's entry, holds no playback data.
	UE_INTERNAL UE_API float ReadKnobRandomOffset(const FSoundContainer& Sounds, const FKnobTarget& Target);

	// The knob's value, or its default while the container or the entry holds no playback data.
	UE_INTERNAL UE_API float ReadKnobValue(const FSoundContainer& Sounds, const FKnobTarget& Target);

	// What dropping Assets on View's card or row does. In Single mode, one wave replaces the wave, and several add
	// their waves, switching to Selector mode; a binding on the wave refuses both. In Selector mode, the waves are
	// added. Only exact USoundWaves fit (see IsWaveAsset). None on a read-only row, and when no asset fits or the
	// entries already hold every dropped wave.
	UE_INTERNAL UE_API ESoundDrop ResolveSoundDrop(const FContainerView& View, TConstArrayView<FAssetData> Assets, bool bIsReadOnly);

	// The asset among Assets that a drop on the selector row of the entry at EntryIndex puts in place of the entry's wave:
	// the first exact USoundWave, read from its class alone, as a dragged asset need not be loaded. Null in any other mode,
	// on a read-only row, past the entries, or while a binding drives the entry's wave. A drop anywhere else on the card
	// adds waves (see ResolveSoundDrop).
	UE_INTERNAL UE_API const FAssetData* FindReplacementWave(const FContainerView& View, int32 EntryIndex, TConstArrayView<FAssetData> Assets, bool bIsReadOnly);

	// Makes Sound the one wave of Sounds, a container no binding reaches, in Single mode: the one entry keeps its
	// playback values, scaled to a new wave's length, under the default rules (see GetDefaultRules). Null empties the
	// entry and keeps it. Writes nothing for a wave the container does not hold (see UE::SoundContainer::CanHoldWave).
	UE_INTERNAL UE_API void ApplySound(FSoundContainer& Sounds, USoundWave* Sound);

	// Makes Sound the one wave of Sounds in Single mode, as the overload above does, under View's rules. View is the
	// view of Sounds, whose bindings keep the values they drive.
	UE_INTERNAL UE_API void ApplySound(const FContainerView& View, FSoundContainer& Sounds, USoundWave* Sound);

	// Gives Sounds a new mode of ModeType, conformed under View's rules, unless it has a mode of that type already,
	// which keeps that mode's settings and is only conformed. Single mode's entry, left empty by a clear, goes on the
	// way into a selector, where it would stay first as a row no play picks, unless a binding names it (see
	// IsEntryBound). View is the view of Sounds, which an edit writes.
	UE_INTERNAL UE_API void SwitchMode(const FContainerView& View, FSoundContainer& Sounds, const UScriptStruct& ModeType);

	// Puts Wave in place of the wave of the entry at Index. The entry keeps its values, its window, fades and release scaled
	// to Wave's length from its old wave's, or from the knobs' default span for an entry with none (see
	// ScaleEntryTimeValues). View is the view of Sounds, whose bindings keep the values they drive. Writes nothing for a
	// wave the container does not hold.
	UE_INTERNAL UE_API void WriteEntryWave(const FContainerView& View, FSoundContainer& Sounds, int32 Index, USoundWave* Wave);

	// The exact waves among Waves that View's entries do not hold yet, in order and without repeats. Matches a held
	// wave by its loaded object too, which a redirect from a renamed asset leads to where the stored path does not.
	UE_INTERNAL UE_API TArray<USoundWave*> FindNewWaves(const FContainerView& View, TConstArrayView<USoundWave*> Waves);

	// Stores whether the knob's value randomizes, and its random offset, floored at zero, as WriteKnobValue stores the
	// value, giving the container or the entry its playback data first if it holds none. Stopping randomizing
	// sets the offset back to zero, as a play reads only the offset. Writes nothing for a knob that cannot randomize.
	UE_INTERNAL UE_API void WriteKnobRandomized(FSoundContainer& Sounds, const FKnobTarget& Target, bool bRandomize);
	UE_INTERNAL UE_API void WriteKnobRandomOffset(FSoundContainer& Sounds, const FKnobTarget& Target, float Offset);

	// Stores Value in the knob's field, floored at zero for every field but Volume and PitchShift, as their ClampMin
	// metadata says. The container or the entry gets its playback data first if it holds none, and Single mode's
	// one entry is made if there is none. Writes nothing for a time knob without an entry, or past the last entry.
	UE_INTERNAL UE_API void WriteKnobValue(FSoundContainer& Sounds, const FKnobTarget& Target, float Value);

	// Scales the time values of the entry at EntryIndex, its window, fades and release, by NewSeconds / OldSeconds, as a
	// wave of another length takes the entry's place, so each keeps its place on its knob: a 0.5 s fade in on a 1 s wave
	// becomes 0.25 s on a 0.5 s one, and a first wave scales from the 10 s the knobs span without one (see
	// GetWaveTimeLimit). A value a binding drives keeps its own (see IsKnobBound), a zero one stays without a write, and
	// nothing changes unless both lengths are known. View is the view of Sounds.
	UE_INTERNAL UE_API void ScaleEntryTimeValues(const FContainerView& View, FSoundContainer& Sounds, int32 EntryIndex, float OldSeconds, float NewSeconds);
} // namespace UE::SoundContainer::Editor::CardModel

#undef UE_API
