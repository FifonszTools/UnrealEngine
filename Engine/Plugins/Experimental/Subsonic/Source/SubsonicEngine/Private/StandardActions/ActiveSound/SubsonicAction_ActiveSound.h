// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Sound/SoundModulationDestination.h"
#include "StructUtils/InstancedStruct.h"
#include "SubsonicActiveSoundModifierBase.h"
#include "SubsonicEventCollection.h"
#include "SubsonicExecutor.h"
#include "SubsonicGeneratorSourceParameterStore.h"
#include "SubsonicPlayModes.h"
#include "SubsonicSoundContainer.h"
#include "UObject/ObjectPtr.h"

#include "SubsonicAction_ActiveSound.generated.h"


// Forward Declarations
class UMetaSoundSource;
class USoundAttenuation;
class USoundConcurrency;
class USoundWave;

namespace UE::Subsonic
{
	// The routing a Play Sound starts its sound with, which its modifiers set.
	struct FActiveSoundStartRouting
	{
		TObjectPtr<USoundAttenuation> Attenuation;
		TSet<TObjectPtr<USoundConcurrency>> Concurrency;
		FSoundModulationDefaultRoutingSettings ModulationRouting;
	};

	// One part of the routing a Play Sound starts its sound with, held in its Modifiers list as Modify Sound holds its own.
	// A later modifier of a kind replaces an earlier one.
	USTRUCT(meta = (Hidden))
	struct FActiveSoundPlayModifier
	{
		GENERATED_BODY()

		virtual ~FActiveSoundPlayModifier() = default;

		// Writes the modifier's part into Routing. A value a parameter can drive reads the one a binding on its path in
		// OwnerAction, under PathPrefix, the modifier's place in the list, has drive it from InContext; with no context, as
		// an audition's live edit has, the value as authored.
		virtual void ApplyTo(FActiveSoundStartRouting& Routing, const Core::FSubsonicEventActionBase& OwnerAction, FName PathPrefix, const Core::FExecutorContext* InContext) const
		{
		}
	};

	// Attenuates the sound by where the executor's parent is in the world. Without a place in a world, it is not
	// attenuated.
	//~ A parent with no transform to follow, or none in a world, leaves the sound unattenuated and unspatialized.
	//~ Reaches a playing sound live, which keeps whether it is spatialized from its start.
	USTRUCT(DisplayName = "Attenuation")
	struct FActiveSoundPlayModifier_Attenuation : public FActiveSoundPlayModifier
	{
		GENERATED_BODY()

		virtual void ApplyTo(FActiveSoundStartRouting& Routing, const Core::FSubsonicEventActionBase& OwnerAction, FName PathPrefix, const Core::FExecutorContext* InContext) const override;

		UPROPERTY(EditAnywhere, Category = "Subsonic")
		TObjectPtr<USoundAttenuation> Attenuation;
	};

	// The concurrency the sound starts under. It cannot change once the sound starts.
	//~ FActiveSound settles it once, when it starts.
	USTRUCT(DisplayName = "Concurrency")
	struct FActiveSoundPlayModifier_Concurrency : public FActiveSoundPlayModifier
	{
		GENERATED_BODY()

		virtual void ApplyTo(FActiveSoundStartRouting& Routing, const Core::FSubsonicEventActionBase& OwnerAction, FName PathPrefix, const Core::FExecutorContext* InContext) const override;

		UPROPERTY(EditAnywhere, Category = "Subsonic", meta = (NoBinding))
		TSet<TObjectPtr<USoundConcurrency>> Concurrency;
	};

	// Each modulation destination's value, whether it is modulated, its modulators and how they combine with the sound's
	// own. Reaches a playing sound live.
	USTRUCT(DisplayName = "Modulation Routing")
	struct FActiveSoundPlayModifier_ModulationRouting : public FActiveSoundPlayModifier
	{
		GENERATED_BODY()

		virtual void ApplyTo(FActiveSoundStartRouting& Routing, const Core::FSubsonicEventActionBase& OwnerAction, FName PathPrefix, const Core::FExecutorContext* InContext) const override;

		UPROPERTY(EditAnywhere, Category = "Subsonic", meta = (NoBinding))
		FSoundModulationDefaultRoutingSettings ModulationRouting;
	};

	// What Play Sound plays, as one of two kinds: a MetaSound Source (FActiveSoundPlaySound_MetaSound) or a sound container
	// (FActiveSoundPlaySound_SoundContainer). The kinds are data only; FActiveSoundPlayContext reads them.
	USTRUCT(meta = (Abstract, Hidden))
	struct FActiveSoundPlaySound
	{
		GENERATED_BODY()
	};

	// One MetaSound Source, played with the action's source parameters.
	//~ The reference is soft, and the executor loads it as it registers, whatever the load behavior (see
	//~ SoundContainer::GatherWavesToLoadWithParent), so a play never waits on it. One a binding supplies loads as it plays.
	USTRUCT(DisplayName = "MetaSound")
	struct FActiveSoundPlaySound_MetaSound : public FActiveSoundPlaySound
	{
		GENERATED_BODY()

		UPROPERTY(EditAnywhere, Category = "Subsonic", meta = (DisplayName = "MetaSound"))
		TSoftObjectPtr<UMetaSoundSource> MetaSound;
	};

	// One exact SoundWave, or several to pick from each play, with the values they play with (see FSoundContainer).
	USTRUCT(DisplayName = "Sound Container")
	struct FActiveSoundPlaySound_SoundContainer : public FActiveSoundPlaySound
	{
		GENERATED_BODY()

		UPROPERTY(EditAnywhere, Category = "Subsonic")
		FSoundContainer Container;
	};

	// What Play Sound plays, a MetaSound Source or a sound container (see FActiveSoundPlaySound), and the parameters set on a
	// MetaSound.
	USTRUCT()
	struct FActiveSoundPlayContext
	{
		GENERATED_BODY()

		// Starts with the Sound Container kind, conformed: Single mode with its one entry, empty, and the playback values
		// GetSoundRules names.
		FActiveSoundPlayContext();

		// What Play Sound plays from a container: what Play Source plays, a wave alone or picked by a selector. It reads
		// FSoundContainerPlaybackData from the container and FSoundContainerEntryPlaybackData from each entry, except an
		// entry's ReleaseTime: a sound has no release. It cannot end a wave at a point in it either, so a timer ends an
		// entry's window (see FSubsonicActiveSoundInstance::StartWindowEnd).
		static const FSoundContainerRules& GetSoundRules();

		// The container of the Sound Container kind; null in MetaSound kind.
		const FSoundContainer* FindSounds() const;
		FSoundContainer* FindMutableSounds();

		// The MetaSound kind's reference to its MetaSound; null in Sound Container kind.
		const TSoftObjectPtr<UMetaSoundSource>* FindMetaSound() const;

		// Switches to the Sound Container kind, with a new container conformed to Single mode, unless it holds one already.
		// Returns the container.
		FSoundContainer& SwitchToSounds();

		// Switches to the MetaSound kind, unless it is that kind already, and sets MetaSound, or clears it for null. A switch
		// drops the container. Returns false, changing nothing, for anything but a MetaSound Source.
		bool SwitchToMetaSound(UObject* MetaSound);

		// Conforms the container to its mode under GetSoundRules (see FSoundContainer::Conform). Nothing in MetaSound kind.
		void ConformSoundsToMode();

		// The one sound a play plays, which takes the store's parameters, loaded if it is not yet: the MetaSound kind's
		// MetaSound Source, or Single mode's wave. Null for a selector, and while no sound is set.
		USoundWave* GetSound() const;

#if WITH_EDITOR
		// As on FGeneratorSourceContext, against the sound GetSound returns. RemoveStaleParameters keeps every parameter
		// while a sound is set but GetSound returns none.
		bool RemoveStaleParameters();
		void RepopulateInterfaceParameterMetadata();
#endif // WITH_EDITOR

		// What plays: a MetaSound Source, or a sound container of one exact SoundWave or several to pick from each play.
		//~ NoClear, since the action plays nothing without a kind.
		UPROPERTY(EditAnywhere, Category = "Subsonic", meta = (NoClear, ExcludeBaseStruct))
		TInstancedStruct<FActiveSoundPlaySound> Sound;

		// Parameters set on the MetaSound. A wave ignores the store.
		UPROPERTY(EditAnywhere, Category = "Parameters")
		FGeneratorSourceParameterStore SourceParameters;
	};

	// Runs its modifiers, in order, on the sound its handle names, while one is there. It never starts a sound of its own.
	USTRUCT(MinimalAPI, DisplayName = "Modify Sound", meta = (Category = "Sound"))
	struct FSubsonicEventAction_ActiveSoundModify : public Core::FSubsonicEventActionBase
	{
		GENERATED_BODY()

	public:
		virtual ~FSubsonicEventAction_ActiveSoundModify() = default;

		virtual void Execute(const Core::FSubsonicExecutor& InExecutor, const Core::FActionHandle& InHandle, const Core::FExecutorContext& InContext) const override;

#if WITH_EDITOR
		virtual FText GetDisplayInfo() const override;
		virtual const FSlateBrush* GetEditorIcon() const override;
#endif // WITH_EDITOR

		// The sound this modifies: the last one Play Sound started under the handle.
		UPROPERTY(EditAnywhere, Category = "Subsonic", meta = (NoBinding))
		FActiveSoundHandle Handle;

		UPROPERTY(EditAnywhere, Category = "Subsonic")
		TArray<TInstancedStruct<FSubsonicEventAction_ActiveSoundModifierBase>> Modifiers;
	};

	// Plays a sound under a name: a MetaSound Source, one wave, or one of several waves picked each play.
	//~ Played straight on the audio device with no UAudioComponent: a MetaSound with the parameters Context's store sets on
	//~ it; in Single mode, the container's wave played with Context's playback values; in Selector mode, one of several
	//~ waves, picked each play and played with the container's playback values and the wave's own, stacked on them.
	//~ Each play is a new sound, which takes the handle from the last one: the trigger mode decides what becomes of
	//~ that one, and how many may play at once, and the playback mode whether a wave loops. The modifiers set the
	//~ routing the sound starts with.
	USTRUCT(MinimalAPI, DisplayName = "Play Sound", meta = (Category = "Sound"))
	struct FSubsonicEventAction_ActiveSoundPlay : public Core::FSubsonicEventActionBase
	{
		GENERATED_BODY()

		virtual ~FSubsonicEventAction_ActiveSoundPlay() = default;

		virtual void Execute(const Core::FSubsonicExecutor& InExecutor, const Core::FActionHandle& InHandle, const Core::FExecutorContext& InContext) const override;

		// A playing sound takes the level, pitch and filters of the container's shared values and of its entries, and what
		// holds them, a MetaSound's inputs, and the attenuation. The window and the fade in shape only its start, and a
		// wave only the next play. The key says which (see SoundContainer::FLiveValueKey).
		virtual bool ObservesBoundValue(FName PropertyPath, uint32& OutKey) const override;

		// Brings each sound the action started under its handle that still plays, addressable or released, in line with the
		// bindings that changed: a wave's level, pitch and filters, moved by the random amounts its play picked (see
		// SoundContainer::FPlayLevelUpdater), a MetaSound's inputs, and the attenuation. A value its event passed stays.
		virtual void OnBoundValuesChanged(const Core::FSubsonicExecutor& InExecutor, const Core::FActionHandle& InHandle, const Core::FExecutorContext& InContext, TConstArrayView<Core::FObservedBindingChange> Changes) const override;

		// Action-relative binding path of the container in Context's Sound Container kind, "Context.Sound.Container".
		static FName MakeSoundsPropertyPath();

		// Action-relative binding path of the MetaSound in Context's MetaSound kind, "Context.Sound.MetaSound".
		static FName MakeMetaSoundPropertyPath();

		// Where the action's sound container is and what it plays from it, as the engine module registers them (see
		// SoundContainer::RegisterConsumer).
		static const FSoundContainerConsumer& GetSoundContainerConsumer();

#if WITH_EDITOR
		virtual const FSlateBrush* GetEditorIcon() const override;
		virtual void IsDataValid(const Core::FSubsonicEventCollectionDefinition& Definition, const Core::FSubsonicEvent& OwningEvent, int32 ActionIndex, TArray<Core::Validation::FSubsonicDataValidationContext>& OutValidationContext) const override;

		// Shows TriggerMode and MaxCount unless the sound plays until stopped, which the next play stops: a wave its container
		// loops (see FSoundContainer::PlaybackMode), or a MetaSound that does not declare the OneShot interface. Both show
		// while a binding supplies the sound, as a play can get another kind of sound, or another playback mode.
		virtual bool IsPropertyVisible(FName PropertyName) const override;

		virtual void OnPostLoad() override;

		// Drops the parameters the Sound does not expose, which a Sound set outside the Inspector, such as from the card,
		// leaves behind, the bindings inside the kind Context no longer holds after a switch (see
		// SoundContainer::RemoveBindingsOutsideHeldKind), and the bindings that name an entry past the end of Context's
		// container (see SoundContainer::RemoveBindingsPastEntries).
		virtual bool OnPostEditChange(const Core::FActionHandle& InHandle, bool bInIsInteractive, UObject* InOuter) override;
#endif // WITH_EDITOR

	public:
		// The name the sound plays under. Later actions use the name to reach it.
		//~ Shown as "Name", as the card picks the sound.
		UPROPERTY(EditAnywhere, Category = "Subsonic", meta = (NoBinding, DisplayName = "Name"))
		FActiveSoundHandle Handle;

		// What a play does when Max Count sounds already play under the name: Steal stops the oldest, and Limit skips
		// the play.
		//~ The next play stops a sound that plays until stopped instead, as nothing would address it again otherwise: a
		//~ looping wave, or a MetaSound that does not declare the OneShot interface.
		UPROPERTY(EditAnywhere, Category = "Subsonic", meta = (NoBinding))
		ESubsonicTriggerMode TriggerMode = ESubsonicTriggerMode::Limit;

		// The most sounds that can play at once under the name. With Steal, 1 plays one sound at a time.
		//~ Counts sounds playing to an end of their own, addressable or released.
		UPROPERTY(EditAnywhere, Category = "Subsonic", meta = (NoBinding, ClampMin = "1", UIMin = "1"))
		int32 MaxCount = 4;

		// What plays, and the parameters set on a MetaSound.
		//~ SourceParametersSoundClass hides the MetaSound store while the sound is a wave, and a sound has no release
		//~ for the store to set.
		UPROPERTY(EditAnywhere, Category = "Subsonic", meta = (SourceParametersSoundClass = "/Script/MetasoundEngine.MetaSoundSource", HiddenSourceParameters = "ReleaseTime"))
		FActiveSoundPlayContext Context;

		// The attenuation, concurrency and modulation routing the sound starts with. A later modifier replaces an
		// earlier one of its kind.
		UPROPERTY(EditAnywhere, Category = "Subsonic", meta = (ExcludeBaseStruct))
		TArray<TInstancedStruct<FActiveSoundPlayModifier>> Modifiers;
	};

	// Stops the sound its handle names. Sounds an earlier play released, such as One Shots, play out.
	USTRUCT(MinimalAPI, DisplayName = "Stop Sound", meta = (Category = "Sound"))
	struct FSubsonicEventAction_ActiveSoundStop : public Core::FSubsonicEventActionBase
	{
		GENERATED_BODY()

		virtual ~FSubsonicEventAction_ActiveSoundStop() = default;

		virtual void Execute(const Core::FSubsonicExecutor& InExecutor, const Core::FActionHandle& InHandle, const Core::FExecutorContext& InContext) const override;

#if WITH_EDITOR
		virtual const FSlateBrush* GetEditorIcon() const override;
#endif // WITH_EDITOR

		// The sound this stops: the last one Play Sound started under the handle.
		UPROPERTY(EditAnywhere, Category = "Subsonic", meta = (NoBinding))
		FActiveSoundHandle Handle;

		UPROPERTY(EditAnywhere, Category = "Parameters", meta = (InlineEditConditionToggle, NoBinding))
		bool bOverrideReleaseTime = false;

		// Fade to silence this stop takes before the sound ends, as Stop Source's release does. Without it, or at zero, the
		// sound stops at once.
		UPROPERTY(EditAnywhere, Category = "Parameters", meta = (EditCondition = "bOverrideReleaseTime", Units = "Seconds", ClampMin = "0"))
		float ReleaseTime = 0.0f;
	};
} // namespace UE::Subsonic
