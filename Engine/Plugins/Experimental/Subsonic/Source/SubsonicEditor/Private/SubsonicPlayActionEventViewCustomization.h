// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Input/Reply.h"
#include "Internationalization/Text.h"
#include "Math/Vector2D.h"
#include "Misc/Optional.h"
#include "SoundContainer.h"
#include "SoundContainerCardModel.h"
#include "SubsonicActionEventViewCustomization.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectPtr.h"
#include "UObject/SoftObjectPath.h"
#include "Widgets/Views/STableRow.h"

class FDragDropEvent;
class FProperty;
class SWidget;
class UObject;
class UScriptStruct;
class USoundWave;
struct FAssetData;
struct FInstancedStruct;
struct FSoundContainer;
struct FSoundContainerEntryPlaybackData;

namespace UE::Subsonic
{
	struct FSoundContainerConsumer;
}

namespace UE::Subsonic::Editor
{
	namespace CardModel = UE::SoundContainer::Editor::CardModel;
}

// Helpers behind the sound container card, Play Source's and Play Sound's, over the action's sound container
// (see FCardAction) or, in the MetaSound kind, its MetaSound (see FCardMetaSound): the parts that read the action, its
// bindings and its type. The container's own model is CardModel's, which takes an FCardAction as the container view it is.
namespace UE::Subsonic::Editor::PlayActionCardModel
{
	// What a card shows: an action and its type, the sound container it plays from, and where that container is and what
	// the action plays from it (see SoundContainer::FindConsumer). As the container view it is (see
	// CardModel::FContainerView), it answers the container's bindings from the action's: FindBoundParameter for a value,
	// and IsEntryBound's test for an entry.
	struct FCardAction : public CardModel::FContainerView
	{
		FCardAction(const Core::FSubsonicEventActionBase& InAction, const UScriptStruct& InActionStruct, const FSoundContainer& InSounds, const FSoundContainerConsumer& InConsumer);

		// The action that holds the container, whose bindings drive values in it, and its type.
		const Core::FSubsonicEventActionBase* Action = nullptr;
		const UScriptStruct* ActionStruct = nullptr;

		const FSoundContainerConsumer& Consumer;
	};

	// The card action of Action, of the type ActionStruct, when that type plays from a sound container it holds; unset
	// otherwise.
	TOptional<FCardAction> FindCardAction(const Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct);

	// The card action of the context's action, resolved as FActionEventViewContext::FindAction resolves it.
	TOptional<FCardAction> FindCardAction(const FActionEventViewContext& Context);

	// The sound container of Action, of the type ActionStruct, for an edit to write, and the consumer it plays under; null
	// when that type plays from none, as in the MetaSound kind.
	FSoundContainer* FindMutableCardSounds(Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, const FSoundContainerConsumer*& OutConsumer);

	// The sound container of Action, of the type ActionStruct, for an edit to write, as FindMutableCardSounds finds it,
	// after switching an action in the MetaSound kind to the Sound Container kind, with a new container in Single mode
	// (see FSoundContainerConsumer::SwitchToSounds), as the card's Single and Selector entries do. Null when the type plays
	// from no container.
	FSoundContainer* FindOrSwitchToCardSounds(Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, const FSoundContainerConsumer*& OutConsumer);

	// What a card's row shows for an action in the MetaSound kind (see FSoundContainerConsumer::MetaSoundPath): the action
	// and its type, the consumer it plays under, and its MetaSound, by path, so a read every frame never loads it. The path
	// is null while no MetaSound is set.
	struct FCardMetaSound
	{
		const Core::FSubsonicEventActionBase* Action = nullptr;
		const UScriptStruct* ActionStruct = nullptr;
		const FSoundContainerConsumer* Consumer = nullptr;
		FSoftObjectPath Path;
	};

	// The MetaSound kind of Action, of the type ActionStruct; unset in the Sound Container kind, and for a type that plays
	// no MetaSound.
	TOptional<FCardMetaSound> FindCardMetaSound(const Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct);

	// The MetaSound kind of the context's action, resolved as FActionEventViewContext::FindAction resolves it.
	TOptional<FCardMetaSound> FindCardMetaSound(const FActionEventViewContext& Context);

	// The parameter a binding on its path drives the MetaSound with. None while it has none.
	FName FindMetaSoundParameter(const FCardMetaSound& MetaSound);

	// Makes MetaSound what Action, of the type ActionStruct, plays, switching it to the MetaSound kind (see
	// FSoundContainerConsumer::SwitchToMetaSound), which drops its container and the bindings inside it, then drops the
	// parameters MetaSound no longer offers. Null clears it. False, writing nothing, for a type that plays no MetaSound or
	// refuses this one (see FSoundContainerConsumer::IsMetaSoundAsset).
	bool ApplyMetaSound(Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, UObject* MetaSound);

	// The sound container a play context's sound kind holds (see FGeneratorSourcePlayContext::Sound): the Sound Container
	// kind's FSoundContainer member. Null for the MetaSound kind.
	FSoundContainer* FindKindSounds(FInstancedStruct& Kind);
	const FSoundContainer* FindKindSounds(const FInstancedStruct& Kind);

	// The MetaSound a play context's sound kind holds, its soft object or interface member: the MetaSound kind's, loaded if
	// bLoad says so. Null for the Sound Container kind, and while none is set or loaded. OutIsSet says whether one is set,
	// loaded or not.
	UObject* FindKindMetaSound(const FInstancedStruct& Kind, bool bLoad, bool& OutIsSet);

	// The one sound a play context's sound kind plays, whose inputs its source parameters offer: the MetaSound kind's
	// MetaSound Source, or Single mode's wave, loaded if bLoad says so. Null for a selector, for a MetaSound Patch, which
	// plays nothing yet, and while none is set or loaded. OutIsSet says whether a MetaSound or Single mode's wave is set,
	// loaded or not.
	USoundWave* FindKindSound(const FInstancedStruct& Kind, bool bLoad, bool& OutIsSet);

	// Action-relative binding path (see BindingUtils::MakePathName) of the knob's value on a Play Source, whose container
	// is "Context.Sound.Container".
	FName GetKnobPropertyPath(const CardModel::FKnobTarget& Target);

	// Action-relative binding path (see BindingUtils::MakePathName) of a Play Source's Single mode sound, the first entry's
	// wave.
	FName GetSoundPropertyPath();

	// The parameter a binding drives the value at PropertyPath with: one on the path itself, else on the nearest
	// UStruct that holds it, such as its entry or the container, whose binding drives every value inside. The search
	// stops at the container, which Execute resolves itself. OutBoundPath is the path the binding is on. None while
	// neither is bound.
	FName FindBoundParameter(const FCardAction& Action, FName PropertyPath, FName* OutBoundPath = nullptr);

	// Whether a binding drives the knob's value, on its path or one that holds it (see FindBoundParameter). Cheap enough to
	// evaluate per frame.
	bool IsKnobBound(const FCardAction& Action, const CardModel::FKnobTarget& Target);

	// Writes Mode to the playback mode of the container of Action, of the type ActionStruct, for an edit to make. False for
	// an action that plays from no container.
	bool WritePlaybackMode(Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, ESoundContainerPlaybackMode Mode);

	// Whether a binding drives the Single mode sound, on its path or one that holds it (see FindBoundParameter). Cheap
	// enough to evaluate per frame.
	bool IsSoundBound(const FCardAction& Action);

	// Whether a binding drives the action's whole container (see SoundContainer::IsContainerBound): the card then shows the
	// binding's default and disables every control, the shared knobs' bindings included, as the binding supplies all of
	// it. Cheap enough to evaluate per frame.
	bool IsContainerBound(const FCardAction& Action);

	// Whether a binding names the entry at EntryIndex: its wave, or one of its values.
	bool IsEntryBound(const FCardAction& Action, int32 EntryIndex);

	// The parameter whose binding supplies what the row's Source drop-down would set: the whole container's, else, in
	// Single mode, its sound's (see FindBoundParameter). The row then names it in place of the drop-down, which could set
	// none of it. None while the drop-down sets them. Cheap enough to evaluate per frame.
	FName FindSoundsParameter(const FCardAction& Action);

	// The parameter whose binding supplies what the context's action plays, as the row names it in place of the Source
	// drop-down: FindSoundsParameter's in the Sound Container kind, and the MetaSound's in the MetaSound kind (see
	// FindMetaSoundParameter). Cheap enough to evaluate per frame.
	FName FindSourceParameter(const FActionEventViewContext& Context);

	// Makes Sound the one sound of Action, of the type ActionStruct, in Single mode, keeping the first entry's playback
	// values, scaled to a new wave's length, then drops parameters its sound no longer offers. Does nothing for an action
	// without a sound container.
	void ApplySound(Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, USoundWave* Sound);

	// Conforms the sounds of Action, of the type ActionStruct, to their rules and drops parameters its sound no longer offers.
	void ConformSounds(Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct);

	// Reads an entry binding path, "<ContainerPath>.SoundData[N]" and what follows it: the entry's index, and the rest,
	// such as ".SoundWave" or ".EntryData.Volume". False for any other path.
	bool ParseEntryBindingPath(FName ContainerPath, FName Path, int32& OutEntryIndex, FString& OutRest);

	// The paths of Action's bindings that a binding on BindingPath replaces: those inside the container, when BindingPath is
	// the whole container's, or those on an entry's values, when it is the entry's wave. Empty for any other path.
	TArray<FName> FindSoundBindingReplacements(const FCardAction& Action, FName BindingPath);

	// Adds NewWaves (see FindNewWaves) to Action's sounds: a selector keeps its rule, another mode becomes Random, an unbound
	// empty entry takes a wave first (see ScaleEntryTimeValues), and the entries conform.
	void AddWaves(Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, TConstArrayView<USoundWave*> NewWaves);

	// Removes the entry at Index of the sounds of Action, of the type ActionStruct. The entry's bindings go with it, and each
	// later entry's move down with it. Does nothing past the entries.
	void RemoveWave(Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, int32 Index);

	// Gives Action's sounds a mode of ModeType, keeping one they have; the entries conform and the parameters no sound offers
	// go. Single mode's empty entry goes on the way into a selector unless a binding names it.
	void SwitchSoundMode(Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, const UScriptStruct& ModeType);
} // namespace UE::Subsonic::Editor::PlayActionCardModel

namespace UE::Subsonic::Editor
{
	// Event view for an action that plays a MetaSound or a sound container, Play Source and Play Sound: a Source drop-down
	// in the row (MetaSound, with a picker of the MetaSounds the action plays, Single, with a picker of exact SoundWaves, or
	// Selector, with its rules), which gives way to the parameter's name while a binding supplies what the action plays
	// (see PlayActionCardModel::FindSourceParameter), and while the action has a card, which the MetaSound kind has not
	// (see UE::SoundContainer::Editor::CardModel::HasCard), the body: the wave's lane beside knobs for its playback
	// values, or a row per selector wave, each opening to its own lane and knobs, beside knobs for the shared values. Each
	// knob and lane box offers a binding button (see SSubsonicPlayActionCard). A drop on either follows
	// UE::SoundContainer::Editor::CardModel::ResolveSoundDrop.
	class FPlayActionEventViewCustomization : public ISubsonicActionEventViewCustomization
	{
	public:
		static TSharedRef<ISubsonicActionEventViewCustomization> MakeInstance();

		// ISubsonicActionEventViewCustomization
		virtual FReply AcceptRowDrop(const FDragDropEvent& DragDropEvent, const FActionEventViewContext& Context) override;
		virtual TSharedRef<SWidget> BuildBody(const FActionEventViewContext& Context) override;
		virtual TSharedRef<SWidget> BuildCollapsedSummary(const FActionEventViewContext& Context) override;
		virtual TSharedRef<SWidget> BuildRowExtension(const FActionEventViewContext& Context) override;
		virtual TOptional<EItemDropZone> CanAcceptRowDrop(const FDragDropEvent& DragDropEvent, const FActionEventViewContext& Context) const override;
		virtual FText GetRowDropRefusal(const FDragDropEvent& DragDropEvent, const FActionEventViewContext& Context) const override;
		virtual bool HasBody(const FActionEventViewContext& Context) const override;
	};
} // namespace UE::Subsonic::Editor
