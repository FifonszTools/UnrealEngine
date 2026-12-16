// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SSubsonicPlayActionSourceButton.h"

#include "Algo/Count.h"
#include "AssetRegistry/AssetData.h"
#include "ContentBrowserDelegates.h"
#include "IContentBrowserSingleton.h"
#include "Metasound.h"
#include "MetasoundSource.h"
#include "Misc/Attribute.h"
#include "Misc/Optional.h"
#include "Sound/SoundWave.h"
#include "SSoundContainerWidgets.h"
#include "SSubsonicPlayActionCard.h"
#include "SSubsonicSourceDropdown.h"
#include "Styling/AppStyle.h"
#include "Styling/ISlateStyle.h"
#include "Styling/SlateIconFinder.h"
#include "Styling/SlateStyleRegistry.h"
#include "SubsonicPlayActionEventViewCustomization.h"
#include "SubsonicSoundContainer.h"
#include "UObject/Class.h"
#include "UObject/SoftObjectPath.h"
#include "Widgets/SBoxPanel.h"

#define LOCTEXT_NAMESPACE "SubsonicPlayActionSourceButton"


namespace UE::Subsonic::Editor
{
	namespace PlayActionSourceButtonPrivate
	{
		const FSlateBrush* GetBrush(FName Name)
		{
			const ISlateStyle* Style = FSlateStyleRegistry::FindSlateStyle("SubsonicStyle");
			ensureMsgf(Style, TEXT("Missing slate style 'SubsonicStyle'"));
			return Style ? Style->GetBrush(Name) : FAppStyle::GetNoBrush();
		}

		// The waves a selector can pick: empty entries, and those naming a wave the container doesn't hold, are left out. Reads
		// only loaded waves, as it runs every frame and must never load one; the card and its summary, built with the row,
		// load them.
		int32 CountPickableWaves(const PlayActionCardModel::FCardAction& Action)
		{
			return Algo::CountIf(Action.Sounds.SoundData, [](const FSoundContainerEntry& Entry)
			{
				const USoundWave* Wave = Entry.SoundWave.Get();
				return Wave && UE::SoundContainer::CanHoldWave(*Wave);
			});
		}

		// The name of the asset at Path, read from the path, so a text read every frame never loads it. Unset for a null path.
		TOptional<FText> GetAssetName(const FSoftObjectPath& Path)
		{
			if (Path.IsNull())
			{
				return { };
			}

			// The loaded object's name, which a redirect from a renamed asset leads to where the stored path does not.
			if (const UObject* Loaded = Path.ResolveObject())
			{
				return FText::FromString(Loaded->GetName());
			}

			// Else the name the path holds: the asset's, or a subobject's, the last of its sub-path.
			const FString SubPath = Path.GetSubPathString();
			if (SubPath.IsEmpty())
			{
				return FText::FromString(Path.GetAssetName());
			}

			int32 SeparatorIndex = INDEX_NONE;
			SubPath.FindLastChar(TEXT('.'), SeparatorIndex);
			return FText::FromString(SubPath.Mid(SeparatorIndex + 1));
		}

		// Single mode's wave. Unset while there is none, and in Selector mode.
		TOptional<FText> GetSoundName(const PlayActionCardModel::FCardAction& Action)
		{
			const TArray<FSoundContainerEntry>& Entries = Action.Sounds.SoundData;
			return Action.Sounds.IsMode<FSoundContainerMode_Single>() && !Entries.IsEmpty()
				? GetAssetName(Entries[0].SoundWave.ToSoftObjectPath())
				: TOptional<FText>();
		}

		// The note every page shows while a binding drives the whole container, which supplies the mode and every entry.
		FText MakeSoundsBoundNote()
		{
			return LOCTEXT("SoundsBoundNote", "A parameter binding drives the sounds; unbind them with the bind button that ends the action's header to change them here.");
		}

		// The note every page shows while a binding drives the MetaSound of an action in the MetaSound kind.
		FText MakeMetaSoundBoundNote()
		{
			return LOCTEXT("MetaSoundBoundNote", "A parameter binding drives the MetaSound; unbind it with the bind button that ends the action's header to change what this action plays here.");
		}
	} // namespace PlayActionSourceButtonPrivate

	void SSubsonicPlayActionSourceButton::Construct(const FArguments& InArgs)
	{
		Context = InArgs._Context;

		ChildSlot
		[
			SAssignNew(Dropdown, SSubsonicSourceDropdown)
			.Icon(this, &SSubsonicPlayActionSourceButton::GetButtonIcon)
			.Text(this, &SSubsonicPlayActionSourceButton::GetButtonText)
			.IsTextDim(this, &SSubsonicPlayActionSourceButton::IsButtonTextDim)
			.ButtonToolTipText(this, &SSubsonicPlayActionSourceButton::GetButtonToolTipText)
			.IsReadOnly(Context.bIsReadOnly)
			.OnGetRootPage(this, &SSubsonicPlayActionSourceButton::MakeSourcePage)
		];
	}

	const FSlateBrush* SSubsonicPlayActionSourceButton::GetButtonIcon() const
	{
		if (IsMetaSoundChosen())
		{
			return FSlateIconFinder::FindIconBrushForClass(UMetaSoundSource::StaticClass());
		}
		return PlayActionSourceButtonPrivate::GetBrush(IsSoundModeChosen(FSoundContainerMode_Selector::StaticStruct()) ? "SubsonicEditor.Shuffle" : "SubsonicEditor.Speaker");
	}

	FText SSubsonicPlayActionSourceButton::GetButtonText() const
	{
		using namespace PlayActionSourceButtonPrivate;

		if (const TOptional<PlayActionCardModel::FCardMetaSound> MetaSound = PlayActionCardModel::FindCardMetaSound(Context))
		{
			return GetAssetName(MetaSound->Path).Get(LOCTEXT("NoMetaSoundButtonText", "None"));
		}

		const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
		if (!Action)
		{
			return FText::GetEmpty();
		}

		if (Action->Sounds.IsMode<FSoundContainerMode_Selector>())
		{
			FFormatNamedArguments Arguments;
			Arguments.Add(TEXT("Selection"), Action->Sounds.Mode.GetScriptStruct()->GetDisplayNameText());
			Arguments.Add(TEXT("NumWaves"), CountPickableWaves(*Action));
			return FText::Format(LOCTEXT("SelectorButtonText", "{Selection} ({NumWaves} {NumWaves}|plural(one=wave,other=waves))"), Arguments);
		}

		return GetSoundName(*Action).Get(LOCTEXT("NoSoundButtonText", "None"));
	}

	FText SSubsonicPlayActionSourceButton::GetButtonToolTipText() const
	{
		if (Context.bIsReadOnly)
		{
			return LOCTEXT("ReadOnlyTooltip", "Inherited: edit the sound on the ancestor that authors this action.");
		}

		return LOCTEXT("SourceButtonTooltip", "What this action plays. MetaSound plays a MetaSound, whose parameters are set in the Inspector; Single plays one SoundWave; Selector picks one of several SoundWaves each time the action plays. Sounds dropped on the row or the card set or add to it.");
	}

	FText SSubsonicPlayActionSourceButton::GetMetaSoundSubtitle() const
	{
		const TOptional<PlayActionCardModel::FCardMetaSound> MetaSound = PlayActionCardModel::FindCardMetaSound(Context);
		const TOptional<FText> MetaSoundName = MetaSound ? PlayActionSourceButtonPrivate::GetAssetName(MetaSound->Path) : TOptional<FText>();
		return MetaSoundName.Get(LOCTEXT("MetaSoundSubtitle", "One MetaSound"));
	}

	FText SSubsonicPlayActionSourceButton::GetSelectorSubtitle() const
	{
		const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
		if (!Action || !Action->Sounds.IsMode<FSoundContainerMode_Selector>())
		{
			return LOCTEXT("SelectorSubtitle", "One of several SoundWaves each play");
		}

		FFormatNamedArguments Arguments;
		Arguments.Add(TEXT("Selection"), Action->Sounds.Mode.GetScriptStruct()->GetDisplayNameText());
		Arguments.Add(TEXT("NumWaves"), PlayActionSourceButtonPrivate::CountPickableWaves(*Action));
		return FText::Format(LOCTEXT("SelectorStateSubtitle", "{Selection}, {NumWaves} {NumWaves}|plural(one=wave,other=waves)"), Arguments);
	}

	FText SSubsonicPlayActionSourceButton::GetSingleSubtitle() const
	{
		const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
		const TOptional<FText> SoundName = Action ? PlayActionSourceButtonPrivate::GetSoundName(*Action) : TOptional<FText>();
		return SoundName.Get(LOCTEXT("SingleSubtitle", "One SoundWave"));
	}

	bool SSubsonicPlayActionSourceButton::IsButtonTextDim() const
	{
		using namespace PlayActionSourceButtonPrivate;

		if (const TOptional<PlayActionCardModel::FCardMetaSound> MetaSound = PlayActionCardModel::FindCardMetaSound(Context))
		{
			return MetaSound->Path.IsNull();
		}

		const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
		return !Action || (Action->Sounds.IsMode<FSoundContainerMode_Single>() && !GetSoundName(*Action).IsSet());
	}

	bool SSubsonicPlayActionSourceButton::IsMetaSoundChosen() const
	{
		return PlayActionCardModel::FindCardMetaSound(Context).IsSet();
	}

	bool SSubsonicPlayActionSourceButton::IsSoundModeChosen(const UScriptStruct* ModeType) const
	{
		const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
		const UScriptStruct* CurrentType = Action ? Action->Sounds.Mode.GetScriptStruct() : nullptr;
		return CurrentType && CurrentType->IsChildOf(ModeType);
	}

	bool SSubsonicPlayActionSourceButton::ShouldFilterMetaSoundAsset(const FAssetData& Asset) const
	{
		const TInstancedStruct<Core::FSubsonicEventActionBase>* Action = Context.FindActionStruct();
		const UScriptStruct* ActionStruct = Action ? Action->GetScriptStruct() : nullptr;
		const FSoundContainerConsumer* Consumer = ActionStruct ? SoundContainer::FindConsumer(*ActionStruct) : nullptr;
		return !Consumer || !Consumer->IsMetaSoundAsset || !Consumer->IsMetaSoundAsset(Asset);
	}

	TSharedRef<SWidget> SSubsonicPlayActionSourceButton::MakeMetaSoundPage()
	{
		using namespace PlayActionSourceButtonPrivate;

		// A switch from a container would drop what a binding on it supplies.
		const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
		if (Action && PlayActionCardModel::IsContainerBound(*Action))
		{
			return SSubsonicSourceDropdown::MakeNote(MakeSoundsBoundNote());
		}
		if (Action && Action->Sounds.IsMode<FSoundContainerMode_Single>() && PlayActionCardModel::IsSoundBound(*Action))
		{
			return SSubsonicSourceDropdown::MakeNote(LOCTEXT("MetaSoundOverBoundSoundNote", "A parameter binding drives the Sound; unbind it in the Inspector to play a MetaSound."));
		}

		const TOptional<PlayActionCardModel::FCardMetaSound> MetaSound = Action ? TOptional<PlayActionCardModel::FCardMetaSound>() : PlayActionCardModel::FindCardMetaSound(Context);
		if (MetaSound && !PlayActionCardModel::FindMetaSoundParameter(*MetaSound).IsNone())
		{
			return SSubsonicSourceDropdown::MakeNote(MakeMetaSoundBoundNote());
		}

		// Every MetaSound document class, which the action narrows to the MetaSounds it plays.
		FAssetPickerConfig PickerConfig;
		PickerConfig.Filter.ClassPaths.Add(UMetaSoundSource::StaticClass()->GetClassPathName());
		PickerConfig.Filter.ClassPaths.Add(UMetaSoundPatch::StaticClass()->GetClassPathName());
		PickerConfig.Filter.bRecursiveClasses = true;
		PickerConfig.OnShouldFilterAsset = FOnShouldFilterAsset::CreateSP(this, &SSubsonicPlayActionSourceButton::ShouldFilterMetaSoundAsset);
		PickerConfig.OnAssetSelected = FOnAssetSelected::CreateSP(this, &SSubsonicPlayActionSourceButton::OnMetaSoundPicked);
		PickerConfig.InitialAssetViewType = EAssetViewType::List;
		PickerConfig.SelectionMode = ESelectionMode::Single;
		PickerConfig.bAddFilterUI = false;
		PickerConfig.bAllowDragging = false;
		PickerConfig.bAllowNullSelection = false;
		PickerConfig.bFocusSearchBoxWhenOpened = true;
		PickerConfig.bShowBottomToolbar = false;
		if (UObject* Current = MetaSound ? MetaSound->Path.ResolveObject() : nullptr)
		{
			PickerConfig.InitialAssetSelection = FAssetData(Current);
		}

		return SSubsonicSourceDropdown::MakeAssetPicker(PickerConfig);
	}

	TSharedRef<SWidget> SSubsonicPlayActionSourceButton::MakeSelectorPage()
	{
		using namespace PlayActionSourceButtonPrivate;

		// A selector made from a bound Sound keeps the binding on its first entry, where the card no longer shows it. A
		// selector's own rule changes leave its bindings alone.
		const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
		if (Action && PlayActionCardModel::IsContainerBound(*Action))
		{
			return SSubsonicSourceDropdown::MakeNote(MakeSoundsBoundNote());
		}
		if (Action && Action->Sounds.IsMode<FSoundContainerMode_Single>() && PlayActionCardModel::IsSoundBound(*Action))
		{
			return SSubsonicSourceDropdown::MakeNote(LOCTEXT("SelectorBoundNote", "A parameter binding drives the Sound; unbind it in the Inspector to make this action a selector."));
		}

		const TOptional<PlayActionCardModel::FCardMetaSound> MetaSound = Action ? TOptional<PlayActionCardModel::FCardMetaSound>() : PlayActionCardModel::FindCardMetaSound(Context);
		if (MetaSound && !PlayActionCardModel::FindMetaSoundParameter(*MetaSound).IsNone())
		{
			return SSubsonicSourceDropdown::MakeNote(MakeMetaSoundBoundNote());
		}

		TSharedRef<SVerticalBox> Page = SNew(SVerticalBox);
		for (const UScriptStruct* RuleType : CardModel::GetSelectorRuleTypes())
		{
			Page->AddSlot()
			.AutoHeight()
			[
				SSubsonicSourceDropdown::MakeEntry(
					RuleType->GetDisplayNameText(),
					RuleType->GetToolTipText(),
					false,
					TAttribute<bool>::CreateSP(this, &SSubsonicPlayActionSourceButton::IsSoundModeChosen, RuleType),
					FSimpleDelegate::CreateSP(this, &SSubsonicPlayActionSourceButton::OnSelectionChosen, RuleType))
			];
		}

		return Page;
	}

	TSharedRef<SWidget> SSubsonicPlayActionSourceButton::MakeSinglePage()
	{
		using namespace PlayActionSourceButtonPrivate;

		const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
		if (Action && PlayActionCardModel::IsContainerBound(*Action))
		{
			return SSubsonicSourceDropdown::MakeNote(MakeSoundsBoundNote());
		}
		if (Action && PlayActionCardModel::IsSoundBound(*Action))
		{
			return SSubsonicSourceDropdown::MakeNote(LOCTEXT("SoundBoundNote", "A parameter binding drives the Sound; unbind it in the Inspector to pick one here."));
		}

		const TOptional<PlayActionCardModel::FCardMetaSound> MetaSound = Action ? TOptional<PlayActionCardModel::FCardMetaSound>() : PlayActionCardModel::FindCardMetaSound(Context);
		if (MetaSound && !PlayActionCardModel::FindMetaSoundParameter(*MetaSound).IsNone())
		{
			return SSubsonicSourceDropdown::MakeNote(MakeMetaSoundBoundNote());
		}

		FAssetPickerConfig PickerConfig;
		PickerConfig.Filter.ClassPaths.Add(USoundWave::StaticClass()->GetClassPathName());
		PickerConfig.Filter.bRecursiveClasses = true;
		PickerConfig.OnShouldFilterAsset = FOnShouldFilterAsset::CreateStatic(&UE::SoundContainer::Editor::SoundContainerWidgets::ShouldFilterWaveAsset);
		PickerConfig.OnAssetSelected = FOnAssetSelected::CreateSP(this, &SSubsonicPlayActionSourceButton::OnWavePicked);
		PickerConfig.InitialAssetViewType = EAssetViewType::List;
		PickerConfig.SelectionMode = ESelectionMode::Single;
		PickerConfig.bAddFilterUI = false;
		PickerConfig.bAllowDragging = false;
		PickerConfig.bAllowNullSelection = false;
		PickerConfig.bFocusSearchBoxWhenOpened = true;
		PickerConfig.bShowBottomToolbar = false;
		if (USoundWave* Sound = Action ? CardModel::LoadSound(*Action) : nullptr)
		{
			PickerConfig.InitialAssetSelection = FAssetData(Sound);
		}

		return SSubsonicSourceDropdown::MakeAssetPicker(PickerConfig);
	}

	TSharedRef<SWidget> SSubsonicPlayActionSourceButton::MakeSourcePage()
	{
		return SNew(SVerticalBox)
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SSubsonicSourceDropdown::MakeHeader(LOCTEXT("SourceMenuHeader", "Source"))
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SSubsonicSourceDropdown::MakeEntry(
					LOCTEXT("MetaSoundEntry", "MetaSound"),
					TAttribute<FText>::CreateSP(this, &SSubsonicPlayActionSourceButton::GetMetaSoundSubtitle),
					true,
					TAttribute<bool>::CreateSP(this, &SSubsonicPlayActionSourceButton::IsMetaSoundChosen),
					FSimpleDelegate::CreateSP(this, &SSubsonicPlayActionSourceButton::ShowMetaSoundPage),
					LOCTEXT("MetaSoundEntryTooltip", "Play a MetaSound, whose parameters are set in the Inspector. The picker lists the MetaSounds this action plays."))
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SSubsonicSourceDropdown::MakeEntry(
					LOCTEXT("SingleEntry", "Single"),
					TAttribute<FText>::CreateSP(this, &SSubsonicPlayActionSourceButton::GetSingleSubtitle),
					true,
					TAttribute<bool>::CreateSP(this, &SSubsonicPlayActionSourceButton::IsSoundModeChosen, static_cast<const UScriptStruct*>(FSoundContainerMode_Single::StaticStruct())),
					FSimpleDelegate::CreateSP(this, &SSubsonicPlayActionSourceButton::ShowSinglePage),
					LOCTEXT("SingleEntryTooltip", "Play one SoundWave, shaped on the card."))
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SSubsonicSourceDropdown::MakeEntry(
					LOCTEXT("SelectorEntry", "Selector"),
					TAttribute<FText>::CreateSP(this, &SSubsonicPlayActionSourceButton::GetSelectorSubtitle),
					true,
					TAttribute<bool>::CreateSP(this, &SSubsonicPlayActionSourceButton::IsSoundModeChosen, static_cast<const UScriptStruct*>(FSoundContainerMode_Selector::StaticStruct())),
					FSimpleDelegate::CreateSP(this, &SSubsonicPlayActionSourceButton::ShowSelectorPage),
					LOCTEXT("SelectorEntryTooltip", "Pick one of several SoundWaves each time the action plays, by the rule chosen here. Waves dropped on the card are added to it."))
			];
	}

	void SSubsonicPlayActionSourceButton::OnMetaSoundPicked(const FAssetData& Asset)
	{
		// A MetaSound that fails to load is ignored rather than clearing the action's.
		if (UObject* MetaSound = Asset.GetAsset())
		{
			SSubsonicPlayActionCard::SetMetaSound(Context, MetaSound);
			Dropdown->CloseMenu();
		}
	}

	void SSubsonicPlayActionSourceButton::OnSelectionChosen(const UScriptStruct* RuleType)
	{
		if (RuleType)
		{
			SSubsonicPlayActionCard::SetSoundMode(Context, *RuleType);
		}
		Dropdown->CloseMenu();
	}

	void SSubsonicPlayActionSourceButton::OnWavePicked(const FAssetData& Asset)
	{
		// A sound that fails to load is ignored rather than clearing the Sound.
		if (USoundWave* Sound = Cast<USoundWave>(Asset.GetAsset()))
		{
			SSubsonicPlayActionCard::SetSound(Context, Sound);
			Dropdown->CloseMenu();
		}
	}

	void SSubsonicPlayActionSourceButton::ShowMetaSoundPage()
	{
		Dropdown->ShowPage(MakeMetaSoundPage());
	}

	void SSubsonicPlayActionSourceButton::ShowSelectorPage()
	{
		Dropdown->ShowPage(MakeSelectorPage());
	}

	void SSubsonicPlayActionSourceButton::ShowSinglePage()
	{
		Dropdown->ShowPage(MakeSinglePage());
	}
} // namespace UE::Subsonic::Editor

#undef LOCTEXT_NAMESPACE
