// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "MetasoundDocumentInterface.h"
#include "Misc/CoreMiscDefines.h"
#include "Sound/SoundWave.h"
#include "StandardDataStores/SubsonicStandardDataStoreHandles.h"
#include "StructUtils/InstancedStruct.h"
#include "SubsonicEventCollection.h"
#include "SubsonicExecutor.h"
#include "SubsonicGeneratorSourceParameterStore.h"
#include "SubsonicParameterStore.h"
#include "SubsonicPlayModes.h"
#include "SubsonicSoundContainer.h"
#include "Templates/Function.h"
#include "UObject/ObjectPtr.h"
#include "UObject/ScriptInterface.h"

#include "SubsonicAction_GeneratorSource.generated.h"

struct FSlateBrush;

#define UE_API SUBSONICENGINE_API

namespace UE::Subsonic
{
	// What a play does to the name it plays on, resolved from the sound and the action's trigger and playback modes.
	struct FGeneratorSourceTrigger
	{
		// A USoundWave follows both modes. A UMetaSoundSource plays as its graph does: one that declares the OneShot
		// interface follows TriggerMode, and any other plays until stopped, so the next play stops it.
		UE_INTERNAL UE_API static FGeneratorSourceTrigger Make(const USoundWave& Sound, ESubsonicTriggerMode TriggerMode, ESoundContainerPlaybackMode PlaybackMode, int32 MaxCount);

		// What the modes make of any plain wave, known before the wave loads.
		UE_INTERNAL UE_API static FGeneratorSourceTrigger MakeForPlainWave(ESubsonicTriggerMode TriggerMode, ESoundContainerPlaybackMode PlaybackMode, int32 MaxCount);

		// Whether the play may start while the name has NumPlaying sounds playing, addressable or released. Only Limit
		// refuses a play, once NumPlaying reaches MaxCount.
		UE_INTERNAL UE_API bool CanPlay(int32 NumPlaying) const;

		// How many of the name's NumPlaying sounds the play stops, oldest first, to make room for itself. Under Steal, that is
		// enough to leave MaxCount - 1 playing, and otherwise none.
		UE_INTERNAL UE_API int32 CountToSteal(int32 NumPlaying) const;

		// The wave loops until it is stopped.
		bool bLoop = false;

		// The next play on the name stops the sound rather than leaving it to play out: a loop, or a MetaSound that plays until
		// stopped, since nothing would address it again once released.
		bool bStoppedByNextPlay = false;

		// A play at MaxCount stops the name's oldest sound (Steal) rather than being ignored (Limit).
		bool bSteal = false;

		// The most sounds the name may have playing. Zero, as for a sound the next play stops, is no limit.
		int32 MaxCount = 0;
	};

	// What Play Source plays, as one of two kinds: a MetaSound (FGeneratorSourcePlaySound_MetaSound) or a sound container
	// (FGeneratorSourcePlaySound_SoundContainer). The kinds are data only; FGeneratorSourcePlayContext reads them.
	USTRUCT(MinimalAPI, meta = (Abstract, Hidden))
	struct FGeneratorSourcePlaySound
	{
		GENERATED_BODY()
	};

	// One MetaSound, played with the action's source parameters.
	//~ It must declare the UE.Source interface and an output format (see FGeneratorSourcePlayContext::CanTakeMetaSound). A
	//~ MetaSound Patch that declares them warns and plays nothing, since a Generator Source plays only a MetaSound Source's
	//~ generator (see USubsonicGeneratorSourceDataStore::FindPlayableSound). The reference is hard, as CoreUObject has no
	//~ soft interface pointer, so the MetaSound loads with the collection.
	USTRUCT(MinimalAPI, DisplayName = "MetaSound")
	struct FGeneratorSourcePlaySound_MetaSound : public FGeneratorSourcePlaySound
	{
		GENERATED_BODY()

		UPROPERTY(EditAnywhere, Category = "Subsonic", meta = (DisplayName = "MetaSound"))
		TScriptInterface<IMetaSoundDocumentInterface> MetaSound;
	};

	// A sound container: one exact SoundWave, or several to pick from each play, with the values they play with.
	USTRUCT(MinimalAPI, DisplayName = "Sound Container")
	struct FGeneratorSourcePlaySound_SoundContainer : public FGeneratorSourcePlaySound
	{
		GENERATED_BODY()

		//~ Single mode: one entry, with its window, fades and release. Selector mode: SoundWaves, each with its own window,
		//~ fades and release, and level, pitch and filter values that stack on the container's.
		UPROPERTY(EditAnywhere, Category = "Subsonic")
		FSoundContainer Container;
	};

	// What Play Source plays, a MetaSound or a sound container (see FGeneratorSourcePlaySound), and the parameters set on a
	// MetaSound.
	USTRUCT(MinimalAPI)
	struct FGeneratorSourcePlayContext
	{
		GENERATED_BODY()

		// Starts as a sound container, conformed: Single mode with its one entry, empty, and the playback values
		// GetSoundRules names.
		UE_API FGeneratorSourcePlayContext();

		// What Play Source reads from a container: FSoundContainerPlaybackData from the container and
		// FSoundContainerEntryPlaybackData from each entry.
		UE_INTERNAL UE_API static const FSoundContainerRules& GetSoundRules();

		// Whether the MetaSound kind takes Asset: a MetaSound document that declares the UE.Source interface and an output
		// format. In the editor, it first waits for the task that versions Asset as it loads, which can change its
		// interfaces while they are read.
		UE_INTERNAL UE_API static bool CanTakeMetaSound(const UObject& Asset);

		// Whether a MetaSound declares the UE.Source interface and an output format, from the interfaces HasInterface says
		// it declares, as an editor reads them from asset registry tags.
		UE_INTERNAL UE_API static bool HasSourceInterfaces(TFunctionRef<bool(FName InterfaceName)> HasInterface);

		// The container of the Sound Container kind; null in MetaSound kind.
		UE_INTERNAL UE_API const FSoundContainer* FindSounds() const;
		UE_INTERNAL UE_API FSoundContainer* FindMutableSounds();

		// The MetaSound kind's MetaSound; null in Sound Container kind and while it is unset.
		UE_INTERNAL UE_API UObject* FindMetaSound() const;

		// Switches to the Sound Container kind, with a new container conformed to Single mode, unless it holds one already.
		// Returns the container.
		UE_INTERNAL UE_API FSoundContainer& SwitchToSounds();

		// Switches to the MetaSound kind, unless it is that kind already, and sets MetaSound, or clears it for null. A switch
		// drops the container. Returns false, changing nothing, if the kind does not take MetaSound (see CanTakeMetaSound).
		UE_INTERNAL UE_API bool SwitchToMetaSound(UObject* MetaSound);

		// Conforms the container to its mode under GetSoundRules (see FSoundContainer::Conform). Nothing in MetaSound kind.
		UE_INTERNAL UE_API void ConformSoundsToMode();

		// The one sound a play plays, which takes the store's parameters, loaded if it is not yet: the MetaSound kind's
		// MetaSound Source, or Single mode's wave. Null for a MetaSound Patch, which plays nothing yet, for a selector, and
		// while no sound is set.
		UE_INTERNAL UE_API USoundWave* GetSound() const;

		// Whether the container's mode is a ModeType or one of its subtypes, so FSoundContainerMode_Selector matches every
		// rule. False in MetaSound kind.
		template <typename ModeType>
		UE_INTERNAL bool IsSoundMode() const
		{
			const FSoundContainer* Sounds = FindSounds();
			return Sounds && Sounds->IsMode<ModeType>();
		}

		// The index into the container's entries of the one a play uses, as its mode picks it; INDEX_NONE plays nothing, as
		// in MetaSound kind.
		UE_INTERNAL UE_API int32 PickSoundIndex(TFunctionRef<FSoundContainerShuffle&()> GetShuffleState) const;

		// Switches to the Sound Container kind (see SwitchToSounds), sets the container's mode, then conforms it.
		UE_INTERNAL UE_API void SetSoundMode(TInstancedStruct<FSoundContainerMode> NewMode);

#if WITH_EDITOR
		// As on FGeneratorSourceContext, against the sound GetSound returns. RemoveStaleParameters keeps every parameter
		// while a sound is set but GetSound returns none: a MetaSound Patch, or a sound that fails to load.
		UE_INTERNAL UE_API TMap<FName, TArray<FAvailableSourceParameter>> GetAvailableParameters() const;
		UE_INTERNAL UE_API bool RemoveStaleParameters();
		UE_INTERNAL UE_API void RepopulateInterfaceParameterMetadata();
		UE_INTERNAL UE_API bool ResolveDefaultValue(FName ParamName, FAudioParameter& OutValue) const;
#endif // WITH_EDITOR

		// What plays: a MetaSound, or a sound container of one exact SoundWave or several to pick from each play.
		//~ NoClear and ExcludeBaseStruct keep one of the two kinds set. The card's Source menu switches kinds.
		UPROPERTY(EditAnywhere, Category = "Subsonic", meta = (NoClear, ExcludeBaseStruct))
		TInstancedStruct<FGeneratorSourcePlaySound> Sound;

		// Parameters set on the MetaSound. A wave ignores them.
		//~ Seeded from the parameter selector menu: the Default group always, Graph Inputs and interface groups when
		//~ the MetaSound exposes them.
		UPROPERTY(EditAnywhere, Category = "Parameters")
		FGeneratorSourceParameterStore SourceParameters;
	};

	// Plays a sound on a named Generator Source: a MetaSound, one wave, or one of several waves picked each play.
	//~ A MetaSound plays with the parameters Context's store sets on it. In Single mode, the container's wave plays with
	//~ Context's playback values; in Selector mode, one of several waves, picked each play and played with the container's
	//~ playback values and the wave's own, stacked on them. Under Limit, a container plays nothing, and loads no pick,
	//~ while its name has as many sounds playing as its Max Count allows, and one with no wave to pick stops none of them.
	USTRUCT(MinimalAPI, DisplayName = "Play Source", meta = (Category = "Generator Source"))
	struct FSubsonicEventAction_GeneratorSourcePlay : public Core::FSubsonicEventActionBase
	{
		GENERATED_BODY()

		virtual ~FSubsonicEventAction_GeneratorSourcePlay() = default;

		virtual void Execute(const Core::FSubsonicExecutor& InExecutor, const Core::FActionHandle& InHandle, const Core::FExecutorContext& InContext) const override;

		// A playing source takes the level, pitch and filters of the container's shared values and of its entries, and what
		// holds them, and a MetaSound's inputs. The window and the fades shape only a play's start and end, and a wave only the
		// next play. The key says which (see SoundContainer::FLiveValueKey).
		virtual bool ObservesBoundValue(FName PropertyPath, uint32& OutKey) const override;

		// Brings each sound the action started under its handle that still plays in line with the bindings that changed (see
		// USubsonicGeneratorSourceDataStore::UpdatePlayedSounds): a wave's level, pitch and filters, a selector wave's own
		// stacked on the shared ones, moved by the random amounts its play picked (see SoundContainer::FPlayLevelUpdater), and
		// a MetaSound's inputs, which reach only the addressable sound. A value its event passed stays.
		virtual void OnBoundValuesChanged(const Core::FSubsonicExecutor& InExecutor, const Core::FActionHandle& InHandle, const Core::FExecutorContext& InContext, TConstArrayView<Core::FObservedBindingChange> Changes) const override;

		// Action-relative binding path (see BindingUtils::MakePathName) of the container in Context's Sound Container kind,
		// "Context.Sound.Container".
		UE_INTERNAL UE_API static FName MakeSoundsPropertyPath();

		// Action-relative binding path of the entry at Index in Context's sound container,
		// "Context.Sound.Container.SoundData[Index]".
		UE_INTERNAL UE_API static FName MakeSoundEntryPropertyPath(int32 Index);

		// Action-relative binding path of the wave of the entry at Index, "Context.Sound.Container.SoundData[Index].SoundWave".
		UE_INTERNAL UE_API static FName MakeSoundPropertyPath(int32 Index);

		// Action-relative binding path of the MetaSound in Context's MetaSound kind, "Context.Sound.MetaSound".
		UE_INTERNAL UE_API static FName MakeMetaSoundPropertyPath();

		// Where the action's sound container is and what it plays from it, as the engine module registers them (see
		// SoundContainer::RegisterConsumer).
		UE_INTERNAL UE_API static const FSoundContainerConsumer& GetSoundContainerConsumer();

#if WITH_EDITOR
		virtual const FSlateBrush* GetEditorIcon() const override;

		virtual void IsDataValid(const Core::FSubsonicEventCollectionDefinition& Definition, const Core::FSubsonicEvent& OwningEvent, int32 ActionIndex, TArray<Core::Validation::FSubsonicDataValidationContext>& OutValidationContext) const override;

		// Shows TriggerMode and MaxCount unless the sound plays until stopped, which the next play stops: a wave its container
		// loops (see FSoundContainer::PlaybackMode), or a MetaSound that does not declare the OneShot interface. Both show
		// while a binding supplies the sound, as a play can get another sound, or another playback mode.
		virtual bool IsPropertyVisible(FName PropertyName) const override;

		virtual void OnPostLoad() override;

		// Drops the bindings that name an entry past the end of Context's container, as after a mode switch kept fewer
		// entries or a clear emptied them: a binding names its entry by index, so it would come to drive whichever entry
		// next takes that index. Returns true after dropping any.
		virtual bool OnPostEditChange(const Core::FActionHandle& InHandle, bool bInIsInteractive, UObject* InOuter) override;
#endif // WITH_EDITOR

	public:
		// The name of the generator source this plays on. Later actions use the name to reach it.
		//~ Shown as "Name", as the card picks the sound.
		UPROPERTY(EditAnywhere, Category = "Subsonic", meta = (NoBinding, DisplayName = "Name"))
		FGeneratorSourceHandle Handle;

		// What a play does when Max Count sounds already play under the name: Steal stops the oldest, and Limit skips
		// the play.
		//~ The next play stops a sound that plays until stopped instead, as nothing would address it again otherwise: a
		//~ looping wave, or a MetaSound that does not declare the OneShot interface.
		UPROPERTY(EditAnywhere, Category = "Subsonic", meta = (NoBinding))
		ESubsonicTriggerMode TriggerMode = ESubsonicTriggerMode::Limit;

		// The most sounds that can play at once under the name. With Steal, 1 plays one sound at a time.
		//~ Counts addressable and released sounds.
		UPROPERTY(EditAnywhere, Category = "Subsonic", meta = (NoBinding, ClampMin = "1", UIMin = "1"))
		int32 MaxCount = 4;

		// What plays, and the parameters set on a MetaSound.
		//~ SourceParametersSoundClass hides the MetaSound store while the sound is a plain wave.
		UPROPERTY(EditAnywhere, Category = "Subsonic", meta = (SourceParametersSoundClass = "/Script/MetasoundEngine.MetaSoundSource"))
		FGeneratorSourcePlayContext Context;
	};

	USTRUCT(MinimalAPI, DisplayName = "Set Parameters", meta = (Category = "Generator Source"))
	struct FSubsonicEventAction_GeneratorSourceSetParameters : public Core::FSubsonicEventActionBase
	{
		GENERATED_BODY()

		virtual ~FSubsonicEventAction_GeneratorSourceSetParameters() = default;

		virtual void Execute(const Core::FSubsonicExecutor& InExecutor, const Core::FActionHandle& InHandle, const Core::FExecutorContext& InContext) const override;

#if WITH_EDITOR
		virtual const FSlateBrush* GetEditorIcon() const override;

		virtual FText GetHeaderFormat() const override;

		virtual void IsDataValid(const Core::FSubsonicEventCollectionDefinition& Definition, const Core::FSubsonicEvent& OwningEvent, int32 ActionIndex, TArray<Core::Validation::FSubsonicDataValidationContext>& OutValidationContext) const override;
#endif // WITH_EDITOR

	public:
		// The generator source this sets parameters on.
		UPROPERTY(EditAnywhere, Category = "Subsonic", meta = (NoBinding))
		FGeneratorSourceHandle Handle;

		// Parameters to apply. No Sound is authored here; the parameters resolve against
		// whichever sound is live on the addressed source.
		UPROPERTY(EditAnywhere, Category = "Parameters")
		FGeneratorSourceParameterStore SourceParameters;
	};

	USTRUCT(MinimalAPI, DisplayName = "Stop Source", meta = (Category = "Generator Source"))
	struct FSubsonicEventAction_GeneratorSourceStop : public Core::FSubsonicEventActionBase
	{
		GENERATED_BODY()

		virtual ~FSubsonicEventAction_GeneratorSourceStop() = default;

		virtual void Execute(const Core::FSubsonicExecutor& InExecutor, const Core::FActionHandle& InHandle, const Core::FExecutorContext& InContext) const override;

#if WITH_EDITOR
		virtual const FSlateBrush* GetEditorIcon() const override;
#endif // WITH_EDITOR

	public:
		// The generator source this stops.
		UPROPERTY(EditAnywhere, Category = "Subsonic", meta = (NoBinding))
		FGeneratorSourceHandle Handle;

		UPROPERTY(EditAnywhere, Category = "Parameters", meta = (InlineEditConditionToggle, NoBinding))
		bool bOverrideReleaseTime = false;

		// Fade this stop takes in place of the Release Time the source was played with. Zero stops at once.
		UPROPERTY(EditAnywhere, Category = "Parameters", meta = (EditCondition = "bOverrideReleaseTime", Units = "Seconds", ClampMin = "0"))
		float ReleaseTime = 0.0f;
	};
} // namespace UE::Subsonic

#undef UE_API
