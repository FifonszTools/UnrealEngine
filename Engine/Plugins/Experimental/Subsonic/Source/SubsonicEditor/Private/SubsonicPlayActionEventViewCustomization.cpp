// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SubsonicPlayActionEventViewCustomization.h"

#include "Algo/AnyOf.h"
#include "AssetRegistry/AssetData.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "DSP/Dsp.h"
#include "Internationalization/Culture.h"
#include "Internationalization/FastDecimalFormat.h"
#include "Internationalization/Internationalization.h"
#include "Internationalization/Text.h"
#include "Layout/Visibility.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/StringBuilder.h"
#include "Sound/SoundWave.h"
#include "SoundContainerCardModel.h"
#include "SSubsonicPlayActionCard.h"
#include "SSubsonicPlayActionSourceButton.h"
#include "StandardActions/SubsonicAction_GeneratorSource.h"
#include "Styling/CoreStyle.h"
#include "Styling/SlateColor.h"
#include "SubsonicBindingUtils.h"
#include "SubsonicGeneratorSourceParameterStore.h"
#include "SubsonicSoundContainer.h"
#include "UObject/Class.h"
#include "UObject/EnumProperty.h"
#include "StructUtils/InstancedStruct.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectIterator.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "SubsonicPlayActionEventViewCustomization"


namespace UE::Subsonic::Editor::PlayActionCardModel
{
	namespace PlayActionCardModelPrivate
	{
		// The container of Action, of the type ActionStruct, at the path its consumer names, and that consumer; null when the
		// type, or any it derives from, registered none.
		const FSoundContainer* FindCardSounds(const Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, const FSoundContainerConsumer*& OutConsumer)
		{
			OutConsumer = SoundContainer::FindConsumer(ActionStruct);
			if (!OutConsumer)
			{
				return nullptr;
			}

			const Core::BindingUtils::FResolvedActionProperty Resolved = Core::BindingUtils::ResolvePropertyByPath(&Action, &ActionStruct, OutConsumer->ContainerPath);
			const FStructProperty* ContainerProperty = CastField<FStructProperty>(Resolved.Property);
			if (!ContainerProperty || ContainerProperty->Struct != FSoundContainer::StaticStruct() || !Resolved.ValueAddress)
			{
				OutConsumer = nullptr;
				return nullptr;
			}

			return static_cast<const FSoundContainer*>(Resolved.ValueAddress);
		}

		// The parameter a binding of Action drives the value at PropertyPath with, as FindBoundParameter finds it, for the
		// container at ContainerPath.
		FName FindActionBoundParameter(const Core::FSubsonicEventActionBase& Action, const FName ContainerPath, const FName PropertyPath, FName* OutBoundPath)
		{
			// The path, then each that holds it up to the container: "A.B[2].C" is held by "A.B[2]", "A.B" and "A". Execute
			// resolves the container itself, so a binding on what holds the container never reaches a play.
			TStringBuilder<256> Path;
			PropertyPath.ToString(Path);
			FStringView Remaining = Path.ToView();
			while (!Remaining.IsEmpty())
			{
				const FName Candidate(Remaining);
				const FName Parameter = Action.GetBoundParameterForProperty(Candidate);
				if (!Parameter.IsNone())
				{
					if (OutBoundPath)
					{
						*OutBoundPath = Candidate;
					}
					return Parameter;
				}

				if (Candidate == ContainerPath)
				{
					break;
				}

				int32 CutIndex = INDEX_NONE;
				for (int32 Index = Remaining.Len() - 1; Index > 0 && CutIndex == INDEX_NONE; --Index)
				{
					if (Remaining[Index] == TEXT('.') || Remaining[Index] == TEXT('['))
					{
						CutIndex = Index;
					}
				}
				Remaining = CutIndex == INDEX_NONE ? FStringView() : Remaining.Left(CutIndex);
			}

			return NAME_None;
		}

		// Whether a binding of Action is on the value at PropertyPath or on one under it, which follows it with a dot.
		bool IsActionBoundWithin(const Core::FSubsonicEventActionBase& Action, const FName PropertyPath)
		{
			const FString Path = PropertyPath.ToString();
			const FString PathPrefix = Path + TEXT(".");
			for (const TPair<FName, Core::FSubsonicEventActionBoundProperties>& Binding : Action.GetBindings())
			{
				for (const FName& BoundPath : Binding.Value.Properties)
				{
					const FString BoundPathString = BoundPath.ToString();
					if (BoundPathString.Equals(Path, ESearchCase::CaseSensitive) || BoundPathString.StartsWith(PathPrefix, ESearchCase::CaseSensitive))
					{
						return true;
					}
				}
			}
			return false;
		}

		// Reads the MetaSound kind's member, Property at Value, a soft object or an interface: OutPath is its MetaSound's path,
		// and OutMetaSound the MetaSound, loaded if bLoad says so and the member is soft, null while none is set or loaded.
		// False, reading nothing, for any other property.
		bool ReadMetaSound(const FProperty& Property, const void* Value, const bool bLoad, FSoftObjectPath& OutPath, UObject*& OutMetaSound)
		{
			if (const FSoftObjectProperty* SoftProperty = CastField<FSoftObjectProperty>(&Property))
			{
				const FSoftObjectPtr& MetaSound = SoftProperty->GetPropertyValue(Value);
				OutPath = MetaSound.ToSoftObjectPath();
				OutMetaSound = bLoad ? MetaSound.LoadSynchronous() : MetaSound.Get();
				return true;
			}

			if (const FInterfaceProperty* InterfaceProperty = CastField<FInterfaceProperty>(&Property))
			{
				OutMetaSound = InterfaceProperty->GetPropertyValue(Value).GetObject();
				OutPath = FSoftObjectPath(OutMetaSound);
				return true;
			}
			return false;
		}

		// The callbacks through which the container view of Action, at ContainerPath, reads Action's bindings. Action is the
		// memory the card action reads, which outlives it.
		CardModel::FContainerBindings MakeActionBindings(const Core::FSubsonicEventActionBase& Action, const FName ContainerPath)
		{
			return CardModel::FContainerBindings
			{
				.FindBoundParameter = [&Action, ContainerPath](const FName PropertyPath, FName* OutBoundPath)
				{
					return FindActionBoundParameter(Action, ContainerPath, PropertyPath, OutBoundPath);
				},
				.IsBoundWithin = [&Action](const FName PropertyPath)
				{
					return IsActionBoundWithin(Action, PropertyPath);
				}
			};
		}
	} // namespace PlayActionCardModelPrivate

	FCardAction::FCardAction(const Core::FSubsonicEventActionBase& InAction, const UScriptStruct& InActionStruct, const FSoundContainer& InSounds, const FSoundContainerConsumer& InConsumer)
		: CardModel::FContainerView(InSounds, InConsumer.Rules, InConsumer.ContainerPath, PlayActionCardModelPrivate::MakeActionBindings(InAction, InConsumer.ContainerPath))
		, Action(&InAction)
		, ActionStruct(&InActionStruct)
		, Consumer(InConsumer)
	{
	}

	TOptional<FCardAction> FindCardAction(const Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct)
	{
		const FSoundContainerConsumer* Consumer = nullptr;
		const FSoundContainer* Sounds = PlayActionCardModelPrivate::FindCardSounds(Action, ActionStruct, Consumer);
		if (!Sounds || !Consumer)
		{
			return { };
		}

		return FCardAction(Action, ActionStruct, *Sounds, *Consumer);
	}

	TOptional<FCardAction> FindCardAction(const FActionEventViewContext& Context)
	{
		const TInstancedStruct<Core::FSubsonicEventActionBase>* Action = Context.FindActionStruct();
		const Core::FSubsonicEventActionBase* ActionBase = Action ? Action->GetPtr() : nullptr;
		const UScriptStruct* ActionStruct = Action ? Action->GetScriptStruct() : nullptr;
		return ActionBase && ActionStruct ? FindCardAction(*ActionBase, *ActionStruct) : TOptional<FCardAction>();
	}

	FSoundContainer* FindMutableCardSounds(Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, const FSoundContainerConsumer*& OutConsumer)
	{
		// The container is the mutable action's own memory.
		return const_cast<FSoundContainer*>(PlayActionCardModelPrivate::FindCardSounds(Action, ActionStruct, OutConsumer));
	}

	FSoundContainer* FindOrSwitchToCardSounds(Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, const FSoundContainerConsumer*& OutConsumer)
	{
		if (FSoundContainer* Sounds = FindMutableCardSounds(Action, ActionStruct, OutConsumer))
		{
			return Sounds;
		}

		const TOptional<FCardMetaSound> MetaSound = FindCardMetaSound(Action, ActionStruct);
		if (!MetaSound || !MetaSound->Consumer->SwitchToSounds)
		{
			return nullptr;
		}

		// The switch drops the MetaSound and its bindings, and with no sound the graph inputs set for it go too.
		OutConsumer = MetaSound->Consumer;
		FSoundContainer& Sounds = OutConsumer->SwitchToSounds(Action);
		if (OutConsumer->RemoveStaleParameters)
		{
			OutConsumer->RemoveStaleParameters(Action);
		}
		return &Sounds;
	}

	TOptional<FCardMetaSound> FindCardMetaSound(const Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct)
	{
		const FSoundContainerConsumer* Consumer = SoundContainer::FindConsumer(ActionStruct);
		if (!Consumer || Consumer->MetaSoundPath.IsNone())
		{
			return { };
		}

		// The path resolves only while the kind holds the MetaSound member.
		const Core::BindingUtils::FResolvedActionProperty Resolved = Core::BindingUtils::ResolvePropertyByPath(&Action, &ActionStruct, Consumer->MetaSoundPath);
		FCardMetaSound MetaSound { .Action = &Action, .ActionStruct = &ActionStruct, .Consumer = Consumer };
		UObject* LoadedMetaSound = nullptr;
		if (!Resolved.Property || !Resolved.ValueAddress
			|| !PlayActionCardModelPrivate::ReadMetaSound(*Resolved.Property, Resolved.ValueAddress, false /* bLoad */, MetaSound.Path, LoadedMetaSound))
		{
			return { };
		}
		return MetaSound;
	}

	TOptional<FCardMetaSound> FindCardMetaSound(const FActionEventViewContext& Context)
	{
		const TInstancedStruct<Core::FSubsonicEventActionBase>* Action = Context.FindActionStruct();
		const Core::FSubsonicEventActionBase* ActionBase = Action ? Action->GetPtr() : nullptr;
		const UScriptStruct* ActionStruct = Action ? Action->GetScriptStruct() : nullptr;
		return ActionBase && ActionStruct ? FindCardMetaSound(*ActionBase, *ActionStruct) : TOptional<FCardMetaSound>();
	}

	FName FindMetaSoundParameter(const FCardMetaSound& MetaSound)
	{
		return MetaSound.Action ? MetaSound.Action->GetBoundParameterForProperty(MetaSound.Consumer->MetaSoundPath) : NAME_None;
	}

	bool ApplyMetaSound(Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, UObject* MetaSound)
	{
		const FSoundContainerConsumer* Consumer = SoundContainer::FindConsumer(ActionStruct);
		if (!Consumer || !Consumer->SwitchToMetaSound || (MetaSound && Consumer->IsMetaSoundAsset && !Consumer->IsMetaSoundAsset(FAssetData(MetaSound))))
		{
			return false;
		}

		if (!Consumer->SwitchToMetaSound(Action, MetaSound))
		{
			return false;
		}

		// A MetaSound Source reports its graph's inputs only once initialized, and pruning against a partial set would drop
		// parameters it still offers.
		if (USoundWave* Sound = Cast<USoundWave>(MetaSound))
		{
			Sound->InitResources();
		}
		if (Consumer->RemoveStaleParameters)
		{
			Consumer->RemoveStaleParameters(Action);
		}
		return true;
	}

	FSoundContainer* FindKindSounds(FInstancedStruct& Kind)
	{
		// The container is the kind's own mutable memory.
		return const_cast<FSoundContainer*>(FindKindSounds(static_cast<const FInstancedStruct&>(Kind)));
	}

	const FSoundContainer* FindKindSounds(const FInstancedStruct& Kind)
	{
		const UScriptStruct* KindStruct = Kind.GetScriptStruct();
		if (!KindStruct)
		{
			return nullptr;
		}

		for (TFieldIterator<FStructProperty> It(KindStruct); It; ++It)
		{
			if (It->Struct == FSoundContainer::StaticStruct())
			{
				return It->ContainerPtrToValuePtr<FSoundContainer>(Kind.GetMemory());
			}
		}
		return nullptr;
	}

	UObject* FindKindMetaSound(const FInstancedStruct& Kind, const bool bLoad, bool& OutIsSet)
	{
		OutIsSet = false;
		const UScriptStruct* KindStruct = Kind.GetScriptStruct();
		if (!KindStruct)
		{
			return nullptr;
		}

		for (TFieldIterator<FProperty> It(KindStruct); It; ++It)
		{
			FSoftObjectPath Path;
			UObject* MetaSound = nullptr;
			if (PlayActionCardModelPrivate::ReadMetaSound(**It, It->ContainerPtrToValuePtr<void>(Kind.GetMemory()), bLoad, Path, MetaSound))
			{
				OutIsSet = !Path.IsNull();
				return MetaSound;
			}
		}
		return nullptr;
	}

	USoundWave* FindKindSound(const FInstancedStruct& Kind, const bool bLoad, bool& OutIsSet)
	{
		if (const FSoundContainer* Sounds = FindKindSounds(Kind))
		{
			const TArray<FSoundContainerEntry>& Entries = Sounds->SoundData;
			OutIsSet = Sounds->IsMode<FSoundContainerMode_Single>() && !Entries.IsEmpty() && !Entries[0].SoundWave.IsNull();
			if (!OutIsSet)
			{
				return nullptr;
			}

			if (bLoad)
			{
				return UE::SoundContainer::LoadEntryWave(Entries[0]);
			}
			USoundWave* Wave = Entries[0].SoundWave.Get();
			return Wave && UE::SoundContainer::CanHoldWave(*Wave) ? Wave : nullptr;
		}

		// A MetaSound Patch plays nothing yet, so it offers no sound.
		return Cast<USoundWave>(FindKindMetaSound(Kind, bLoad, OutIsSet));
	}

	FName GetKnobPropertyPath(const CardModel::FKnobTarget& Target)
	{
		static const FName ContainerPath = FSubsonicEventAction_GeneratorSourcePlay::MakeSoundsPropertyPath();
		return CardModel::GetKnobPropertyPath(ContainerPath, Target);
	}

	FName GetSoundPropertyPath()
	{
		static const FName Path = FSubsonicEventAction_GeneratorSourcePlay::MakeSoundPropertyPath(0);
		return Path;
	}

	FName FindBoundParameter(const FCardAction& Action, FName PropertyPath, FName* OutBoundPath)
	{
		return Action.Action ? PlayActionCardModelPrivate::FindActionBoundParameter(*Action.Action, Action.Consumer.ContainerPath, PropertyPath, OutBoundPath) : NAME_None;
	}

	bool IsKnobBound(const FCardAction& Action, const CardModel::FKnobTarget& Target)
	{
		return !FindBoundParameter(Action, CardModel::GetKnobPropertyPath(Action.Consumer.ContainerPath, Target)).IsNone();
	}

	bool WritePlaybackMode(Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, const ESoundContainerPlaybackMode Mode)
	{
		const FSoundContainerConsumer* Consumer = nullptr;
		FSoundContainer* Sounds = FindMutableCardSounds(Action, ActionStruct, Consumer);
		if (!Sounds)
		{
			return false;
		}

		Sounds->PlaybackMode = Mode;
		return true;
	}

	bool IsSoundBound(const FCardAction& Action)
	{
		return !FindBoundParameter(Action, CardModel::GetSoundPropertyPath(Action)).IsNone();
	}

	bool IsContainerBound(const FCardAction& Action)
	{
		return Action.Action && SoundContainer::IsContainerBound(*Action.Action, Action.Consumer.ContainerPath);
	}

	bool IsEntryBound(const FCardAction& Action, int32 EntryIndex)
	{
		// The entry's own path, "<Container>.SoundData[N]", or one under it, such as its wave's or a value's.
		return Action.Action && PlayActionCardModelPrivate::IsActionBoundWithin(*Action.Action, SoundContainer::MakeEntryPropertyPath(Action.Consumer.ContainerPath, EntryIndex));
	}

	FName FindSoundsParameter(const FCardAction& Action)
	{
		if (!Action.Action)
		{
			return NAME_None;
		}

		// If the whole container is bound, then its parameter is named over any leftover binding on a wave, since a play
		// resolves the container's.
		const FName ContainerParameter = Action.Action->GetBoundParameterForProperty(Action.Consumer.ContainerPath);
		if (!ContainerParameter.IsNone() || !Action.Sounds.IsMode<FSoundContainerMode_Single>())
		{
			return ContainerParameter;
		}

		return FindBoundParameter(Action, CardModel::GetSoundPropertyPath(Action));
	}

	FName FindSourceParameter(const FActionEventViewContext& Context)
	{
		if (const TOptional<FCardAction> Action = FindCardAction(Context))
		{
			return FindSoundsParameter(*Action);
		}

		const TOptional<FCardMetaSound> MetaSound = FindCardMetaSound(Context);
		return MetaSound ? FindMetaSoundParameter(*MetaSound) : NAME_None;
	}

	void ApplySound(Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, USoundWave* Sound)
	{
		const FSoundContainerConsumer* Consumer = nullptr;
		FSoundContainer* Sounds = FindMutableCardSounds(Action, ActionStruct, Consumer);
		if (!Sounds || !Consumer || !Consumer->Rules)
		{
			return;
		}

		CardModel::ApplySound(FCardAction(Action, ActionStruct, *Sounds, *Consumer), *Sounds, Sound);
		if (Consumer->RemoveStaleParameters)
		{
			Consumer->RemoveStaleParameters(Action);
		}
	}


	void ConformSounds(Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct)
	{
		const FSoundContainerConsumer* Consumer = nullptr;
		FSoundContainer* Sounds = FindMutableCardSounds(Action, ActionStruct, Consumer);
		if (!Sounds || !Consumer || !Consumer->Rules)
		{
			return;
		}
		Sounds->Conform(*Consumer->Rules);

		// A sound that is set but fails to load, or that a binding supplies, reports no parameters here, and pruning against
		// it would drop every authored one.
		const FCardAction CardAction(Action, ActionStruct, *Sounds, *Consumer);
		const USoundWave* Sound = CardModel::LoadSound(CardAction);
		const bool bIsSingleMode = Sounds->IsMode<FSoundContainerMode_Single>();
		const bool bFailedToLoad = !Sound && bIsSingleMode && !Sounds->SoundData.IsEmpty() && !Sounds->SoundData[0].SoundWave.IsNull();
		if (!bFailedToLoad && !IsSoundBound(CardAction) && Consumer->RemoveStaleParameters)
		{
			Consumer->RemoveStaleParameters(Action);
		}
	}

	bool ParseEntryBindingPath(FName ContainerPath, FName Path, int32& OutEntryIndex, FString& OutRest)
	{
		const FString Prefix = FString::Printf(TEXT("%s.%s["), *ContainerPath.ToString(), *GET_MEMBER_NAME_CHECKED(FSoundContainer, SoundData).ToString());

		const FString PathString = Path.ToString();
		if (!PathString.StartsWith(Prefix, ESearchCase::CaseSensitive))
		{
			return false;
		}

		const int32 CloseIndex = PathString.Find(TEXT("]"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Prefix.Len());
		const FString Digits = CloseIndex == INDEX_NONE ? FString() : PathString.Mid(Prefix.Len(), CloseIndex - Prefix.Len());
		if (Digits.IsEmpty() || !Digits.IsNumeric())
		{
			return false;
		}

		OutEntryIndex = FCString::Atoi(*Digits);
		OutRest = PathString.RightChop(CloseIndex + 1);
		return true;
	}

	TArray<FName> FindSoundBindingReplacements(const FCardAction& Action, FName BindingPath)
	{
		if (!Action.Action)
		{
			return {};
		}

		const FName ContainerPath = Action.Consumer.ContainerPath;
		if (BindingPath == ContainerPath)
		{
			return SoundContainer::FindBindingsInContainer(*Action.Action, ContainerPath);
		}

		int32 EntryIndex = INDEX_NONE;
		FString Rest;
		const bool bIsEntryWave = ParseEntryBindingPath(ContainerPath, BindingPath, EntryIndex, Rest)
			&& BindingPath == SoundContainer::MakeWavePropertyPath(ContainerPath, EntryIndex);
		return bIsEntryWave ? SoundContainer::FindEntryValueBindings(*Action.Action, ContainerPath, EntryIndex) : TArray<FName>();
	}

	void AddWaves(Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, TConstArrayView<USoundWave*> NewWaves)
	{
		const FSoundContainerConsumer* Consumer = nullptr;
		FSoundContainer* Sounds = FindMutableCardSounds(Action, ActionStruct, Consumer);
		if (!Sounds || !Consumer || !Consumer->Rules)
		{
			return;
		}

		const UScriptStruct* SelectorType = Sounds->IsMode<FSoundContainerMode_Selector>()
			? Sounds->Mode.GetScriptStruct()
			: FSoundContainerMode_Random::StaticStruct();
		SwitchSoundMode(Action, ActionStruct, *SelectorType);

		// An empty entry, which no play picks, takes a new wave before any is appended, keeping its values and any binding
		// on them. One whose wave a binding supplies keeps it.
		const FCardAction CardAction(Action, ActionStruct, *Sounds, *Consumer);
		TArray<FSoundContainerEntry>& Entries = Sounds->SoundData;
		const auto IsOpenEntry = [&CardAction, &Entries, Consumer](int32 Index)
		{
			const FName WavePath = SoundContainer::MakeWavePropertyPath(Consumer->ContainerPath, Index);
			const FName BoundParameter = FindBoundParameter(CardAction, WavePath);
			return Entries[Index].SoundWave.IsNull() && BoundParameter.IsNone();
		};
		int32 NextOpen = 0;
		for (USoundWave* Wave : NewWaves)
		{
			while (NextOpen < Entries.Num() && !IsOpenEntry(NextOpen))
			{
				++NextOpen;
			}

			// An empty entry's values stay where they were on its knobs, which spanned the default limit with no wave.
			if (NextOpen < Entries.Num())
			{
				CardModel::WriteEntryWave(CardAction, *Sounds, NextOpen, Wave);
				++NextOpen;
			}
			else
			{
				Entries.AddDefaulted_GetRef().SoundWave = Wave;
			}
		}

		// Each new entry takes the playback values the action reads.
		Sounds->Conform(*Consumer->Rules);
	}

	void RemoveWave(Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, int32 Index)
	{
		const FSoundContainerConsumer* Consumer = nullptr;
		FSoundContainer* Sounds = FindMutableCardSounds(Action, ActionStruct, Consumer);
		if (!Sounds || !Consumer || !Sounds->SoundData.IsValidIndex(Index))
		{
			return;
		}

		// A binding names its entry by index, so the removed entry's bindings go with it and each later entry's move down
		// with it, in index order, so a move never lands on a binding still to move.
		struct FEntryBinding
		{
			FName Parameter;
			FName Path;
			int32 EntryIndex = INDEX_NONE;
			FString Rest;
		};

		TArray<FEntryBinding> EntryBindings;
		for (const TPair<FName, Core::FSubsonicEventActionBoundProperties>& Binding : Action.GetBindings())
		{
			for (const FName& Path : Binding.Value.Properties)
			{
				FEntryBinding EntryBinding{ .Parameter = Binding.Key, .Path = Path };
				if (ParseEntryBindingPath(Consumer->ContainerPath, Path, EntryBinding.EntryIndex, EntryBinding.Rest) && EntryBinding.EntryIndex >= Index)
				{
					EntryBindings.Add(MoveTemp(EntryBinding));
				}
			}
		}

		EntryBindings.Sort([](const FEntryBinding& A, const FEntryBinding& B)
		{
			return A.EntryIndex < B.EntryIndex;
		});

		for (const FEntryBinding& EntryBinding : EntryBindings)
		{
			Action.RemovePropertyBinding(EntryBinding.Path);
			if (EntryBinding.EntryIndex > Index)
			{
				const FString MovedPath = SoundContainer::MakeEntryPropertyPath(Consumer->ContainerPath, EntryBinding.EntryIndex - 1).ToString() + EntryBinding.Rest;
				Action.AddPropertyBinding(EntryBinding.Parameter, FName(*MovedPath));
			}
		}

		Sounds->SoundData.RemoveAt(Index);
	}

	void SwitchSoundMode(Core::FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, const UScriptStruct& ModeType)
	{
		const FSoundContainerConsumer* Consumer = nullptr;
		FSoundContainer* Sounds = FindMutableCardSounds(Action, ActionStruct, Consumer);
		if (!Sounds || !Consumer)
		{
			return;
		}

		const FCardAction CardAction(Action, ActionStruct, *Sounds, *Consumer);
		CardModel::SwitchMode(CardAction, *Sounds, ModeType);

		// So the parameters a selector's sounds don't offer go, and any assets they hold with them.
		if (Consumer->RemoveStaleParameters)
		{
			Consumer->RemoveStaleParameters(Action);
		}
	}

} // namespace UE::Subsonic::Editor::PlayActionCardModel

namespace UE::Subsonic::Editor
{
	namespace PlayActionEventViewCustomizationPrivate
	{
		// The parameter supplying what the drop-down would set (see PlayActionCardModel::FindSourceParameter).
		FName GetSoundsParameter(const FActionEventViewContext& Context)
		{
			return PlayActionCardModel::FindSourceParameter(Context);
		}

		// Visible while the drop-down sets the sounds, for "with" and the drop-down itself.
		EVisibility GetSourceButtonVisibility(const FActionEventViewContext& Context)
		{
			return GetSoundsParameter(Context).IsNone() ? EVisibility::Visible : EVisibility::Collapsed;
		}
	} // namespace PlayActionEventViewCustomizationPrivate

	TSharedRef<ISubsonicActionEventViewCustomization> FPlayActionEventViewCustomization::MakeInstance()
	{
		return MakeShared<FPlayActionEventViewCustomization>();
	}

	FReply FPlayActionEventViewCustomization::AcceptRowDrop(const FDragDropEvent& DragDropEvent, const FActionEventViewContext& Context)
	{
		return SSubsonicPlayActionCard::DropSounds(DragDropEvent, Context) ? FReply::Handled() : FReply::Unhandled();
	}

	TSharedRef<SWidget> FPlayActionEventViewCustomization::BuildBody(const FActionEventViewContext& Context)
	{
		return SNew(SSubsonicPlayActionCard)
			.Context(Context);
	}

	TSharedRef<SWidget> FPlayActionEventViewCustomization::BuildCollapsedSummary(const FActionEventViewContext& Context)
	{
		return SNew(SSubsonicPlayActionCardSummary)
			.Context(Context);
	}

	TSharedRef<SWidget> FPlayActionEventViewCustomization::BuildRowExtension(const FActionEventViewContext& Context)
	{
		using namespace PlayActionEventViewCustomizationPrivate;

		// Continues the header's sentence, "Play Source <name>", in the style of its words. If a binding supplies what the
		// drop-down would set, then the parameter's name stands in for "with" and the drop-down, since the drop-down could
		// set none of it.
		return SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.0f, 0.0f, 5.0f, 0.0f)
			[
				SNew(STextBlock)
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				.Visibility_Lambda([Context]()
				{
					return GetSourceButtonVisibility(Context);
				})
				.Text(LOCTEXT("SoundLeadIn", "with"))
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(SSubsonicPlayActionSourceButton)
				.Context(Context)
				.Visibility_Lambda([Context]()
				{
					return GetSourceButtonVisibility(Context);
				})
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Font(FCoreStyle::GetDefaultFontStyle("Italic", 8))
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				.Visibility_Lambda([Context]()
				{
					return GetSoundsParameter(Context).IsNone() ? EVisibility::Collapsed : EVisibility::Visible;
				})
				.Text_Lambda([Context]()
				{
					return FText::Format(LOCTEXT("SoundDrivenByParameter", "driven by '{0}'"), FText::FromName(GetSoundsParameter(Context)));
				})
			];
	}

	TOptional<EItemDropZone> FPlayActionEventViewCustomization::CanAcceptRowDrop(const FDragDropEvent& DragDropEvent, const FActionEventViewContext& Context) const
	{
		if (!SSubsonicPlayActionCard::CanAcceptSoundDrop(DragDropEvent, Context))
		{
			return { };
		}

		return EItemDropZone::OntoItem;
	}

	FText FPlayActionEventViewCustomization::GetRowDropRefusal(const FDragDropEvent& DragDropEvent, const FActionEventViewContext& Context) const
	{
		// The row is the whole card in the MetaSound kind, which has no body, so it says why as the body would.
		return SSubsonicPlayActionCard::FindSoundDropRefusal(DragDropEvent, Context);
	}

	bool FPlayActionEventViewCustomization::HasBody(const FActionEventViewContext& Context) const
	{
		const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
		return Action.IsSet();
	}
} // namespace UE::Subsonic::Editor

#undef LOCTEXT_NAMESPACE
