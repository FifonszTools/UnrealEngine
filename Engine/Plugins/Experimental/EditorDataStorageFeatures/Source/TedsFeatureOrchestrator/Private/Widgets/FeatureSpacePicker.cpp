// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "FeatureSpacePicker.h"

#include "DataStorage/Scope/EditorDataScope.h"
#include "Fonts/FontMeasure.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Rendering/SlateRenderer.h"
#include "Styling/SegmentedControlStyle.h"
#include "Styling/StyleDefaults.h"
#include "Styling/AppStyle.h"
#include "TedsFeatureOrchestratorColumns.h"
#include "TedsFeatureOrchestratorSpaceMenu.h"
#include "TedsFeatureOrchestratorSpaceModel.h"
#include "ToolMenu.h"
#include "ToolMenuSection.h"
#include "ToolMenus.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SComboBox.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SWrapBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(FeatureSpacePicker)

#define LOCTEXT_NAMESPACE "FeatureSpacePicker"

FFeatureSpacePickerConstructor::FFeatureSpacePickerConstructor()
	: Super(StaticStruct())
{
}

TSharedPtr<SWidget> FFeatureSpacePickerConstructor::CreateWidget(
	UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi,
	UE::Editor::DataStorage::RowHandle TargetRow,
	UE::Editor::DataStorage::RowHandle WidgetRow,
	const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::Editor::DataStorage::FeatureOrchestrator;

	if (!DataStorage)
	{
		return nullptr;
	}

	const FFeatureOrchestratorHostScope* HostScope = DataStorage->IsRowAvailable(TargetRow)
		? DataStorage->GetScopeData<FFeatureOrchestratorHostScope>(TargetRow)
		: nullptr;
	if (!HostScope || !HostScope->ShownSpaceModel.IsValid())
	{
		HostScope = DataStorage->GetScopeData<FFeatureOrchestratorHostScope>(Scope::GetCurrentScope());
	}
	if (!HostScope || !HostScope->ShownSpaceModel.IsValid())
	{
		return nullptr;
	}

	return SNew(SFeatureSpacePicker).Model(HostScope->ShownSpaceModel);
}

namespace UE::Editor::DataStorage::FeatureOrchestrator
{

namespace SpaceMenu
{

namespace Private
{
	using FWeakModel = TWeakPtr<FFeatureSpaceModel>;

	/** What can be done to the space now. Nothing, if the model no longer lists it. */
	FFeatureSpaceCapabilities FindCapabilities(const FFeatureSpaceModel& Model, const FFeatureSpaceRef& Space)
	{
		const FFeatureSpaceSummary* Summary = Model.GetListedSpaces()->Get().FindByPredicate([&Space](const FFeatureSpaceSummary& Other) { return Other.Ref == Space; });
		return Summary ? Summary->Capabilities : FFeatureSpaceCapabilities();
	}

	/** An operation on a space of the model, enabled while the space's capabilities allow it. */
	FUIAction MakeAction(const FWeakModel& WeakModel, const FFeatureSpaceRef& Space, TFunction<void(FFeatureSpaceModel&)> Execute, TFunction<bool(const FFeatureSpaceCapabilities&)> CanExecute)
	{
		return FUIAction(
			FExecuteAction::CreateLambda([WeakModel, Execute = MoveTemp(Execute)]()
			{
				if (const TSharedPtr<FFeatureSpaceModel> Pinned = WeakModel.Pin())
				{
					Execute(*Pinned);
				}
			}),
			FCanExecuteAction::CreateLambda([WeakModel, Space, CanExecute = MoveTemp(CanExecute)]()
			{
				const TSharedPtr<FFeatureSpaceModel> Pinned = WeakModel.Pin();
				return Pinned && CanExecute(FindCapabilities(*Pinned, Space));
			}));
	}

	/** Only enables a sub-menu: opening it is the menu's own doing. */
	FUIAction MakeSubMenuAction(const FWeakModel& WeakModel, const FFeatureSpaceRef& Space, TFunction<bool(const FFeatureSpaceCapabilities&)> CanExecute)
	{
		return MakeAction(WeakModel, Space, [](FFeatureSpaceModel&) {}, MoveTemp(CanExecute));
	}

	/**
	 * A small dialog asking for a space's name, and where to keep it if asked. Enter accepts a name that isn't blank;
	 * Escape and Cancel close it with nothing done.
	 */
	class SFeatureSpaceNameDialog : public SCompoundWidget
	{
	public:
		using FOnAccept = TFunction<void(const FText& Name, EFeatureSpaceLocation Location)>;

		SLATE_BEGIN_ARGS(SFeatureSpaceNameDialog) {}
			SLATE_ARGUMENT(FText, InitialName)
			SLATE_ARGUMENT(FText, AcceptText)
			/** Asks where to keep the space too, starting at this location, when set. */
			SLATE_ARGUMENT(TOptional<EFeatureSpaceLocation>, InitialLocation)
			SLATE_ARGUMENT(FOnAccept, OnAccept)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			Name = InArgs._InitialName;
			Location = InArgs._InitialLocation.Get(EFeatureSpaceLocation::User);
			OnAccept = InArgs._OnAccept;

			const TSharedRef<SVerticalBox> Fields = SNew(SVerticalBox)
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(0.0f, 0.0f, 0.0f, 4.0f)
				[
					SNew(STextBlock)
					.Text(LOCTEXT("NameDialogName", "Name"))
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SAssignNew(NameBox, SEditableTextBox)
					.Text(Name)
					.SelectAllTextWhenFocused(true)
					.OnTextChanged_Lambda([this](const FText& Text) { Name = Text; })
					.OnTextCommitted_Lambda([this](const FText& Text, ETextCommit::Type CommitType)
					{
						Name = Text;
						if (CommitType == ETextCommit::OnEnter)
						{
							Accept();
						}
					})
				];

			if (InArgs._InitialLocation.IsSet())
			{
				for (const EFeatureSpaceLocation Each : SaveLocations)
				{
					Locations.Add(MakeShared<EFeatureSpaceLocation>(Each));
				}
				const TSharedPtr<EFeatureSpaceLocation>* Initial = Locations.FindByPredicate([this](const TSharedPtr<EFeatureSpaceLocation>& Each) { return *Each == Location; });

				Fields->AddSlot()
					.AutoHeight()
					.Padding(0.0f, 12.0f, 0.0f, 4.0f)
					[
						SNew(STextBlock)
						.Text(LOCTEXT("NameDialogLocation", "Keep In"))
					];
				Fields->AddSlot()
					.AutoHeight()
					[
						SNew(SComboBox<TSharedPtr<EFeatureSpaceLocation>>)
						.OptionsSource(&Locations)
						.InitiallySelectedItem(Initial ? *Initial : nullptr)
						.OnGenerateWidget_Lambda([](const TSharedPtr<EFeatureSpaceLocation>& Each)
						{
							return SNew(STextBlock)
								.Text(GetLocationDisplayName(*Each))
								.ToolTipText(GetLocationTooltip(*Each));
						})
						.OnSelectionChanged_Lambda([this](const TSharedPtr<EFeatureSpaceLocation>& Each, ESelectInfo::Type)
						{
							if (Each.IsValid())
							{
								Location = *Each;
							}
						})
						[
							SNew(STextBlock)
							.Text_Lambda([this]() { return GetLocationDisplayName(Location); })
						]
					];
			}

			ChildSlot
			[
				SNew(SBorder)
				.BorderImage(FAppStyle::Get().GetBrush("Brushes.Panel"))
				.Padding(16.0f)
				[
					SNew(SBox)
					.MinDesiredWidth(320.0f)
					[
						SNew(SVerticalBox)
						+ SVerticalBox::Slot()
						.AutoHeight()
						[
							Fields
						]
						+ SVerticalBox::Slot()
						.AutoHeight()
						.HAlign(HAlign_Right)
						.Padding(0.0f, 16.0f, 0.0f, 0.0f)
						[
							SNew(SHorizontalBox)
							+ SHorizontalBox::Slot()
							.AutoWidth()
							[
								SNew(SButton)
								.ButtonStyle(&FAppStyle::Get().GetWidgetStyle<FButtonStyle>("PrimaryButton"))
								.Text(InArgs._AcceptText)
								.IsEnabled_Lambda([this]() { return !Name.IsEmptyOrWhitespace(); })
								.OnClicked_Lambda([this]() { Accept(); return FReply::Handled(); })
							]
							+ SHorizontalBox::Slot()
							.AutoWidth()
							.Padding(8.0f, 0.0f, 0.0f, 0.0f)
							[
								SNew(SButton)
								.Text(LOCTEXT("NameDialogCancel", "Cancel"))
								.OnClicked_Lambda([this]() { Close(); return FReply::Handled(); })
							]
						]
					]
				]
			];
		}

		TSharedPtr<SWidget> GetNameBox() const { return NameBox; }

		virtual bool SupportsKeyboardFocus() const override { return true; }

		virtual FReply OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override
		{
			if (InKeyEvent.GetKey() == EKeys::Escape)
			{
				Close();
				return FReply::Handled();
			}
			return SCompoundWidget::OnKeyDown(MyGeometry, InKeyEvent);
		}

	private:
		void Accept()
		{
			if (Name.IsEmptyOrWhitespace())
			{
				return;
			}
			// Closed first: what accepting does may change the spaces the menus were made from.
			FOnAccept Accepted = MoveTemp(OnAccept);
			const FText AcceptedName = Name;
			const EFeatureSpaceLocation AcceptedLocation = Location;
			Close();
			if (Accepted)
			{
				Accepted(AcceptedName, AcceptedLocation);
			}
		}

		void Close()
		{
			if (const TSharedPtr<SWindow> Window = FSlateApplication::Get().FindWidgetWindow(AsShared()))
			{
				Window->RequestDestroyWindow();
			}
		}

		FText Name;
		EFeatureSpaceLocation Location = EFeatureSpaceLocation::User;
		FOnAccept OnAccept;
		TArray<TSharedPtr<EFeatureSpaceLocation>> Locations;
		TSharedPtr<SEditableTextBox> NameBox;
	};

	/** Opens a name dialog over the active window, and waits for it to close. */
	void OpenNameDialog(const FText& Title, const FText& InitialName, const FText& AcceptText, TOptional<EFeatureSpaceLocation> InitialLocation, SFeatureSpaceNameDialog::FOnAccept OnAccept)
	{
		const TSharedRef<SFeatureSpaceNameDialog> Dialog = SNew(SFeatureSpaceNameDialog)
			.InitialName(InitialName)
			.AcceptText(AcceptText)
			.InitialLocation(InitialLocation)
			.OnAccept(MoveTemp(OnAccept));

		const TSharedRef<SWindow> Window = SNew(SWindow)
			.Title(Title)
			.SizingRule(ESizingRule::Autosized)
			.SupportsMinimize(false)
			.SupportsMaximize(false)
			[
				Dialog
			];
		Window->SetWidgetToFocusOnActivate(Dialog->GetNameBox());

		FSlateApplication::Get().AddModalWindow(Window, FSlateApplication::Get().GetActiveTopLevelWindow());
	}

	/** Fills a sub-menu listing the locations the space can go, but, if asked, the one it is in. */
	void FillLocationMenu(UToolMenu* Menu, const FWeakModel& WeakModel, const FFeatureSpaceRef& Space, TFunction<void(FFeatureSpaceModel&, EFeatureSpaceLocation)> Use, bool bSkipCurrent)
	{
		const EFeatureSpaceLocation Current = Space.Location;

		FToolMenuSection& Section = Menu->AddSection("Locations");
		for (const EFeatureSpaceLocation Location : SaveLocations)
		{
			if (bSkipCurrent && Location == Current)
			{
				continue;
			}

			Section.AddMenuEntry(
				FName(*FString::Printf(TEXT("Location%d"), static_cast<int32>(Location))),
				GetLocationDisplayName(Location),
				GetLocationTooltip(Location),
				FSlateIcon(),
				FUIAction(FExecuteAction::CreateLambda([WeakModel, Use, Location]()
				{
					if (const TSharedPtr<FFeatureSpaceModel> Pinned = WeakModel.Pin())
					{
						Use(*Pinned, Location);
					}
				})));
		}
	}

	/** Whether the model lists the space as pinned now. */
	bool IsPinned(const FWeakModel& WeakModel, const FFeatureSpaceRef& Space)
	{
		const TSharedPtr<FFeatureSpaceModel> Pinned = WeakModel.Pin();
		const FFeatureSpaceSummary* Found = Pinned
			? Pinned->GetListedSpaces()->Get().FindByPredicate([&Space](const FFeatureSpaceSummary& Other) { return Other.Ref == Space; })
			: nullptr;
		return Found && Found->bPinned;
	}

	/**
	 * A space's entry: a check while it is the active one, its icon and its name, and a star that pins it, filled while it
	 * is pinned. The star is a button of its own, so clicking it pins or unpins the space and leaves the menu open; clicking
	 * the rest of the entry selects the space.
	 */
	void AddSpaceEntry(FToolMenuSection& Section, const FWeakModel& WeakModel, const FFeatureSpaceSummary& Space)
	{
		const FFeatureSpaceRef Ref = Space.Ref;

		const TSharedRef<SWidget> Widget = SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.0f, 0.0f, 4.0f, 0.0f)
			[
				SNew(SImage)
				.Image(FAppStyle::Get().GetBrush("Icons.Check"))
				.ColorAndOpacity(FSlateColor::UseForeground())
				.Visibility_Lambda([WeakModel, Ref]()
				{
					const TSharedPtr<FFeatureSpaceModel> Pinned = WeakModel.Pin();
					return Pinned && Pinned->GetActiveSpace()->Get() == Ref ? EVisibility::Visible : EVisibility::Hidden;
				})
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.0f, 0.0f, 6.0f, 0.0f)
			[
				SNew(SImage)
				.Image(Space.Icon.GetIcon())
				.ColorAndOpacity(FSlateColor::UseForeground())
			]
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				// Where it is kept, and what it came from, are in the tooltip. Unsaved changes are in the label.
				.Text(Space.bModified ? MakeModifiedLabel(Space.DisplayName) : Space.DisplayName)
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(12.0f, 0.0f, 0.0f, 0.0f)
			[
				SNew(SButton)
				.ButtonStyle(&FAppStyle::Get().GetWidgetStyle<FButtonStyle>("SimpleButton"))
				.ContentPadding(FMargin(2.0f, 0.0f))
				.ToolTipText_Lambda([WeakModel, Ref]()
				{
					return IsPinned(WeakModel, Ref)
						? LOCTEXT("UnpinSpaceToolTip", "Unpin this space, so it isn't kept one click away")
						: LOCTEXT("PinSpaceToolTip", "Pin this space, so it is one click away, next to this menu");
				})
				.OnClicked_Lambda([WeakModel, Ref]()
				{
					if (const TSharedPtr<FFeatureSpaceModel> Pinned = WeakModel.Pin())
					{
						if (IsPinned(WeakModel, Ref))
						{
							Pinned->Unpin(Ref);
						}
						else
						{
							Pinned->Pin(Ref);
						}
					}
					return FReply::Handled();
				})
				[
					SNew(SImage)
					.ColorAndOpacity(FSlateColor::UseForeground())
					.Image_Lambda([WeakModel, Ref]()
					{
						return FAppStyle::Get().GetBrush(IsPinned(WeakModel, Ref) ? "Icons.Star" : "Icons.Star.Outline");
					})
				]
			];

		FToolMenuEntry Entry = FToolMenuEntry::InitMenuEntry(
			FName(*FString::Printf(TEXT("%s.%d"), *Ref.SpaceId.ToString(), static_cast<int32>(Ref.Location))),
			FUIAction(
				FExecuteAction::CreateLambda([WeakModel, Ref]()
				{
					if (const TSharedPtr<FFeatureSpaceModel> Pinned = WeakModel.Pin())
					{
						Pinned->Select(Ref);
					}
				}),
				FCanExecuteAction::CreateLambda([WeakModel, Ref]()
				{
					const TSharedPtr<FFeatureSpaceModel> Pinned = WeakModel.Pin();
					const FFeatureSpaceSummary* Found = Pinned
						? Pinned->GetListedSpaces()->Get().FindByPredicate([&Ref](const FFeatureSpaceSummary& Other) { return Other.Ref == Ref; })
						: nullptr;
					return Found && Found->bAvailable;
				})),
			Widget);
		Entry.ToolTip = MakeSpaceToolTip(Space);
		Section.AddEntry(Entry);
	}

	/** Whether a menu has entries yet. */
	bool HasEntries(const UToolMenu* Menu)
	{
		return Menu->Sections.ContainsByPredicate([](const FToolMenuSection& Section) { return !Section.Blocks.IsEmpty(); });
	}

	/**
	 * Adds a section without a heading, set apart from the entries above it by a separator. Menus don't separate sections by
	 * themselves: they only show their headings.
	 */
	FToolMenuSection& AddSeparatedSection(UToolMenu* Menu, FName Name)
	{
		const bool bAfterEntries = HasEntries(Menu);
		FToolMenuSection& Section = Menu->AddSection(Name);
		if (bAfterEntries)
		{
			Section.AddSeparator(FName(*(Name.ToString() + TEXT("Separator"))));
		}
		return Section;
	}

	/** The model's offered icons as a grid of toggle buttons, the space's own icon checked. Icons whose brush no style has are left out. */
	void FillIconMenu(UToolMenu* Menu, const FWeakModel& WeakModel, const FFeatureSpaceRef& Space, const FSlateIcon& CurrentIcon)
	{
		const TSharedPtr<FFeatureSpaceModel> Model = WeakModel.Pin();
		if (!Menu || !Model)
		{
			return;
		}

		constexpr float IconSize = 20.f;
		constexpr float ButtonPadding = 6.f;
		constexpr int32 IconsPerRow = 6;
		const TSharedRef<SWrapBox> Icons = SNew(SWrapBox).PreferredSize(IconsPerRow * (IconSize + 2.f * ButtonPadding + 4.f));
		for (const FSlateIcon& Icon : Model->GetOfferedIcons())
		{
			const FSlateBrush* Brush = Icon.GetOptionalIcon();
			if (!Brush)
			{
				continue;
			}

			Icons->AddSlot()
			.Padding(2.f)
			[
				SNew(SCheckBox)
				.Style(FAppStyle::Get(), "ToggleButtonCheckbox")
				.Padding(FMargin(ButtonPadding))
				.ToolTipText(FText::FromName(Icon.GetStyleName()))
				.IsChecked(Icon == CurrentIcon ? ECheckBoxState::Checked : ECheckBoxState::Unchecked)
				.OnCheckStateChanged_Lambda([WeakModel, Space, Icon](ECheckBoxState)
				{
					if (const TSharedPtr<FFeatureSpaceModel> Pinned = WeakModel.Pin())
					{
						Pinned->SetIcon(Space, Icon);
					}
					FSlateApplication::Get().DismissAllMenus();
				})
				[
					SNew(SImage)
					.Image(Brush)
					.DesiredSizeOverride(FVector2D(IconSize))
					.ColorAndOpacity(FSlateColor::UseForeground())
				]
			];
		}
		Menu->AddSection("SpaceIcons").AddEntry(FToolMenuEntry::InitWidget("SpaceIcons", Icons, FText::GetEmpty(), /*bNoIndent*/ true));
	}
}

FText MakeModifiedLabel(const FText& Name)
{
	return FText::Format(LOCTEXT("ModifiedSpace", "{0} *"), Name);
}

FText MakeSpaceToolTip(const FFeatureSpaceSummary& Space)
{
	TArray<FText> Lines;
	if (!Space.ToolTip.IsEmpty())
	{
		Lines.Add(Space.ToolTip);
	}

	if (Space.bCustomized)
	{
		Lines.Add(FText::Format(LOCTEXT("CustomizedToolTip", "Customized, kept in {0}. Reset it to go back to the built-in space."), GetLocationDisplayName(Space.Ref.Location)));
	}
	else
	{
		Lines.Add(FText::Format(LOCTEXT("LocationToolTip", "Kept in {0}."), GetLocationDisplayName(Space.Ref.Location)));
	}

	if (!Space.BasedOnName.IsEmpty())
	{
		Lines.Add(Space.bBaseMissing
			? FText::Format(LOCTEXT("BaseMissingToolTip", "Based on {0}, which isn't here."), Space.BasedOnName)
			: FText::Format(LOCTEXT("BasedOnToolTip", "Based on {0}."), Space.BasedOnName));
	}

	if (Space.bModified)
	{
		Lines.Add(LOCTEXT("ModifiedTooltip", "Modified from its saved state."));
	}

	if (!Space.bAvailable)
	{
		Lines.Add(LOCTEXT("UnavailableToolTip", "Not every panel it needs is available here."));
	}
	return FText::Join(FText::FromString(TEXT("\n")), Lines);
}

void FillSpaces(UToolMenu* Menu, const TSharedRef<FFeatureSpaceModel>& Model)
{
	using namespace Private;

	// Copies: the menu is built from the model as it is now.
	const TArray<FFeatureSpaceSummary> Spaces = Model->GetListedSpaces()->Get();
	if (!Menu || Spaces.IsEmpty())
	{
		return;
	}

	const FWeakModel WeakModel = Model;

	// The pinned spaces first, in pin order. Then the other built-ins, with their customizations in their place, then the
	// user's and the project's own spaces, apart. Spaces that aren't available aren't listed: they can't be picked.
	const TArray<FFeatureSpaceSummary> PinnedSpaces = Model->GetPinnedListedSpaces()->Get();
	if (!PinnedSpaces.IsEmpty())
	{
		FToolMenuSection& PinnedSection = Menu->AddSection("PinnedSpaces", LOCTEXT("PinnedSection", "Pinned"));
		for (const FFeatureSpaceSummary& Space : PinnedSpaces)
		{
			AddSpaceEntry(PinnedSection, WeakModel, Space);
		}
	}

	FToolMenuSection& SpacesSection = Menu->AddSection("Spaces", LOCTEXT("SpacesSection", "Spaces"));
	TArray<const FFeatureSpaceSummary*> SavedSpaces;
	for (const FFeatureSpaceSummary& Space : Spaces)
	{
		if (!Space.bAvailable || Space.bPinned)
		{
			continue;
		}
		if (Space.Ref.Location == EFeatureSpaceLocation::BuiltIn || Space.bCustomized)
		{
			AddSpaceEntry(SpacesSection, WeakModel, Space);
		}
		else
		{
			SavedSpaces.Add(&Space);
		}
	}

	if (!SavedSpaces.IsEmpty())
	{
		FToolMenuSection& SavedSection = AddSeparatedSection(Menu, "SavedSpaces");
		for (const FFeatureSpaceSummary* Space : SavedSpaces)
		{
			AddSpaceEntry(SavedSection, WeakModel, *Space);
		}
	}
}

void OpenSaveAsDialog(const TSharedRef<FFeatureSpaceModel>& Model, const FFeatureSpaceRef& Space)
{
	const FFeatureSpaceSummary* Summary = Model->GetListedSpaces()->Get().FindByPredicate([&Space](const FFeatureSpaceSummary& Other) { return Other.Ref == Space; });
	if (!Summary)
	{
		return;
	}

	const TWeakPtr<FFeatureSpaceModel> WeakModel = Model;
	Private::OpenNameDialog(
		LOCTEXT("SaveAsDialogTitle", "Save Feature Space As"),
		FText::Format(LOCTEXT("SaveAsDefaultName", "{0} Copy"), Summary->DisplayName),
		LOCTEXT("SaveAsDialogAccept", "Save"),
		EFeatureSpaceLocation::User,
		[WeakModel, Space](const FText& Name, EFeatureSpaceLocation Location)
		{
			if (const TSharedPtr<FFeatureSpaceModel> Pinned = WeakModel.Pin())
			{
				Pinned->SaveAs(Space, Name, Location);
			}
		});
}

void OpenRenameDialog(const TSharedRef<FFeatureSpaceModel>& Model, const FFeatureSpaceRef& Space)
{
	const FFeatureSpaceSummary* Summary = Model->GetListedSpaces()->Get().FindByPredicate([&Space](const FFeatureSpaceSummary& Other) { return Other.Ref == Space; });
	if (!Summary)
	{
		return;
	}

	const TWeakPtr<FFeatureSpaceModel> WeakModel = Model;
	Private::OpenNameDialog(
		LOCTEXT("RenameDialogTitle", "Rename Feature Space"),
		Summary->DisplayName,
		LOCTEXT("RenameDialogAccept", "Rename"),
		TOptional<EFeatureSpaceLocation>(),
		[WeakModel, Space](const FText& Name, EFeatureSpaceLocation)
		{
			if (const TSharedPtr<FFeatureSpaceModel> Pinned = WeakModel.Pin())
			{
				Pinned->Rename(Space, Name);
			}
		});
}

void FillSpaceActions(UToolMenu* Menu, const TSharedRef<FFeatureSpaceModel>& Model, const FFeatureSpaceRef& Space)
{
	using namespace Private;

	// A copy: the menu is built from the space as it is now. Nothing here needs the space to be the active one.
	const FFeatureSpaceSummary* Found = Model->GetListedSpaces()->Get().FindByPredicate([&Space](const FFeatureSpaceSummary& Other) { return Other.Ref == Space; });
	if (!Menu || !Found)
	{
		return;
	}

	const FFeatureSpaceSummary Summary = *Found;
	const FWeakModel WeakModel = Model;
	const FFeatureSpaceCapabilities& Can = Summary.Capabilities;
	const FText ResetToName = Can.ResetToName;
	const FName AppStyle = FAppStyle::GetAppStyleSetName();

	// Rename, Save, Save As and Move To: what keeps the space, and where.
	FToolMenuSection& ActionsSection = AddSeparatedSection(Menu, "SpaceActions");

	if (Can.bCanRenameAndDelete)
	{
		ActionsSection.AddMenuEntry(
			"RenameSpace",
			LOCTEXT("RenameSpace", "Rename"),
			LOCTEXT("RenameSpaceToolTip", "Changes the name of this space."),
			FSlateIcon(AppStyle, "Icons.Edit"),
			MakeAction(WeakModel, Space, [WeakModel, Space](FFeatureSpaceModel&)
			{
				if (const TSharedPtr<FFeatureSpaceModel> Pinned = WeakModel.Pin())
				{
					OpenRenameDialog(Pinned.ToSharedRef(), Space);
				}
			}, [](const FFeatureSpaceCapabilities& C) { return C.bCanRenameAndDelete; }));
	}

	if (Can.bCanChangeIcon && !Model->GetOfferedIcons().IsEmpty())
	{
		const FSlateIcon CurrentIcon = Summary.Icon;
		ActionsSection.AddSubMenu(
			"ChangeSpaceIcon",
			LOCTEXT("ChangeSpaceIcon", "Change Icon"),
			LOCTEXT("ChangeSpaceIconToolTip", "Picks the icon this space is shown with."),
			FNewToolMenuDelegate::CreateLambda([WeakModel, Space, CurrentIcon](UToolMenu* SubMenu)
			{
				FillIconMenu(SubMenu, WeakModel, Space, CurrentIcon);
			}),
			FToolUIActionChoice(MakeSubMenuAction(WeakModel, Space, [](const FFeatureSpaceCapabilities& C) { return C.bCanChangeIcon; })),
			EUserInterfaceActionType::Button,
			false,
			CurrentIcon);
	}

	ActionsSection.AddMenuEntry(
		"SaveSpace",
		FText::Format(LOCTEXT("SaveSpace", "Save ({0})"), GetLocationDisplayName(Can.SaveLocation)),
		Space.Location == EFeatureSpaceLocation::BuiltIn
			? LOCTEXT("SaveBuiltInToolTip", "Keeps your customization of this space, in User.")
			: LOCTEXT("SaveSpaceToolTip", "Keeps your customization of this space."),
		FSlateIcon(AppStyle, "Icons.Save"),
		MakeAction(WeakModel, Space, [Space](FFeatureSpaceModel& M) { M.Save(Space); }, [](const FFeatureSpaceCapabilities& C) { return C.bCanSave; }));

	ActionsSection.AddMenuEntry(
		"SaveSpaceAs",
		LOCTEXT("SaveSpaceAs", "Save As..."),
		LOCTEXT("SaveSpaceAsToolTip", "Creates a new Feature Space based on this one."),
		FSlateIcon(AppStyle, "Icons.Duplicate"),
		MakeAction(WeakModel, Space, [WeakModel, Space](FFeatureSpaceModel&)
		{
			if (const TSharedPtr<FFeatureSpaceModel> Pinned = WeakModel.Pin())
			{
				OpenSaveAsDialog(Pinned.ToSharedRef(), Space);
			}
		}, [](const FFeatureSpaceCapabilities& C) { return C.bCanSaveAs; }));

	if (Can.bCanMoveAndCopy)
	{
		ActionsSection.AddSubMenu(
			"MoveSpace",
			LOCTEXT("MoveSpace", "Move To"),
			LOCTEXT("MoveSpaceToolTip", "Changes where this Feature Space is saved to."),
			FNewToolMenuDelegate::CreateLambda([WeakModel, Space](UToolMenu* SubMenu)
			{
				FillLocationMenu(SubMenu, WeakModel, Space, [Space](FFeatureSpaceModel& M, EFeatureSpaceLocation Location) { M.Move(Space, Location); }, true);
			}),
			FToolUIActionChoice(MakeSubMenuAction(WeakModel, Space, [](const FFeatureSpaceCapabilities& C) { return C.bCanMoveAndCopy; })),
			EUserInterfaceActionType::Button,
			false,
			FSlateIcon(AppStyle, "Icons.FolderClosed"));
	}

	// Revert and Reset: going back, apart from what keeps the space.
	FToolMenuSection& RevertSection = AddSeparatedSection(Menu, "SpaceRevert");

	RevertSection.AddMenuEntry(
		"RevertSpace",
		LOCTEXT("RevertSpace", "Revert Changes"),
		LOCTEXT("RevertSpaceToolTip", "Restores the Feature Space to its saved state."),
		FSlateIcon(AppStyle, "GenericCommands.Undo"),
		MakeAction(WeakModel, Space, [Space](FFeatureSpaceModel& M) { M.Revert(Space); }, [](const FFeatureSpaceCapabilities& C) { return C.bCanRevert; }));

	if (Can.bCanReset)
	{
		RevertSection.AddMenuEntry(
			"ResetSpace",
			FText::Format(LOCTEXT("ResetSpace", "Reset to {0}"), ResetToName),
			Summary.bCustomized
				? LOCTEXT("ResetCustomizationToolTip", "Returns this Feature Space to its default state.")
				: FText::Format(LOCTEXT("ResetSpaceToolTip", "Returns this Feature Space to the state of {0}."), ResetToName),
			FSlateIcon(AppStyle, "Icons.Refresh"),
			MakeAction(WeakModel, Space, [Space](FFeatureSpaceModel& M) { M.Reset(Space); }, [](const FFeatureSpaceCapabilities& C) { return C.bCanReset; }));
	}

	if (Can.bCanRenameAndDelete)
	{
		FToolMenuSection& DeleteSection = AddSeparatedSection(Menu, "SpaceDelete");
		DeleteSection.AddMenuEntry(
			"DeleteSpace",
			LOCTEXT("DeleteSpace", "Delete"),
			FText::Format(LOCTEXT("DeleteSpaceToolTip", "Deletes this space from {0}."), GetLocationDisplayName(Space.Location)),
			FSlateIcon(AppStyle, "Icons.Delete"),
			MakeAction(WeakModel, Space, [Space](FFeatureSpaceModel& M) { M.Delete(Space); }, [](const FFeatureSpaceCapabilities& C) { return C.bCanRenameAndDelete; }));
	}
}

TSharedRef<SWidget> MakeWidget(const TSharedRef<FFeatureSpaceModel>& Model)
{
	UToolMenus* ToolMenus = UToolMenus::Get();
	if (!ToolMenus)
	{
		return SNullWidget::NullWidget;
	}

	if (!ToolMenus->IsMenuRegistered(AllSpacesMenuName))
	{
		UToolMenu* Menu = ToolMenus->RegisterMenu(AllSpacesMenuName);
		Menu->AddDynamicSection("FeatureSpaces", FNewToolMenuDelegate::CreateLambda([](UToolMenu* InMenu)
		{
			const UFeatureSpaceMenuContext* Context = InMenu->FindContext<UFeatureSpaceMenuContext>();
			if (Context && Context->Model.IsValid())
			{
				FillSpaces(InMenu, Context->Model.ToSharedRef());
			}
		}));
	}

	UFeatureSpaceMenuContext* Context = NewObject<UFeatureSpaceMenuContext>();
	Context->Model = Model;
	return ToolMenus->GenerateWidget(AllSpacesMenuName, FToolMenuContext(Context));
}

void FillSegment(UToolMenu* Menu, const TSharedRef<FFeatureSpaceModel>& Model, const FFeatureSpaceRef& Space)
{
	using namespace Private;

	if (!Menu)
	{
		return;
	}

	const FWeakModel WeakModel = Model;
	const FFeatureSpaceSummary* Summary = Model->GetListedSpaces()->Get().FindByPredicate([&Space](const FFeatureSpaceSummary& Other) { return Other.Ref == Space; });
	if (!Summary)
	{
		return;
	}

	FToolMenuSection& PinSection = Menu->AddSection("SegmentPin");
	if (Summary->bPinned)
	{
		PinSection.AddMenuEntry(
			"UnpinSegment",
			LOCTEXT("UnpinSegment", "Unpin"),
			LOCTEXT("UnpinSegmentToolTip", "Stop keeping this space one click away"),
			FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Star.Outline"),
			MakeAction(WeakModel, Space, [Space](FFeatureSpaceModel& M) { M.Unpin(Space); }, [](const FFeatureSpaceCapabilities&) { return true; }));
	}
	else
	{
		PinSection.AddMenuEntry(
			"PinSegment",
			LOCTEXT("PinSegment", "Pin"),
			LOCTEXT("PinSegmentToolTip", "Keep this space one click away"),
			FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Star"),
			MakeAction(WeakModel, Space, [Space](FFeatureSpaceModel& M) { M.Pin(Space); }, [](const FFeatureSpaceCapabilities&) { return true; }));
	}

	FillSpaceActions(Menu, Model, Space);
}

TSharedRef<SWidget> MakeSegmentWidget(const TSharedRef<FFeatureSpaceModel>& Model, const FFeatureSpaceRef& Space)
{
	UToolMenus* ToolMenus = UToolMenus::Get();
	if (!ToolMenus)
	{
		return SNullWidget::NullWidget;
	}

	if (!ToolMenus->IsMenuRegistered(SpaceMenuName))
	{
		UToolMenu* Menu = ToolMenus->RegisterMenu(SpaceMenuName);
		Menu->AddDynamicSection("FeatureSpaceSegment", FNewToolMenuDelegate::CreateLambda([](UToolMenu* InMenu)
		{
			const UFeatureSpaceMenuContext* Context = InMenu->FindContext<UFeatureSpaceMenuContext>();
			if (Context && Context->Model.IsValid() && Context->Space.IsSet())
			{
				FillSegment(InMenu, Context->Model.ToSharedRef(), Context->Space);
			}
		}));
	}

	UFeatureSpaceMenuContext* Context = NewObject<UFeatureSpaceMenuContext>();
	Context->Model = Model;
	Context->Space = Space;
	return ToolMenus->GenerateWidget(SpaceMenuName, FToolMenuContext(Context));
}

}

// SFeatureSpaceSegmentBar

SFeatureSpaceSegmentBar::SFeatureSpaceSegmentBar()
	: Dropdown(SNullWidget::NullWidget)
	, Children(this)
{
}

SFeatureSpaceSegmentBar::~SFeatureSpaceSegmentBar() = default;

void SFeatureSpaceSegmentBar::Construct(const FArguments& InArgs)
{
	if (InArgs._Dropdown.IsValid())
	{
		Dropdown = InArgs._Dropdown.ToSharedRef();
	}
	Children.Add(Dropdown);
}

void SFeatureSpaceSegmentBar::SetSegments(TArray<FSegment> InSegments)
{
	Segments = MoveTemp(InSegments);

	Children.Reset();
	for (const FSegment& Segment : Segments)
	{
		Children.Add(Segment.Widget);
	}
	Children.Add(Dropdown);
}

void SFeatureSpaceSegmentBar::SetActiveSegment(int32 Index)
{
	for (int32 Each = 0; Each < Segments.Num(); ++Each)
	{
		Segments[Each].bActive = Each == Index;
	}
}

TBitArray<> SFeatureSpaceSegmentBar::GetShownSegments(TConstArrayView<FSegment> InSegments, float DropdownWidth, float Width, bool& bOutShowNames)
{
	// Less than a pixel over still fits: the widths are measured, so they aren't whole.
	constexpr float Tolerance = 0.5f;

	TBitArray<> Shown(true, InSegments.Num());
	float FullWidth = DropdownWidth;
	float CompactWidth = DropdownWidth;
	for (const FSegment& Segment : InSegments)
	{
		FullWidth += Segment.FullWidth;
		CompactWidth += Segment.CompactWidth;
	}

	bOutShowNames = FullWidth <= Width + Tolerance;
	if (bOutShowNames)
	{
		return Shown;
	}

	// Icons only, and segments left out from the right, but never the active one, until the rest fit.
	for (int32 Index = InSegments.Num() - 1; Index >= 0 && CompactWidth > Width + Tolerance; --Index)
	{
		if (!InSegments[Index].bActive)
		{
			Shown[Index] = false;
			CompactWidth -= InSegments[Index].CompactWidth;
		}
	}
	return Shown;
}

void SFeatureSpaceSegmentBar::OnArrangeChildren(const FGeometry& AllottedGeometry, FArrangedChildren& ArrangedChildren) const
{
	const FVector2f Size = AllottedGeometry.GetLocalSize();
	const float DropdownWidth = static_cast<float>(Dropdown->GetDesiredSize().X);

	bool bNames = true;
	const TBitArray<> Shown = GetShownSegments(Segments, DropdownWidth, Size.X, bNames);
	// The names follow when the segments are next drawn. They are clipped to their segments until then.
	bShowNames = bNames;

	float X = 0.0f;
	for (int32 Index = 0; Index < Segments.Num(); ++Index)
	{
		if (Shown[Index])
		{
			const float Width = (bNames ? Segments[Index].FullWidth : Segments[Index].CompactWidth);
			ArrangedChildren.AddWidget(AllottedGeometry.MakeChild(Segments[Index].Widget, FVector2f(X, 0.0f), FVector2f(Width, Size.Y)));
			X += Width;
		}
	}
	ArrangedChildren.AddWidget(AllottedGeometry.MakeChild(Dropdown, FVector2f(X, 0.0f), FVector2f(DropdownWidth, Size.Y)));
}

FVector2D SFeatureSpaceSegmentBar::ComputeDesiredSize(float LayoutScaleMultiplier) const
{
	// Wide enough for every name, so a host that sizes the picker to what it asks for shows them all.
	FVector2f BarSize = Dropdown->GetDesiredSize();
	for (const FSegment& Segment : Segments)
	{
		BarSize.X += Segment.FullWidth;
		BarSize.Y = FMath::Max(BarSize.Y, static_cast<float>(Segment.Widget->GetDesiredSize().Y));
	}
	return FVector2D(BarSize);
}

// SFeatureSpacePicker

void SFeatureSpacePicker::Construct(const FArguments& InArgs)
{
	using namespace UE::Signals;

	Model = InArgs._Model;

	PickerVisibility = ComputedLambda([Model = Model]() -> EVisibility
	{
		const TSharedPtr<FFeatureSpaceModel> Shown = Model.IsValid() ? Model->Get() : nullptr;
		return Shown.IsValid() && !Shown->GetListedSpaces()->Get().IsEmpty() ? EVisibility::Visible : EVisibility::Collapsed;
	});

	const FSegmentedControlStyle& Style = FAppStyle::Get().GetWidgetStyle<FSegmentedControlStyle>("SegmentedControl");

	// Always there, after the segments, and never made again, so a menu open from it stays open as the segments change.
	const TSharedRef<SWidget> Dropdown = SNew(SComboButton)
		.ComboButtonStyle(&FAppStyle::Get().GetWidgetStyle<FComboButtonStyle>("SimpleComboButton"))
		.HasDownArrow(true)
		.ToolTipText(LOCTEXT("AllSpacesTooltip", "See all Feature Spaces."))
		.OnGetMenuContent_Lambda([Model = Model]() -> TSharedRef<SWidget>
		{
			const TSharedPtr<FFeatureSpaceModel> Shown = Model.IsValid() ? Model->Get() : nullptr;
			return Shown.IsValid() ? SpaceMenu::MakeWidget(Shown.ToSharedRef()) : SNullWidget::NullWidget;
		})
		.ButtonContent()
		[
			SNullWidget::NullWidget
		];

	ChildSlot
	[
		SNew(SBorder)
		.BorderImage(&Style.BackgroundBrush)
		.Padding(Style.UniformPadding)
		[
			SAssignNew(SegmentBar, SFeatureSpaceSegmentBar)
			.Dropdown(Dropdown)
		]
	];

	SetVisibility(PickerVisibility->ToAttribute());
	UpdateSegments();

	// Before Slate measures the frame, not as the picker ticks, which is after: new segments, and the width they ask for, are
	// then measured with the frame, all the way up the picker's parents. Made as it ticks, they'd be drawn for a frame in
	// the space the old ones were given, which is too little for a longer name, so the bar would drop to icons for a frame.
	PreTickHandle = FSlateApplication::Get().OnPreTick().AddSPLambda(this, [this](float) { UpdateSegments(); });
}

SFeatureSpacePicker::~SFeatureSpacePicker()
{
	if (PreTickHandle.IsValid() && FSlateApplication::IsInitialized())
	{
		FSlateApplication::Get().OnPreTick().Remove(PreTickHandle);
	}
}

TSharedPtr<FFeatureSpaceModel> SFeatureSpacePicker::GetShownModel() const
{
	return Model.IsValid() ? Model->Get() : nullptr;
}

void SFeatureSpacePicker::UpdateSegments()
{
	// The segments are computed signals, only computed again after what they read changed, so this is cheap when nothing did.
	const TSharedPtr<FFeatureSpaceModel> Shown = GetShownModel();
	TArray<FFeatureSpaceSummary> Segments = Shown.IsValid() ? Shown->GetSegmentSpaces()->Get() : TArray<FFeatureSpaceSummary>();
	const FFeatureSpaceRef Active = Shown.IsValid() ? Shown->GetActiveSpace()->Get() : FFeatureSpaceRef();
	if (bBuilt && BuiltModel.Pin() == Shown && BuiltSegments == Segments && BuiltActive == Active)
	{
		return;
	}

	// What the segments show leaves out what can be done to their spaces, which the menus read as they open. When only
	// that, or which is active, changed, the segments stay: making them again would reset their hover for
	// nothing.
	const auto ShowsTheSame = [](const TArray<FFeatureSpaceSummary>& A, const TArray<FFeatureSpaceSummary>& B)
	{
		if (A.Num() != B.Num())
		{
			return false;
		}
		for (int32 Index = 0; Index < A.Num(); ++Index)
		{
			FFeatureSpaceSummary Each = B[Index];
			Each.Capabilities = A[Index].Capabilities;
			if (!(A[Index] == Each))
			{
				return false;
			}
		}
		return true;
	};
	if (bBuilt && BuiltModel.Pin() == Shown && ShowsTheSame(BuiltSegments, Segments))
	{
		if (BuiltActive != Active)
		{
			SegmentBar->SetActiveSegment(Segments.IndexOfByPredicate([&Active](const FFeatureSpaceSummary& Each) { return Each.Ref == Active; }));
		}
		BuiltSegments = MoveTemp(Segments);
		BuiltActive = Active;
		return;
	}

	const FCheckBoxStyle& ControlStyle = FAppStyle::Get().GetWidgetStyle<FSegmentedControlStyle>("SegmentedControl").ControlStyle;
	const FSlateFontInfo Font = FAppStyle::Get().GetWidgetStyle<FTextBlockStyle>("NormalText").Font;
	const TSharedRef<FSlateFontMeasure> FontMeasure = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();

	TArray<SFeatureSpaceSegmentBar::FSegment> BarSegments;
	for (const FFeatureSpaceSummary& Space : Segments)
	{
		const bool bActive = Space.Ref == Active;
		const FText Label = Space.bModified ? SpaceMenu::MakeModifiedLabel(Space.DisplayName) : Space.DisplayName;

		// A pixel to spare, so the measured name isn't cut off by rounding.
		const float CompactWidth = static_cast<float>(ControlStyle.Padding.GetTotalSpaceAlong<Orient_Horizontal>()) + SegmentIconSize;
		const float NameWidth = static_cast<float>(FontMeasure->Measure(Label, Font).X) + 1.0f;
		BarSegments.Add(SFeatureSpaceSegmentBar::FSegment
		{
			.Widget = MakeSegment(Space, Label),
			.CompactWidth = CompactWidth,
			.FullWidth = CompactWidth + SegmentNameGap + NameWidth,
			.bActive = bActive,
		});
	}
	SegmentBar->SetSegments(MoveTemp(BarSegments));

	BuiltModel = Shown;
	BuiltSegments = MoveTemp(Segments);
	BuiltActive = Active;
	bBuilt = true;
}

TSharedRef<SWidget> SFeatureSpacePicker::MakePinnedBadge(bool bPinned)
{
	if (!bPinned)
	{
		return SNullWidget::NullWidget;
	}

	// A small star on the icon's top-right corner, nudged past it so it covers less of the icon. It takes the segment's
	// foreground, as the icon does, so it brightens with it when the segment is hovered or selected.
	return SNew(SBox)
		.Visibility(EVisibility::HitTestInvisible)
		.RenderTransform(FSlateRenderTransform(FVector2f(PinnedBadgeOffset, -PinnedBadgeOffset)))
		.WidthOverride(PinnedBadgeSize)
		.HeightOverride(PinnedBadgeSize)
		[
			SNew(SImage)
			.Image(FAppStyle::Get().GetBrush("Icons.Star"))
			.ColorAndOpacity(FSlateColor::UseForeground())
		];
}

TSharedRef<SWidget> SFeatureSpacePicker::MakeSegment(const FFeatureSpaceSummary& Space, const FText& Label)
{
	const FCheckBoxStyle& ControlStyle = FAppStyle::Get().GetWidgetStyle<FSegmentedControlStyle>("SegmentedControl").ControlStyle;
	const FFeatureSpaceRef Ref = Space.Ref;
	const TWeakPtr<FFeatureSpaceModel> WeakModel = GetShownModel();
	const TWeakPtr<SFeatureSpaceSegmentBar> WeakBar = SegmentBar;

	const TSharedRef<SWidget> Segment = SNew(SBorder)
		.BorderImage(FStyleDefaults::GetNoBrush())
		.Padding(0.0f)
		.OnMouseButtonUp_Lambda([this, Ref](const FGeometry&, const FPointerEvent& MouseEvent)
		{
			if (MouseEvent.GetEffectingButton() != EKeys::RightMouseButton)
			{
				return FReply::Unhandled();
			}
			FSlateApplication::Get().PushMenu(
				AsShared(),
				FWidgetPath(),
				MakeSegmentContextMenu(Ref),
				MouseEvent.GetScreenSpacePosition(),
				FPopupTransitionEffect(FPopupTransitionEffect::ContextMenu));
			return FReply::Handled();
		})
		[
			SNew(SCheckBox)
			.Style(&ControlStyle)
			.Clipping(EWidgetClipping::ClipToBounds)
			.ToolTipText(SpaceMenu::MakeSpaceToolTip(Space))
			.IsChecked_Lambda([WeakModel, Ref]()
			{
				const TSharedPtr<FFeatureSpaceModel> Pinned = WeakModel.Pin();
				return Pinned && Pinned->GetActiveSpace()->Get() == Ref ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
			})
			.OnCheckStateChanged_Lambda([WeakModel, Ref](ECheckBoxState)
			{
				// Clicking the active segment leaves it checked: it stays the active space.
				if (const TSharedPtr<FFeatureSpaceModel> Pinned = WeakModel.Pin())
				{
					Pinned->Select(Ref);
				}
			})
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					SNew(SBox)
					.WidthOverride(SegmentIconSize)
					.HeightOverride(SegmentIconSize)
					[
						SNew(SOverlay)
						+ SOverlay::Slot()
						[
							SNew(SImage)
							.Image(Space.Icon.GetIcon())
							.ColorAndOpacity(FSlateColor::UseForeground())
						]
						+ SOverlay::Slot()
						.HAlign(HAlign_Right)
						.VAlign(VAlign_Top)
						[
							MakePinnedBadge(Space.bPinned)
						]
					]
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(SegmentNameGap, 0.0f, 0.0f, 0.0f)
				[
					SNew(STextBlock)
					.Text(Label)
					.Visibility_Lambda([WeakBar]()
					{
						const TSharedPtr<SFeatureSpaceSegmentBar> Bar = WeakBar.Pin();
						return !Bar || Bar->ShowsNames() ? EVisibility::Visible : EVisibility::Collapsed;
					})
				]
			]
		];

	return Segment;
}

TSharedRef<SWidget> SFeatureSpacePicker::MakeSegmentContextMenu(const FFeatureSpaceRef& Space)
{
	const TSharedPtr<FFeatureSpaceModel> Shown = GetShownModel();
	if (!Shown.IsValid())
	{
		return SNullWidget::NullWidget;
	}

	return SpaceMenu::MakeSegmentWidget(Shown.ToSharedRef(), Space);
}

}

#undef LOCTEXT_NAMESPACE
