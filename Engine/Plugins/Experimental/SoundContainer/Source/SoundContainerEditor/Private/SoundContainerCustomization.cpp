// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SoundContainerCustomization.h"

#include "Algo/AllOf.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "AssetThumbnail.h"
#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Commands/UIAction.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "IDetailChildrenBuilder.h"
#include "IDetailGroup.h"
#include "Input/Events.h"
#include "Input/Reply.h"
#include "InputCoreTypes.h"
#include "IPropertyUtilities.h"
#include "PropertyCustomizationHelpers.h"
#include "PropertyHandle.h"
#include "Sound/SoundWave.h"
#include "SSoundContainerWidgets.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Styling/ISlateStyle.h"
#include "Styling/SlateColor.h"
#include "Styling/SlateStyleRegistry.h"
#include "SoundContainer.h"
#include "SoundContainerCardModel.h"
#include "SoundContainerEditSource.h"
#include "Textures/SlateIcon.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "SoundContainerCustomization"


namespace UE::SoundContainer::Editor
{
	namespace SoundContainerCustomizationPrivate
	{
		// The lane dialog's lane, wide enough to drag a short fade on a long wave, and as tall as the bank beside it.
		constexpr float LaneDialogLaneWidth = 560.0f;
		constexpr float LaneDialogLaneHeight = 76.0f;

		// A bank of two columns of 58 px knobs, which the value column must not cut off.
		constexpr float BankRowMinWidth = 130.0f;

		const FSlateBrush* GetBrush(FName Name)
		{
			const ISlateStyle* Style = FSlateStyleRegistry::FindSlateStyle("SoundContainerStyle");
			ensureMsgf(Style, TEXT("Missing slate style 'SoundContainerStyle'"));
			return Style ? Style->GetBrush(Name) : FAppStyle::GetNoBrush();
		}

		// The path of the wave of the entry at EntryIndex, or none.
		FSoftObjectPath GetEntryWavePath(const FSoundContainer& Sounds, int32 EntryIndex)
		{
			return Sounds.SoundData.IsValidIndex(EntryIndex) ? Sounds.SoundData[EntryIndex].SoundWave.ToSoftObjectPath() : FSoftObjectPath();
		}

		// Whether the rows built for the first of Containers fit every one, as each edit writes to all of them: the
		// same kind of mode, and the same sounds, which the pickers show: Single mode's one, and each entry's of a
		// selector, whose entries are as many in each.
		bool AreLaidOutAlike(TConstArrayView<FSoundContainer*> Containers)
		{
			const FSoundContainer& First = *Containers[0];
			const bool bIsSelector = First.IsMode<FSoundContainerMode_Selector>();
			const int32 NumShown = bIsSelector ? First.SoundData.Num() : 1;
			return Algo::AllOf(Containers, [&First, bIsSelector, NumShown](const FSoundContainer* Sounds)
			{
				if (Sounds->IsMode<FSoundContainerMode_Selector>() != bIsSelector || (bIsSelector && Sounds->SoundData.Num() != NumShown))
				{
					return false;
				}

				for (int32 EntryIndex = 0; EntryIndex < NumShown; ++EntryIndex)
				{
					if (GetEntryWavePath(*Sounds, EntryIndex) != GetEntryWavePath(First, EntryIndex))
					{
						return false;
					}
				}
				return true;
			});
		}

		// Whether the entry at EntryIndex names an exact wave, which has a lane: read from the wave while it is loaded,
		// and from its class in the asset registry while it is not, so a check made every frame loads nothing.
		bool NamesPlainWave(const FSoundContainer& Sounds, int32 EntryIndex)
		{
			if (!Sounds.SoundData.IsValidIndex(EntryIndex) || Sounds.SoundData[EntryIndex].SoundWave.IsNull())
			{
				return false;
			}

			const TSoftObjectPtr<USoundWave>& Wave = Sounds.SoundData[EntryIndex].SoundWave;
			if (const USoundWave* ResidentWave = Wave.Get())
			{
				return UE::SoundContainer::CanHoldWave(*ResidentWave);
			}
			return CardModel::IsWaveAsset(IAssetRegistry::GetChecked().GetAssetByObjectPath(Wave.ToSoftObjectPath()));
		}

		// The assets that hold the objects PropertyHandle edits, which a picker's asset reference filter weighs a pick against.
		TArray<FAssetData> GetOwnerAssets(const IPropertyHandle& PropertyHandle)
		{
			TArray<UObject*> OuterObjects;
			PropertyHandle.GetOuterObjects(OuterObjects);

			TArray<FAssetData> OwnerAssets;
			for (const UObject* OuterObject : OuterObjects)
			{
				if (OuterObject)
				{
					OwnerAssets.Emplace(OuterObject);
				}
			}
			return OwnerAssets;
		}

		// The lane dialog shown, as the editor shows one at a time.
		TWeakPtr<SWindow> LaneDialogWindow;

		// What the lane dialog shows: an entry of one panel's container property, which the layout the panel builds again for
		// the property, as after an undo, takes the dialog over with (see FSoundContainerCustomization::TakeOverLaneDialog).
		struct FLaneDialogTarget
		{
			TWeakPtr<IPropertyUtilities> Panel;
			TArray<TWeakObjectPtr<UObject>> Objects;
			FString PropertyPath;
			int32 EntryIndex = INDEX_NONE;
			FText ContainerName;
		};
		FLaneDialogTarget LaneDialogTarget;

		FLaneDialogTarget MakeLaneDialogTarget(const IPropertyHandle& PropertyHandle, const TWeakPtr<IPropertyUtilities>& Panel, const int32 EntryIndex)
		{
			TArray<UObject*> OuterObjects;
			PropertyHandle.GetOuterObjects(OuterObjects);

			FLaneDialogTarget Target;
			Target.Panel = Panel;
			for (UObject* OuterObject : OuterObjects)
			{
				Target.Objects.Emplace(OuterObject);
			}
			Target.PropertyPath = PropertyHandle.GeneratePathToProperty();
			Target.EntryIndex = EntryIndex;
			Target.ContainerName = PropertyHandle.GetPropertyDisplayName();
			return Target;
		}

		// Whether two targets name the same property of the same panel, their entries aside.
		bool IsSameContainer(const FLaneDialogTarget& Target, const FLaneDialogTarget& Other)
		{
			return Target.Panel.IsValid() && Target.Panel == Other.Panel && Target.PropertyPath == Other.PropertyPath && Target.Objects == Other.Objects;
		}

		// The lane window's content, which takes the keyboard focus, so the space bar plays and stops the lane's wave, as it
		// auditions in the collection editor. A space typed into a readout stays text.
		class SLaneDialogContent : public SCompoundWidget
		{
		public:
			SLATE_BEGIN_ARGS(SLaneDialogContent) { }
				SLATE_DEFAULT_SLOT(FArguments, Content)
			SLATE_END_ARGS()

			void Construct(const FArguments& InArgs, const TSharedRef<SSoundContainerLane>& InLane)
			{
				Lane = InLane;
				ChildSlot
				[
					InArgs._Content.Widget
				];
			}

			virtual bool SupportsKeyboardFocus() const override
			{
				return true;
			}

			virtual FReply OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override
			{
				const TSharedPtr<SSoundContainerLane> PinnedLane = Lane.Pin();
				if (InKeyEvent.GetKey() != EKeys::SpaceBar || InKeyEvent.IsRepeat() || !PinnedLane.IsValid() || IsTextFocused(InKeyEvent.GetUserIndex()))
				{
					return FReply::Unhandled();
				}

				PinnedLane->TogglePreview();
				return FReply::Handled();
			}

			// A click on the window's background takes the focus back from a readout, so the space bar plays again.
			virtual FReply OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
			{
				return FReply::Handled().SetUserFocus(SharedThis(this), EFocusCause::Mouse);
			}

		private:
			// Whether the user's keyboard focus is in text, which a space is typed into.
			static bool IsTextFocused(const uint32 UserIndex)
			{
				static const FName EditableTextType = "SEditableText";
				static const FName MultiLineEditableTextType = "SMultiLineEditableText";
				const TSharedPtr<SWidget> FocusedWidget = FSlateApplication::Get().GetUserFocusedWidget(UserIndex);
				return FocusedWidget.IsValid() && (FocusedWidget->GetType() == EditableTextType || FocusedWidget->GetType() == MultiLineEditableTextType);
			}

			TWeakPtr<SSoundContainerLane> Lane;
		};

		// The lane of the entry at EntryIndex beside its bank of knobs, and a Close button, for Window. Window closes once
		// Source no longer finds its container, as when the panel that opened it is rebuilt or closed.
		TSharedRef<SWidget> MakeLaneDialogContent(const TSharedRef<FSoundContainerEditSource>& Source, const int32 EntryIndex, const USoundWave& Wave, const bool bIsSelector, const TSharedRef<SWindow>& Window)
		{
			// Single mode's one entry plays with the shared values, which its bank shows beside its own; a selector
			// wave's bank shows its own, which stack on the shared values the details panel shows.
			const ESoundContainerKnobBank Bank = bIsSelector ? ESoundContainerKnobBank::Entry : ESoundContainerKnobBank::Single;
			const TWeakPtr<SWindow> WeakWindow = Window;
			TSharedPtr<SSoundContainerLane> Lane;
			const TSharedRef<SBorder> Panel = SNew(SBorder)
				.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
				.Padding(12.0f)
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot()
					.AutoHeight()
					[
						SNew(SHorizontalBox)
						// The wave's lane, as the card's Single mode lane sits: in a slot under its name and length,
						// stretched to the bank's height.
						+ SHorizontalBox::Slot()
						.FillWidth(1.0f)
						[
							SNew(SBox)
							.MinDesiredWidth(LaneDialogLaneWidth)
							[
								SNew(SBorder)
								.BorderImage(GetBrush("SoundContainerEditor.SlotCard"))
								.Padding(8.0f)
								[
									SNew(SVerticalBox)
									+ SVerticalBox::Slot()
									.AutoHeight()
									.Padding(0.0f, 0.0f, 0.0f, 2.0f)
									[
										SNew(SHorizontalBox)
										+ SHorizontalBox::Slot()
										.AutoWidth()
										.VAlign(VAlign_Center)
										[
											SNew(STextBlock)
											.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
											.Text(SoundContainerWidgets::MakeWaveNameText(&Wave))
										]
										+ SHorizontalBox::Slot()
										.AutoWidth()
										.VAlign(VAlign_Center)
										.Padding(6.0f, 0.0f, 0.0f, 0.0f)
										[
											SNew(STextBlock)
											.Font(FCoreStyle::GetDefaultFontStyle("Regular", 8))
											.ColorAndOpacity(FSlateColor::UseSubduedForeground())
											.Text(SoundContainerWidgets::FormatWaveInfo(Wave))
										]
									]
									+ SVerticalBox::Slot()
									.FillHeight(1.0f)
									[
										SAssignNew(Lane, SSoundContainerLane, Source, Wave)
										.EntryIndex(EntryIndex)
										.Height(LaneDialogLaneHeight)
										.LoopTogglePlace(SoundContainerWidgets::ELoopTogglePlace::LaneDialog)
									]
								]
							]
						]
						+ SHorizontalBox::Slot()
						.AutoWidth()
						.VAlign(VAlign_Center)
						.Padding(12.0f, 0.0f, 0.0f, 0.0f)
						[
							SNew(SSoundContainerKnobBank, Source)
							.Bank(Bank)
							.EntryIndex(EntryIndex)
						]
					]
					+ SVerticalBox::Slot()
					.AutoHeight()
					.HAlign(HAlign_Right)
					.Padding(0.0f, 12.0f, 0.0f, 0.0f)
					[
						SNew(SButton)
						.Text(LOCTEXT("CloseLaneDialog", "Close"))
						.OnClicked_Lambda([WeakWindow]()
						{
							if (const TSharedPtr<SWindow> PinnedWindow = WeakWindow.Pin())
							{
								PinnedWindow->RequestDestroyWindow();
							}
							return FReply::Handled();
						})
					]
				];

			const TSharedRef<SLaneDialogContent> Content = SNew(SLaneDialogContent, Lane.ToSharedRef())
				[
					Panel
				];

			// The rows a panel builds again for the container take the dialog over, which can be a frame after these rows go, so
			// the dialog closes only once Source has found nothing twice running, as after the panel closed or moved to other
			// objects.
			const TSharedRef<int32> MissedChecks = MakeShared<int32>(0);
			Content->RegisterActiveTimer(0.25f, FWidgetActiveTimerDelegate::CreateLambda([Source, WeakWindow, MissedChecks](double, float)
			{
				if (Source->FindContainerView().IsSet())
				{
					*MissedChecks = 0;
					return EActiveTimerReturnType::Continue;
				}

				if (++*MissedChecks < 2)
				{
					return EActiveTimerReturnType::Continue;
				}

				if (const TSharedPtr<SWindow> PinnedWindow = WeakWindow.Pin())
				{
					PinnedWindow->RequestDestroyWindow();
				}
				return EActiveTimerReturnType::Stop;
			}));
			return Content;
		}

		// Shows in Window the lane of the entry at EntryIndex of Source's container, titled with ContainerName and the
		// wave's name. Returns the content, which takes the keyboard focus, or null, touching nothing, for an entry
		// with no exact wave, which has no lane.
		TSharedPtr<SWidget> FillLaneDialog(const TSharedRef<SWindow>& Window, const TSharedRef<FSoundContainerEditSource>& Source, const int32 EntryIndex, const FText& ContainerName)
		{
			const TOptional<CardModel::FContainerView> View = Source->FindContainerView();
			const USoundWave* Wave = View ? CardModel::GetEntryWave(*View, EntryIndex) : nullptr;
			if (!Wave)
			{
				return nullptr;
			}

			const FText WaveName = FText::FromName(Wave->GetFName());
			Window->SetTitle(ContainerName.IsEmpty() ? WaveName : FText::Format(LOCTEXT("LaneDialogTitle", "{0}: {1}"), ContainerName, WaveName));

			// The content takes the keyboard focus, so the space bar plays and stops the lane's wave.
			const TSharedRef<SWidget> Content = MakeLaneDialogContent(Source, EntryIndex, *Wave, View->Sounds.IsMode<FSoundContainerMode_Selector>(), Window);
			Window->SetContent(Content);
			Window->SetWidgetToFocusOnActivate(Content);
			return Content;
		}
	} // namespace SoundContainerCustomizationPrivate

	TSharedRef<IPropertyTypeCustomization> FSoundContainerCustomization::MakeInstance()
	{
		return MakeShared<FSoundContainerCustomization>();
	}

	void FSoundContainerCustomization::CustomizeHeader(TSharedRef<IPropertyHandle> PropertyHandle, FDetailWidgetRow& HeaderRow, IPropertyTypeCustomizationUtils& Utils)
	{
		StructPropertyHandle = PropertyHandle;
		Source = MakeShared<FPropertySoundContainerSource>(PropertyHandle);
		PropertyUtilitiesWeak = Utils.GetPropertyUtilities();
		ThumbnailPool = Utils.GetThumbnailPool();
		TakeOverLaneDialog();

		HeaderRow
		.NameContent()
		[
			PropertyHandle->CreatePropertyNameWidget()
		]
		.ValueContent()
		[
			SNew(STextBlock)
			.Font(Utils.GetRegularFont())
			.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			.Text(TAttribute<FText>::CreateSP(this, &FSoundContainerCustomization::GetSummaryText))
		];
	}

	void FSoundContainerCustomization::CustomizeChildren(TSharedRef<IPropertyHandle> PropertyHandle, IDetailChildrenBuilder& ChildBuilder, IPropertyTypeCustomizationUtils& Utils)
	{
		using namespace SoundContainerCustomizationPrivate;

		if (!Source.IsValid())
		{
			return;
		}

		const TAttribute<bool> IsEditableAttribute = TAttribute<bool>::CreateSP(this, &FSoundContainerCustomization::IsEditable);

		// The mode, which is also a selector's rule, as the card's sound drop-down sets them.
		const FText ModeRowName = LOCTEXT("ModeRowName", "Mode");
		ChildBuilder.AddCustomRow(ModeRowName)
		.NameContent()
		[
			SNew(STextBlock)
			.Font(IDetailLayoutBuilder::GetDetailFont())
			.Text(ModeRowName)
		]
		.ValueContent()
		[
			SNew(SComboButton)
			.IsEnabled(IsEditableAttribute)
			.OnGetMenuContent(FOnGetContent::CreateSP(this, &FSoundContainerCustomization::MakeModeMenu))
			.ToolTipText(LOCTEXT("ModeTooltip", "How a play picks the wave it plays: Single plays the one Sound, and a selection rule picks one of several Waves."))
			.ButtonContent()
			[
				SNew(STextBlock)
				.Font(IDetailLayoutBuilder::GetDetailFont())
				.Text(TAttribute<FText>::CreateSP(this, &FSoundContainerCustomization::GetModeText))
			]
		];

		if (const TSharedPtr<IPropertyHandle> PlaybackModeHandle = PropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FSoundContainer, PlaybackMode)))
		{
			ChildBuilder.AddProperty(PlaybackModeHandle.ToSharedRef());
		}

		// The rows follow the mode as it stood when they were built (see RequestRefresh). Each writes to every container shown,
		// so with containers that need other rows, only the container's settings show.
		SoundDataHandle = PropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FSoundContainer, SoundData));
		const TArray<FSoundContainer*> Containers = Source->GetContainers();
		if (!Containers.IsEmpty() && AreLaidOutAlike(Containers))
		{
			if (Containers[0]->IsMode<FSoundContainerMode_Selector>())
			{
				AddSelectorRows(ChildBuilder);
			}
			else
			{
				AddSoundRows(ChildBuilder);
			}
		}

		if (const TSharedPtr<IPropertyHandle> LoadBehaviorHandle = PropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FSoundContainer, LoadBehavior)))
		{
			ChildBuilder.AddProperty(LoadBehaviorHandle.ToSharedRef());
		}
	}

	void FSoundContainerCustomization::AddSoundRows(IDetailChildrenBuilder& ChildBuilder)
	{
		const FText SoundRowName = LOCTEXT("SoundRowName", "Sound");
		ChildBuilder.AddCustomRow(SoundRowName)
		.NameContent()
		[
			SNew(STextBlock)
			.Font(IDetailLayoutBuilder::GetDetailFont())
			.Text(SoundRowName)
		]
		.ValueContent()
		.MinDesiredWidth(250.0f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			[
				SNew(SObjectPropertyEntryBox)
				.AllowedClass(USoundWave::StaticClass())
				.AllowClear(true)
				.DisplayThumbnail(false)
				.IsEnabled(TAttribute<bool>::CreateSP(this, &FSoundContainerCustomization::IsEditable))
				.ObjectPath(TAttribute<FString>::CreateSP(this, &FSoundContainerCustomization::GetSoundPath))
				.OnObjectChanged(FOnSetObject::CreateSP(this, &FSoundContainerCustomization::OnSoundPicked))
				.OnShouldFilterAsset_Static(&SoundContainerWidgets::ShouldFilterWaveAsset)
				.OwnerAssetDataArray(StructPropertyHandle.IsValid() ? SoundContainerCustomizationPrivate::GetOwnerAssets(*StructPropertyHandle) : TArray<FAssetData>())
				.ThumbnailPool(ThumbnailPool)
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(2.0f, 0.0f, 0.0f, 0.0f)
			[
				MakeLaneButton(0)
			]
		];

		// The level, pitch and filters Single mode plays with. The one entry's window, fades and release show only on
		// its lane, beside the wave they are times in.
		FDetailWidgetRow& LevelsRow = ChildBuilder.AddCustomRow(LOCTEXT("SoundLevelsRowFilter", "Levels"));
		FillBankRow(LevelsRow,
			LOCTEXT("SoundLevelsRowName", "Levels"),
			LOCTEXT("SoundValuesRowTooltip", "The level, pitch and filters the sound plays with. Its window, fades and release are on its lane: open it with the button beside the Sound."),
			ESoundContainerKnobBank::Shared, INDEX_NONE);
	}

	void FSoundContainerCustomization::AddSelectorRows(IDetailChildrenBuilder& ChildBuilder)
	{
		FillBankRow(ChildBuilder.AddCustomRow(LOCTEXT("SharedLevelsRowFilter", "Shared Levels")),
			LOCTEXT("SharedLevelsRowName", "Shared Levels"),
			LOCTEXT("SharedValuesRowTooltip", "The level, pitch and filters every wave plays with. Each wave's own stack on them."),
			ESoundContainerKnobBank::Shared, INDEX_NONE);

		if (SoundDataHandle.IsValid())
		{
			const TSharedRef<FDetailArrayBuilder> WavesBuilder = MakeShared<FDetailArrayBuilder>(SoundDataHandle.ToSharedRef());
			WavesBuilder->SetDisplayName(LOCTEXT("WavesRowName", "Waves"));
			WavesBuilder->OnGenerateArrayElementWidget(FOnGenerateArrayElementWidget::CreateSP(this, &FSoundContainerCustomization::OnGenerateWaveEntry));
			ChildBuilder.AddCustomBuilder(WavesBuilder);
		}
	}

	void FSoundContainerCustomization::OnGenerateWaveEntry(TSharedRef<IPropertyHandle> EntryHandle, int32 Index, IDetailChildrenBuilder& ChildBuilder)
	{
		// Closed until opened, so a long selector shows one row per wave. The element's own button inserts, duplicates or
		// deletes the entry, as no binding names an entry of a container a details panel shows.
		const FText EntryName = FText::Format(LOCTEXT("WaveEntryName", "Wave {0}"), Index);
		IDetailGroup& Group = ChildBuilder.AddGroup(FName(*FString::Printf(TEXT("Wave%d"), Index)), EntryName);
		Group.HeaderRow()
		.NameContent()
		[
			SNew(STextBlock)
			.Font(IDetailLayoutBuilder::GetDetailFont())
			.Text(EntryName)
		]
		.ValueContent()
		.MinDesiredWidth(250.0f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			[
				SNew(SObjectPropertyEntryBox)
				.PropertyHandle(EntryHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FSoundContainerEntry, SoundWave)))
				.AllowedClass(USoundWave::StaticClass())
				.AllowClear(true)
				.DisplayThumbnail(false)
				.IsEnabled(TAttribute<bool>::CreateSP(this, &FSoundContainerCustomization::IsEditable))
				.OnShouldSetAsset_Lambda([](const FAssetData&)
				{
					return false;
				})
				.OnObjectChanged(FOnSetObject::CreateSP(this, &FSoundContainerCustomization::OnEntryWavePicked, Index))
				.OnShouldFilterAsset_Static(&SoundContainerWidgets::ShouldFilterWaveAsset)
				.OwnerAssetDataArray(StructPropertyHandle.IsValid() ? SoundContainerCustomizationPrivate::GetOwnerAssets(*StructPropertyHandle) : TArray<FAssetData>())
				.ThumbnailPool(ThumbnailPool)
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(2.0f, 0.0f, 0.0f, 0.0f)
			[
				MakeLaneButton(Index)
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(2.0f, 0.0f, 0.0f, 0.0f)
			[
				EntryHandle->CreateDefaultPropertyButtonWidgets()
			]
		];

		// The wave's own level, pitch and filters. Its window, fades and release show only on its lane.
		FillBankRow(Group.AddWidgetRow(),
			LOCTEXT("EntryLevelsRowName", "Levels"),
			LOCTEXT("EntryValuesRowTooltip", "This wave's own level, pitch and filters, which stack on the shared ones. Its window, fades and release are on its lane: open it with the button beside the wave."),
			ESoundContainerKnobBank::EntryLevels, Index);
	}

	void FSoundContainerCustomization::FillBankRow(FDetailWidgetRow& Row, const FText& Name, const FText& ToolTip, const ESoundContainerKnobBank Bank, const int32 EntryIndex)
	{
		using namespace SoundContainerCustomizationPrivate;

		Row
		.NameContent()
		[
			SNew(STextBlock)
			.Font(IDetailLayoutBuilder::GetDetailFont())
			.Text(Name)
			.ToolTipText(ToolTip)
		]
		.ValueContent()
		.MinDesiredWidth(BankRowMinWidth)
		.MaxDesiredWidth(TOptional<float>())
		[
			SNew(SBox)
			.Padding(FMargin(0.0f, 4.0f))
			[
				SNew(SSoundContainerKnobBank, Source.ToSharedRef())
				.Bank(Bank)
				.EntryIndex(EntryIndex)
			]
		];
	}

	TSharedRef<SWidget> FSoundContainerCustomization::MakeLaneButton(const int32 EntryIndex)
	{
		// The button the window opens over, which it finds once it exists.
		const TSharedRef<TWeakPtr<SWidget>> ButtonWidget = MakeShared<TWeakPtr<SWidget>>();
		const TSharedRef<SButton> Button = SNew(SButton)
			.ButtonStyle(FAppStyle::Get(), "SimpleButton")
			.ContentPadding(FMargin(3.0f))
			.ToolTipText(LOCTEXT("LaneButtonTooltip", "Open the wave's lane, to edit its start, stop, fades and release beside its waveform."))
			.IsEnabled_Lambda([WeakSource = Source.ToWeakPtr(), EntryIndex]()
			{
				// The lane draws one wave, and its knobs reach as far as that wave runs, so every container shown names the same
				// exact wave at the entry.
				const TSharedPtr<FPropertySoundContainerSource> PinnedSource = WeakSource.Pin();
				const TArray<FSoundContainer*> Containers = PinnedSource.IsValid() ? PinnedSource->GetContainers() : TArray<FSoundContainer*>();
				return !Containers.IsEmpty() && SoundContainerCustomizationPrivate::NamesPlainWave(*Containers[0], EntryIndex)
					&& Algo::AllOf(Containers, [&Containers, EntryIndex](const FSoundContainer* Sounds)
					{
						return SoundContainerCustomizationPrivate::GetEntryWavePath(*Sounds, EntryIndex) == SoundContainerCustomizationPrivate::GetEntryWavePath(*Containers[0], EntryIndex);
					});
			})
			.OnClicked(FOnClicked::CreateSPLambda(this, [this, EntryIndex, ButtonWidget]()
			{
				OpenLaneDialog(EntryIndex, ButtonWidget->Pin());
				return FReply::Handled();
			}))
			[
				SNew(SImage)
				.Image(SoundContainerCustomizationPrivate::GetBrush("SoundContainerEditor.LaneEditor"))
				.DesiredSizeOverride(FVector2D(16.0f, 16.0f))
				.ColorAndOpacity(FSlateColor::UseForeground())
			];
		*ButtonWidget = Button;
		return Button;
	}

	TSharedRef<SWidget> FSoundContainerCustomization::MakeModeMenu()
	{
		FMenuBuilder MenuBuilder(true /*bInShouldCloseWindowAfterMenuSelection*/, nullptr);

		TArray<const UScriptStruct*> ModeTypes = { FSoundContainerMode_Single::StaticStruct() };
		ModeTypes.Append(CardModel::GetSelectorRuleTypes());
		for (const UScriptStruct* ModeType : ModeTypes)
		{
			MenuBuilder.AddMenuEntry(
				ModeType->GetDisplayNameText(),
				ModeType->GetToolTipText(),
				FSlateIcon(),
				FUIAction(
					FExecuteAction::CreateSPLambda(this, [this, ModeType]()
					{
						SetMode(*Source, *ModeType);
						RequestRefresh();
					}),
					FCanExecuteAction::CreateSP(this, &FSoundContainerCustomization::IsEditable),
					FIsActionChecked::CreateSPLambda(this, [this, ModeType]()
					{
						const TArray<FSoundContainer*> Containers = Source->GetContainers();
						return !Containers.IsEmpty() && Algo::AllOf(Containers, [ModeType](const FSoundContainer* Sounds)
						{
							return Sounds->Mode.GetScriptStruct() == ModeType;
						});
					})),
				NAME_None,
				EUserInterfaceActionType::RadioButton);
		}

		return MenuBuilder.MakeWidget();
	}

	FText FSoundContainerCustomization::GetSummaryText() const
	{
		const TArray<FSoundContainer*> Containers = Source.IsValid() ? Source->GetContainers() : TArray<FSoundContainer*>();
		if (Containers.IsEmpty())
		{
			return FText::GetEmpty();
		}

		const FSoundContainer& Sounds = *Containers[0];
		const bool bIsSelector = Sounds.IsMode<FSoundContainerMode_Selector>();
		const bool bAllAlike = Algo::AllOf(Containers, [&Sounds, bIsSelector](const FSoundContainer* Other)
		{
			return Other->Mode.GetScriptStruct() == Sounds.Mode.GetScriptStruct()
				&& (bIsSelector
					? Other->SoundData.Num() == Sounds.SoundData.Num()
					: SoundContainerCustomizationPrivate::GetEntryWavePath(*Other, 0) == SoundContainerCustomizationPrivate::GetEntryWavePath(Sounds, 0));
		});
		if (!bAllAlike)
		{
			return LOCTEXT("MultipleContainersSummary", "Multiple Values");
		}

		if (bIsSelector)
		{
			FFormatNamedArguments Arguments;
			Arguments.Add(TEXT("Rule"), Sounds.Mode.GetScriptStruct()->GetDisplayNameText());
			Arguments.Add(TEXT("Count"), Sounds.SoundData.Num());
			return FText::Format(LOCTEXT("SelectorSummary", "{Rule}, {Count} {Count}|plural(one=wave,other=waves)"), Arguments);
		}

		const FSoftObjectPath WavePath = SoundContainerCustomizationPrivate::GetEntryWavePath(Sounds, 0);
		return WavePath.IsNull() ? LOCTEXT("NoSoundSummary", "No sound") : FText::FromString(WavePath.GetAssetName());
	}

	FText FSoundContainerCustomization::GetModeText() const
	{
		const TArray<FSoundContainer*> Containers = Source.IsValid() ? Source->GetContainers() : TArray<FSoundContainer*>();
		const UScriptStruct* ModeType = Containers.IsEmpty() ? nullptr : Containers[0]->Mode.GetScriptStruct();
		const bool bAllAlike = Algo::AllOf(Containers, [ModeType](const FSoundContainer* Sounds)
		{
			return Sounds->Mode.GetScriptStruct() == ModeType;
		});
		if (!bAllAlike)
		{
			return LOCTEXT("MultipleModes", "Multiple Values");
		}
		return ModeType ? ModeType->GetDisplayNameText() : FText::GetEmpty();
	}

	FString FSoundContainerCustomization::GetSoundPath() const
	{
		return GetEntryWavePath(0);
	}

	FString FSoundContainerCustomization::GetEntryWavePath(const int32 EntryIndex) const
	{
		// The path rather than the loaded wave, as this runs every frame.
		const TArray<FSoundContainer*> Containers = Source.IsValid() ? Source->GetContainers() : TArray<FSoundContainer*>();
		return Containers.IsEmpty() ? FString() : SoundContainerCustomizationPrivate::GetEntryWavePath(*Containers[0], EntryIndex).ToString();
	}

	bool FSoundContainerCustomization::IsEditable() const
	{
		return Source.IsValid() && !Source->IsReadOnly();
	}

	void FSoundContainerCustomization::OnSoundPicked(const FAssetData& Asset)
	{
		// A clear passes no asset, which empties the one entry and keeps it; a sound that fails to load writes nothing.
		USoundWave* Sound = Asset.IsValid() ? Cast<USoundWave>(Asset.GetAsset()) : nullptr;
		if (!Source.IsValid() || (Asset.IsValid() && !Sound))
		{
			return;
		}

		SetSound(*Source, Sound);
		RequestRefresh();
	}

	void FSoundContainerCustomization::OnEntryWavePicked(const FAssetData& Asset, const int32 EntryIndex)
	{
		USoundWave* Wave = Asset.IsValid() ? Cast<USoundWave>(Asset.GetAsset()) : nullptr;
		if (!Source.IsValid() || (Asset.IsValid() && !Wave))
		{
			return;
		}

		SetEntryWave(*Source, EntryIndex, Wave);
		RequestRefresh();
	}

	void FSoundContainerCustomization::RequestRefresh() const
	{
		if (const TSharedPtr<IPropertyUtilities> PropertyUtilities = PropertyUtilitiesWeak.Pin())
		{
			PropertyUtilities->RequestForceRefresh();
		}
	}

	void FSoundContainerCustomization::SetMode(const FPropertySoundContainerSource& Source, const UScriptStruct& ModeType)
	{
		static const FName AbstractName = "Abstract";
		if (!ensureMsgf(ModeType.IsChildOf(FSoundContainerMode::StaticStruct()) && !ModeType.HasMetaData(AbstractName), TEXT("'%s' is not a sound mode a container can take"), *ModeType.GetName()))
		{
			return;
		}

		const TArray<FSoundContainer*> Containers = Source.GetContainers();
		const bool bIsSet = Algo::AllOf(Containers, [&ModeType](const FSoundContainer* Sounds)
		{
			return Sounds->Mode.GetScriptStruct() == &ModeType;
		});
		if (Containers.IsEmpty() || bIsSet)
		{
			return;
		}

		if (const TUniquePtr<ISoundContainerEdit> Edit = Source.BeginEdit(LOCTEXT("SetSoundModeTransaction", "Set Sound Mode")))
		{
			Edit->Write([&ModeType](FSoundContainer& Sounds, const CardModel::FContainerView& View)
			{
				CardModel::SwitchMode(View, Sounds, ModeType);
			}, ESoundContainerEditStep::Final);
		}
	}

	void FSoundContainerCustomization::SetSound(const FPropertySoundContainerSource& Source, USoundWave* Sound)
	{
		if (Sound && !UE::SoundContainer::CanHoldWave(*Sound))
		{
			return;
		}

		// By path, which also matches a container whose one entry is empty when Sound is null.
		const FSoftObjectPath SoundPath(Sound);
		const TArray<FSoundContainer*> Containers = Source.GetContainers();
		const bool bIsHeld = Algo::AllOf(Containers, [&SoundPath](const FSoundContainer* Sounds)
		{
			return Sounds->IsMode<FSoundContainerMode_Single>() && Sounds->SoundData.Num() <= 1
				&& SoundContainerCustomizationPrivate::GetEntryWavePath(*Sounds, 0) == SoundPath;
		});
		if (Containers.IsEmpty() || bIsHeld)
		{
			return;
		}

		if (const TUniquePtr<ISoundContainerEdit> Edit = Source.BeginEdit(LOCTEXT("SetSoundTransaction", "Set Sound")))
		{
			Edit->Write([Sound](FSoundContainer& Sounds, const CardModel::FContainerView& View)
			{
				CardModel::ApplySound(View, Sounds, Sound);
			}, ESoundContainerEditStep::Final);
		}
	}

	void FSoundContainerCustomization::SetEntryWave(const FPropertySoundContainerSource& Source, const int32 EntryIndex, USoundWave* Wave)
	{
		if (Wave && !UE::SoundContainer::CanHoldWave(*Wave))
		{
			return;
		}

		const FSoftObjectPath WavePath(Wave);
		const TArray<FSoundContainer*> Containers = Source.GetContainers();
		const bool bIsHeld = Algo::AllOf(Containers, [EntryIndex, &WavePath](const FSoundContainer* Sounds)
		{
			return !Sounds->SoundData.IsValidIndex(EntryIndex) || SoundContainerCustomizationPrivate::GetEntryWavePath(*Sounds, EntryIndex) == WavePath;
		});
		if (Containers.IsEmpty() || bIsHeld)
		{
			return;
		}

		if (const TUniquePtr<ISoundContainerEdit> Edit = Source.BeginEdit(LOCTEXT("ReplaceWaveTransaction", "Replace Wave")))
		{
			Edit->Write([EntryIndex, Wave](FSoundContainer& Sounds, const CardModel::FContainerView& View)
			{
				CardModel::WriteEntryWave(View, Sounds, EntryIndex, Wave);
			}, ESoundContainerEditStep::Final);
		}
	}

	void FSoundContainerCustomization::OpenLaneDialog(const int32 EntryIndex, const TSharedPtr<SWidget>& ParentWidget)
	{
		using namespace SoundContainerCustomizationPrivate;

		if (!Source.IsValid() || !StructPropertyHandle.IsValid())
		{
			return;
		}

		// A child of the window that holds the panel, as a color picker is, so it stays above that window while the panel is in
		// use, and a modal opened later shows above it. One shows at a time: another lane takes the open one's place, in the same
		// window while that window has the same parent.
		const TSharedPtr<SWindow> ParentWindow = ParentWidget.IsValid() ? FSlateApplication::Get().FindWidgetWindow(ParentWidget.ToSharedRef()) : nullptr;
		TSharedPtr<SWindow> Window = LaneDialogWindow.Pin();
		if (Window.IsValid() && Window->GetParentWindow() != ParentWindow)
		{
			Window->RequestDestroyWindow();
			Window.Reset();
		}

		const bool bIsNewWindow = !Window.IsValid();
		if (bIsNewWindow)
		{
			Window = SNew(SWindow)
				.SizingRule(ESizingRule::Autosized)
				.SupportsMaximize(false)
				.SupportsMinimize(false);
		}

		const FLaneDialogTarget Target = MakeLaneDialogTarget(*StructPropertyHandle, PropertyUtilitiesWeak, EntryIndex);
		const TSharedPtr<SWidget> Content = FillLaneDialog(Window.ToSharedRef(), Source.ToSharedRef(), EntryIndex, Target.ContainerName);
		if (!Content.IsValid())
		{
			return;
		}

		LaneDialogTarget = Target;
		if (bIsNewWindow)
		{
			LaneDialogWindow = Window;
			if (ParentWindow.IsValid())
			{
				FSlateApplication::Get().AddWindowAsNativeChild(Window.ToSharedRef(), ParentWindow.ToSharedRef());
			}
			else
			{
				FSlateApplication::Get().AddWindow(Window.ToSharedRef());
			}
		}
		else
		{
			Window->BringToFront();
		}
		FSlateApplication::Get().SetAllUserFocus(Content.ToSharedRef(), EFocusCause::SetDirectly);
	}

	void FSoundContainerCustomization::TakeOverLaneDialog()
	{
		using namespace SoundContainerCustomizationPrivate;

		const TSharedPtr<SWindow> Window = LaneDialogWindow.Pin();
		if (!Window.IsValid() || !Source.IsValid() || !StructPropertyHandle.IsValid())
		{
			return;
		}

		const FLaneDialogTarget Target = MakeLaneDialogTarget(*StructPropertyHandle, PropertyUtilitiesWeak, LaneDialogTarget.EntryIndex);
		if (!IsSameContainer(LaneDialogTarget, Target))
		{
			return;
		}

		// The window keeps its place, and the keyboard focus if it had it. An entry the edit left with no exact wave,
		// as after undoing the wave's pick, has no lane to show.
		const bool bHadFocus = FSlateApplication::Get().GetActiveTopLevelWindow() == Window;
		const TSharedPtr<SWidget> Content = FillLaneDialog(Window.ToSharedRef(), Source.ToSharedRef(), Target.EntryIndex, Target.ContainerName);
		if (!Content.IsValid())
		{
			Window->RequestDestroyWindow();
			return;
		}

		LaneDialogTarget = Target;
		if (bHadFocus)
		{
			FSlateApplication::Get().SetAllUserFocus(Content.ToSharedRef(), EFocusCause::SetDirectly);
		}
	}
} // namespace UE::SoundContainer::Editor

#undef LOCTEXT_NAMESPACE
