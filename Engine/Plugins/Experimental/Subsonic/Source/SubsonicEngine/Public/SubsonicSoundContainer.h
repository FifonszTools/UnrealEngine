// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "Misc/CoreMiscDefines.h"
#include "Misc/EnumClassFlags.h"
#include "Misc/Optional.h"
#include "StructUtils/InstancedStruct.h"
#include "Templates/Function.h"
#include "Templates/Tuple.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "SoundContainer.h"
#include "UObject/SoftObjectPtr.h"

class UObject;
class UScriptStruct;
class USoundBase;
class USoundWave;
struct FAssetData;
struct FSoftObjectPath;

#define UE_API SUBSONICENGINE_API

namespace UE::Subsonic
{
	// Subsonic's layer of the sound container. SoundContainer.h, in the SoundContainer plugin, holds the container
	// itself: FSoundContainer, its entries, modes and rules, and the stacking, randomizing and window math. This header
	// holds what Subsonic adds to it: the actions that play from a container, loading through executors, bindings into
	// it, and the live updates of what a play started.
	//
	// What Play Source and Play Sound play. Each holds one of two kinds in an instanced struct at Context.Sound: a MetaSound
	// (FGeneratorSourcePlaySound_MetaSound, FActiveSoundPlaySound_MetaSound) at Context.Sound.MetaSound, which plays with the
	// action's source parameters, or a container (FGeneratorSourcePlaySound_SoundContainer,
	// FActiveSoundPlaySound_SoundContainer) at Context.Sound.Container, which plays under the action's FSoundContainerRules
	// (FGeneratorSourcePlayContext::GetSoundRules, FActiveSoundPlayContext::GetSoundRules). The container holds exact
	// SoundWaves only (UE::SoundContainer::CanHoldWave), in Single mode and in a selector alike, and its pickers offer only
	// those (UE::SoundContainer::Editor::CardModel::IsWaveAsset). Play Sound's MetaSound is a UMetaSoundSource. Play Source's
	// is any MetaSound that declares the UE.Source interface and an output format
	// (FGeneratorSourcePlayContext::CanTakeMetaSound), and a MetaSound Patch among them plays nothing yet. A switch of kinds
	// starts the new kind empty. A loop never ends, so the next play on its name stops it whatever the trigger mode.
	// SoundContainer::MakeBuiltInParameterStore turns a pair of playback values into the store a GeneratorSource or a sound
	// applies, under their BuiltInParameters names.
	//
	// Loading. USubsonicSoundContainerDataStore loads the waves for each executor. Under Load on Execution it loads a
	// pick as the play picks it, and keeps the wave loaded while the executor that played it is registered. Under Load
	// with Parent each executor of the collection requests the waves of its enabled actions as it registers, without
	// waiting for them (SoundContainer::GatherWavesToLoadWithParent), and lets them go as it unregisters. It finds the
	// containers by reflection, through UE::SoundContainer::ForEachContainer, so any action holding one is covered. Play
	// Sound's MetaSound, a soft reference, loads the same way whatever the load behavior, found through its consumer's
	// MetaSoundPath; Play Source's is a hard reference, which loads with the collection.
	//
	// Bindings. An entry's wave and every value bind by path, e.g. "<Container>.SoundData[2].SoundWave" or
	// "<Container>.SoundData[2].EntryData.Volume"; an object parameter can drive the soft wave (see
	// BindingUtils::CopyCompatibleValue). Read a container through ResolveParameter, which overlays all of them on a
	// copy. A binding on the whole container supplies everything in it, the shared values included, so nothing under
	// it takes a binding of its own (SoundContainer::CanBindInContainer), and binding it removes the bindings inside
	// it, which would override it (SoundContainer::RemoveBindingsUnderBoundContainer). A binding on an entry's wave
	// alone holds the entry's values at their defaults, with no bindings of their own
	// (SoundContainer::ResetValuesOfBoundWaves), since the wave can then be any wave. While the container loops, an
	// entry's StopTime and DecayTime take no binding, as a loop never reaches its window's end
	// (SoundContainer::IsBindingLeftOutByLoop). A member marked NoBinding takes none. The container and its playback
	// data are BlueprintTypes, so a parameter can hold a whole container. A play keeps what it resolved and the random
	// amounts it picked (FSoundContainerPlay), so a value that a binding changes during the play moves by the same
	// amounts (SoundContainer::FPlayLevelUpdater).
	//
	// Consumer registration. An action holds an FSoundContainer member, conforms it under its rules as its editors
	// change the mode or the entries, picks with PickIndex on a copy of its shuffle
	// (USubsonicSoundContainerDataStore::FindOrAddShuffle), loads the pick through LoadWave, keeps the one it plays
	// with KeepWave, and reads the data types its rules name. Its module registers the type as a consumer
	// (SoundContainer::RegisterConsumer), naming the container's path and the rules, so the editor hosts the
	// container's card for it; the rules also say which entry values it applies, and a hook, where it has one, sends
	// an action's authored values to the sound it plays, so an audition hears a live edit. Play Sound, which cannot end
	// a wave at a point in it, times its window's end with UE::SoundContainer::TimeWindowEnd. Validation runs the
	// container's own checks through SoundContainer::ValidateSounds. Play Source and Play Sound adopt it so.

	namespace Core
	{
		struct FExecutorContext;
		struct FObservedBindingChange;
		struct FSubsonicEventActionBase;
		struct FSubsonicEventCollectionDefinition;
		struct FSubsonicExecutor;

		namespace Validation
		{
			struct FSubsonicDataValidationContext;
		} // namespace Validation
	} // namespace Core

	struct FGeneratorSourceParameterStore;

	// What a play of a container started a sound with, through which a bound value that changes during the play brings the sound
	// in line (see Core::FSubsonicEventActionBase::OnBoundValuesChanged and SoundContainer::FPlayLevelUpdater): the action that
	// played, the entry it picked, the shared values and the entry's as the play resolved them, before the random amounts it
	// picked, and those amounts, so the sound keeps them. A value an execution read from its event stays as that execution read
	// it, as a later change reads only the bindings that changed.
	struct FSoundContainerPlay
	{
		// The action that played, for identity only and never read through: the memory it executed from, which stays put as an
		// edit moves the action within its event.
		const void* ActionId = nullptr;

		// The entry the play picked.
		int32 EntryIndex = INDEX_NONE;

		// Whether the sound plays with a MetaSound's inputs rather than the container's level, pitch and filters.
		bool bPlaysInputs = false;

		// Whether the entry's level, pitch and filters stack on the shared ones, as a selector's wave's do.
		bool bStacksEntryLevels = false;

		FSoundContainerPlaybackData Shared;
		FSoundContainerEntryPlaybackData Entry;
		FSoundContainerRandomDeltas SharedDeltas;
		FSoundContainerRandomDeltas EntryDeltas;
	};

	// An action type that plays from a sound container it holds: where the container is, and the action's rules, and, for an
	// action that can play a MetaSound in its place, where that is. The module that owns the type registers it (see
	// SoundContainer::RegisterConsumer), so an editor that cannot see the type can still find them.
	struct FSoundContainerConsumer
	{
		// Action-relative binding path of the container, e.g. "Context.Sound.Container". It resolves only while the action
		// holds a container rather than a MetaSound.
		FName ContainerPath;

		// Action-relative binding path of the MetaSound the action plays in place of a container, e.g.
		// "Context.Sound.MetaSound", which resolves only while it holds the MetaSound; None for an action that plays only a
		// container. A soft reference there loads with the executor (see SoundContainer::GatherWavesToLoadWithParent).
		FName MetaSoundPath;

		const FSoundContainerRules* Rules = nullptr;

#if WITH_EDITOR
		// Drops the parameters the action holds for a MetaSound that its sound no longer offers, after an edit of its sound
		// or its mode. Returns whether it dropped any. Unset for an action that holds none.
		TFunction<bool(Core::FSubsonicEventActionBase& Action)> RemoveStaleParameters;

		// Sends Action's authored values to the sound its name plays for Executor, as an audition hears a live edit of it.
		// Unset for an action whose sound takes no live values.
		TFunction<void(const Core::FSubsonicExecutor& Executor, const Core::FSubsonicEventActionBase& Action)> PushAuditionValues;

		// Whether a picker offers Asset for the action's MetaSound, from its asset data where that answers, so a picker loads
		// nothing. Unset for an action that plays only a container.
		TFunction<bool(const FAssetData& Asset)> IsMetaSoundAsset;

		// Switches Action to its MetaSound, a new one unless it holds one already, and sets it to MetaSound, or clears it for
		// null. A switch drops the container and the bindings inside it (see SoundContainer::RemoveBindingsOutsideHeldKind).
		// Returns false, changing nothing, for a MetaSound the action cannot play. Unset for an action that plays only a
		// container.
		TFunction<bool(Core::FSubsonicEventActionBase& Action, UObject* MetaSound)> SwitchToMetaSound;

		// Switches Action to a container, a new one conformed to Single mode unless it holds one already, and returns it. A
		// switch drops the MetaSound and a binding on it. Unset for an action that plays only a container.
		TFunction<FSoundContainer&(Core::FSubsonicEventActionBase& Action)> SwitchToSounds;
#endif // WITH_EDITOR
	};

	namespace SoundContainer
	{
		// The level, pitch and filters of a container's shared values or of an entry's (see
		// FSoundContainerPlaybackData).
		enum class ELevels : uint8
		{
			None = 0,
			Volume = 1 << 0,
			PitchShift = 1 << 1,
			LowpassCutoff = 1 << 2,
			HighpassCutoff = 1 << 3,
			All = Volume | PitchShift | LowpassCutoff | HighpassCutoff
		};
		ENUM_CLASS_FLAGS(ELevels);

		// What a binding on Path sets of the container at ContainerPath, both action-relative binding paths, among the values a
		// sound takes while it plays: one level, of the shared values or of an entry's, or the levels of what holds them, the
		// shared values, an entry's values, an entry, the entries or the container. None for a window, fade or release value,
		// which shapes only a play's start or end, for a wave, which only the next play takes, and for a path outside the
		// container (see FindBoundLevels).
		struct FBoundLevels
		{
			enum class EHolder : uint8
			{
				None,
				Level,
				SharedValues,
				EntryValues,
				Entry,
				Entries,
				Container
			};

			EHolder Holder = EHolder::None;

			// The level of a Level binding, and all of them for a holder.
			ELevels Levels = ELevels::None;

			// Whether a Level binding is on the shared values rather than an entry's.
			bool bShared = false;

			// The entry of a Level binding on an entry's values, or of an EntryValues or Entry binding; INDEX_NONE otherwise.
			int32 EntryIndex = INDEX_NONE;

			// Whether the binding sets levels of the shared values, and of the entry at Index.
			UE_INTERNAL UE_API bool SetsShared() const;
			UE_INTERNAL UE_API bool SetsEntry(int32 Index) const;
		};
		UE_INTERNAL UE_API FBoundLevels FindBoundLevels(FName ContainerPath, FName Path);

		// What an observed binding of a sound container consumer sets in what plays, which the consumer packs into the key it
		// gives the binding (see Core::FSubsonicEventActionBase::ObservesBoundValue), so a change of the binding needs no
		// reading of its path: levels of its container, the store of a MetaSound's inputs, or a routing value such as the
		// attenuation.
		struct FLiveValueKey
		{
			enum class EValue : uint8
			{
				None,
				Levels,
				SourceParameters,
				Routing
			};

			EValue Value = EValue::None;
			FBoundLevels Levels;

			UE_INTERNAL UE_API uint32 Pack() const;
			UE_INTERNAL UE_API static FLiveValueKey Unpack(uint32 Key);
		};

		// Whether a binding on Path sets a value of the parameter store at StorePath: the store, its bag or a parameter.
		UE_INTERNAL UE_API bool IsInParameterStore(FName StorePath, FName Path);

		// Keeps of Store, the parameter store at StorePath in Action, only the parameters Changes set: a binding on a parameter,
		// or on a value inside one, sets that parameter, and one on the store or on its bag sets each parameter that has no
		// binding of its own, which sets it instead.
		UE_INTERNAL UE_API void KeepChangedParameters(const Core::FSubsonicEventActionBase& Action, FGeneratorSourceParameterStore& Store, FName StorePath, TConstArrayView<Core::FObservedBindingChange> Changes);

		// Levels a live update sends the sound of a generator source, each as the play moved it: the shared values
		// SharedLevels names, and a selector wave's own EntryLevels names, which stack with the shared ones. A level only
		// the entry moved stacks with the shared value the generator applies now, which a later Set Parameters can have
		// set, rather than the play's.
		struct FGeneratorLevels
		{
			ELevels SharedLevels = ELevels::None;
			ELevels EntryLevels = ELevels::None;

			float Volume = 0.0f;
			float PitchShift = 0.0f;
			float LowpassCutoff = 0.0f;
			float HighpassCutoff = 0.0f;

			float EntryVolume = 0.0f;
			float EntryPitchShift = 0.0f;
			float EntryLowpassCutoff = 0.0f;
			float EntryHighpassCutoff = 0.0f;

			// The levels of Play that moved, the shared ones in SharedLevels and its entry's in EntryLevels, as it plays
			// them, moved by its random amounts.
			UE_INTERNAL UE_API static FGeneratorLevels Make(const FSoundContainerPlay& Play, ELevels SharedLevels, ELevels EntryLevels);
		};

		// Brings the plays of an action in line with changed bindings on levels of its container (see FSoundContainerPlay). A
		// binding on a level reads its parameter. One on a holder of levels reads the container it now supplies, once, for
		// each level no binding nearer the level sets, and for the entry a play picked only while that entry still holds the
		// wave the play plays. Each value is read once, as the first play that needs it is updated.
		class FPlayLevelUpdater
		{
		public:
			// ResolveSounds resolves the action's container as InContext reads it.
			UE_INTERNAL UE_API FPlayLevelUpdater(const Core::FSubsonicEventActionBase& InAction, FName InContainerPath, const Core::FExecutorContext& InContext, TFunction<FSoundContainer()> InResolveSounds);
			UE_INTERNAL UE_API ~FPlayLevelUpdater();

			// Adds a change of a binding that sets Levels.
			UE_INTERNAL UE_API void Add(const Core::FObservedBindingChange& Change, const FBoundLevels& Levels);

			bool IsEmpty() const
			{
				return Changes.IsEmpty();
			}

			// Brings Play, which plays Wave, in line with the changes. Adds the levels that moved, the shared ones to OutShared
			// and its entry's to OutEntry.
			UE_INTERNAL UE_API void Update(FSoundContainerPlay& Play, const USoundBase& Wave, ELevels& OutShared, ELevels& OutEntry);

		private:
			struct FChange
			{
				FName ParameterName;
				FBoundLevels Levels;
				TOptional<float> Value;
				bool bHasRead = false;
			};

			const FSoundContainer& GetSounds();

			const Core::FSubsonicEventActionBase& Action;
			FName ContainerPath;
			const Core::FExecutorContext& Context;
			TFunction<FSoundContainer()> ResolveSounds;
			TUniquePtr<FSoundContainer> Sounds;
			TArray<FChange, TInlineAllocator<4>> Changes;
		};

		// A store holding each built-in parameter under its BuiltInParameters name: Volume, PitchShift and the cutoffs from
		// Shared, and the window, fades and release from Entry. Entry's own level, pitch and cutoffs are left for the
		// consumer to stack.
		UE_INTERNAL UE_API FGeneratorSourceParameterStore MakeBuiltInParameterStore(const FSoundContainerPlaybackData& Shared, const FSoundContainerEntryPlaybackData& Entry);

		// Adds the path of each wave held by a WithParent container in the enabled actions of Collection's effective
		// events, and of each MetaSound such an action holds as a soft reference at its consumer's MetaSoundPath, once each,
		// to OutPaths. A disabled action never runs, so its sounds are left out.
		UE_INTERNAL UE_API void GatherWavesToLoadWithParent(const Core::FSubsonicEventCollectionDefinition& Collection, TArray<FSoftObjectPath>& OutPaths);

		// Action-relative binding path of the entry at Index of the container at ContainerPath,
		// "<ContainerPath>.SoundData[Index]".
		UE_INTERNAL UE_API FName MakeEntryPropertyPath(FName ContainerPath, int32 Index);

		// Action-relative binding path of that entry's wave, "<ContainerPath>.SoundData[Index].SoundWave".
		UE_INTERNAL UE_API FName MakeWavePropertyPath(FName ContainerPath, int32 Index);

		// Makes ActionStruct's actions a consumer of the container Consumer names, replacing any registration of the type.
		// Consumer.Rules must outlive the registration.
		UE_INTERNAL UE_API void RegisterConsumer(const UScriptStruct& ActionStruct, const FSoundContainerConsumer& Consumer);
		UE_INTERNAL UE_API void UnregisterConsumer(const UScriptStruct& ActionStruct);

		// The registration of ActionStruct, or of the nearest type it derives from that has one; null when none has.
		UE_INTERNAL UE_API const FSoundContainerConsumer* FindConsumer(const UScriptStruct& ActionStruct);

#if WITH_EDITOR
		// Whether a binding of Action can supply the wave of the entry at EntryIndex of the container at ContainerPath: one on
		// the wave, the entry, the entries or the container, which validation leaves to the play.
		UE_INTERNAL UE_API bool IsEntryWaveBound(const Core::FSubsonicEventActionBase& Action, FName ContainerPath, int32 EntryIndex);

		// Warns about the entries of Sounds that its mode will not play, as FSoundContainer::IsDataValid finds them,
		// leaving to the play an entry whose wave IsWaveBound says a binding can supply. Adds each finding to
		// OutValidationContext with its severity and message, from the "ActionConfig" producer.
		UE_INTERNAL UE_API void ValidateSounds(const FSoundContainer& Sounds, TFunctionRef<bool(int32 EntryIndex)> IsWaveBound, TArray<Core::Validation::FSubsonicDataValidationContext>& OutValidationContext);

		// Drops Action's bindings that name an entry at NumEntries or past it of the container at ContainerPath, as after a mode
		// switch kept fewer entries or a clear emptied them: a binding names its entry by index, so it would come to drive
		// whichever entry next takes that index. Returns true after dropping any.
		UE_INTERNAL UE_API bool RemoveBindingsPastEntries(Core::FSubsonicEventActionBase& Action, FName ContainerPath, int32 NumEntries);

		// Whether Action binds the whole container at ContainerPath. The binding then supplies everything in it, the shared
		// values included, so nothing in it takes a binding of its own (see CanBindInContainer).
		UE_INTERNAL UE_API bool IsContainerBound(const Core::FSubsonicEventActionBase& Action, FName ContainerPath);

		// Whether Action may add a binding on PropertyPath, the container at ContainerPath or a path inside it: always while
		// the container is not bound, and then only on the container itself.
		UE_INTERNAL UE_API bool CanBindInContainer(const Core::FSubsonicEventActionBase& Action, FName ContainerPath, FName PropertyPath);

		// The paths of Action's bindings inside the container at ContainerPath: on its entries, its shared values or anything
		// else in it. Binding the whole container removes them.
		UE_INTERNAL UE_API TArray<FName> FindBindingsInContainer(const Core::FSubsonicEventActionBase& Action, FName ContainerPath);

		// Drops Action's bindings inside the container at ContainerPath while the whole container is bound, since its binding
		// supplies everything in it. Returns true after dropping any.
		UE_INTERNAL UE_API bool RemoveBindingsUnderBoundContainer(Core::FSubsonicEventActionBase& Action, FName ContainerPath);

		// Warns when Action binds the whole container at ContainerPath and still has bindings inside it, which override what
		// the container's binding supplies, as data saved before an edit removed them can hold.
		UE_INTERNAL UE_API void ValidateContainerBindings(const Core::FSubsonicEventActionBase& Action, FName ContainerPath, TArray<Core::Validation::FSubsonicDataValidationContext>& OutValidationContext);

		// Whether the value at PropertyPath, in Sounds, the container at ContainerPath, takes no binding while Sounds loops:
		// an entry's StopTime or DecayTime, as a loop never reaches its window's end or fades out to it.
		UE_INTERNAL UE_API bool IsBindingLeftOutByLoop(const FSoundContainer& Sounds, FName ContainerPath, FName PropertyPath);

		// Drops Action's bindings that a loop leaves out (see IsBindingLeftOutByLoop) while Sounds, the container at
		// ContainerPath, loops. Returns true after dropping any.
		UE_INTERNAL UE_API bool RemoveBindingsLeftOutByLoop(Core::FSubsonicEventActionBase& Action, const FSoundContainer& Sounds, FName ContainerPath);

		// The paths of Action's bindings on the values of the entry at EntryIndex of the container at ContainerPath: on its
		// EntryData, or on a value inside it. Binding the entry's wave removes them.
		UE_INTERNAL UE_API TArray<FName> FindEntryValueBindings(const Core::FSubsonicEventActionBase& Action, FName ContainerPath, int32 EntryIndex);

		// Holds at their defaults, with no bindings, the values of every entry of Sounds, the container at ContainerPath, whose
		// wave a binding of Action's own supplies, since the wave can then be any wave, which the entry's window, fades and
		// levels were not authored for. Returns true after changing any.
		UE_INTERNAL UE_API bool ResetValuesOfBoundWaves(Core::FSubsonicEventActionBase& Action, FSoundContainer& Sounds, FName ContainerPath);

		// Drops Action's bindings inside KindPath, the instanced struct that holds the action's kind (e.g. "Context.Sound"),
		// that no longer resolve against ActionStruct, as after a switch of kinds: one on the MetaSound while the action holds
		// a container, or one inside the container while it holds a MetaSound. Returns true after dropping any.
		UE_INTERNAL UE_API bool RemoveBindingsOutsideHeldKind(Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, FName KindPath);
#endif // WITH_EDITOR
	} // namespace SoundContainer
} // namespace UE::Subsonic

#undef UE_API
