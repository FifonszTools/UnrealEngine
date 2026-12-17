// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SDNA3ImportDialog.h"

#include "DNA3Asset.h"
#include "DNA3CoordinateSystem.h"
#include "DNA3DetailRows.h"
#include "DNA3ImportDialogModel.h"
#include "SDNA3CoordinateSystem.h"

#include "Containers/ArrayView.h"
#include "Framework/Application/SlateApplication.h"
#include "Interfaces/IMainFrameModule.h"
#include "Layout/Margin.h"
#include "Modules/ModuleManager.h"
#include "Layout/Visibility.h"
#include "Misc/Paths.h"
#include "Styling/AppStyle.h"
#include "Styling/CheckBoxState.h"
#include "Styling/SlateColor.h"
#include "Styling/StyleColors.h"
#include "Types/SlateEnums.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SUniformGridPanel.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "SDNA3ImportDialog"

const FName SDNA3ImportDialog::CompositionTickTag(TEXT("DNA3ImportDialog.CompositionTick"));
const FName SDNA3ImportDialog::AssetTickTag(TEXT("DNA3ImportDialog.AssetTick"));
const FName SDNA3ImportDialog::FragmentTickTag(TEXT("DNA3ImportDialog.FragmentTick"));
const FName SDNA3ImportDialog::RefusalTag(TEXT("DNA3ImportDialog.Refusal"));
const FName SDNA3ImportDialog::ImportTag(TEXT("DNA3ImportDialog.Import"));
const FName SDNA3ImportDialog::CancelTag(TEXT("DNA3ImportDialog.Cancel"));

namespace UE::DNA3Editor::Private
{
	static FText NameOrUnnamed(const FString& Name)
	{
		return Name.IsEmpty() ? LOCTEXT("Unnamed", "(unnamed)") : FText::FromString(Name);
	}
}

void SDNA3ImportDialog::Construct(const FArguments& InArgs)
{
	using namespace UE::DNA3Editor;
	using namespace UE::DNA3Editor::Private;

	Model = InArgs._Model;
	Window = InArgs._Window;
	check(Model != nullptr);
	FDNA3ImportDialogModel* Shown = Model;

	// The model's word on the choices, asked again whenever a tick changes what they are validated over.
	const TSharedRef<SDNA3CoordinateSystem> SystemChoices = SAssignNew(System, SDNA3CoordinateSystem)
		.System_Lambda([Shown]() { return FDNA3CoordinateSystemHeld{Shown->GetCoordinateSystem()}; })
		.OnApply_Lambda([Shown](const FDNA3CoordinateSystem& Applied) { Shown->SetCoordinateSystem(Applied); })
		.OnValidate_Lambda([Shown](const FDNA3CoordinateSystem& Chosen)
		{
			const FDNA3CoordinateSystemValidation Validation = Shown->ValidateCoordinateSystem(Chosen);
			return FDNA3CoordinateSystemVerdict{FDNA3ImportDialogModel::GetCoordinateSystemRefusal(Validation.Status), FText::FromString(Validation.RotationSequence)};
		})
		.ResetSystem(Model->GetCoordinateSystem());

	// Each section a details view's category and its rows; the listing takes the height the others leave.
	ChildSlot
	[
		SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
		.Padding(12.0f)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight()
			[
				MakeDetailCategory(LOCTEXT("File", "File"))
			]
			+ SVerticalBox::Slot().AutoHeight()
			[
				MakeDetailRow(SNew(STextBlock)
					.Text(FText::FromString(FPaths::GetCleanFilename(Model->GetSource().Filename)))
					.ToolTipText(FText::FromString(Model->GetSource().Filename)), 0.0f)
			]
			+ SVerticalBox::Slot().AutoHeight()
			[
				MakeDetailCategory(LOCTEXT("Validation", "Validation"))
			]
			+ SVerticalBox::Slot().AutoHeight()
			[
				MakeValidationSummary()
			]
			+ SVerticalBox::Slot().AutoHeight()
			[
				MakeDetailCategory(LOCTEXT("Listing", "Compositions, Assets and Fragments"))
			]
			+ SVerticalBox::Slot().FillHeight(1.0f)
			[
				SNew(SBorder)
				.BorderImage(FAppStyle::Get().GetBrush("DetailsView.CategoryMiddle"))
				.BorderBackgroundColor(FStyleColors::Panel)
				.Padding(0.0f)
				[
					MakeListing()
				]
			]
			+ SVerticalBox::Slot().AutoHeight()
			[
				MakeDetailCategory(LOCTEXT("System", "Coordinate System"))
			]
			+ SVerticalBox::Slot().AutoHeight()
			[
				SystemChoices
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 10.0f, 0.0f, 10.0f)
			[
				SNew(STextBlock)
				.Tag(RefusalTag)
				.AutoWrapText(true)
				.ColorAndOpacity(FStyleColors::Error)
				.Text(this, &SDNA3ImportDialog::GetRefusal)
				.Visibility_Lambda([this]() { return GetRefusal().IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible; })
			]
			+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Right)
			[
				SNew(SUniformGridPanel)
				.SlotPadding(FMargin(4.0f, 0.0f))
				+ SUniformGridPanel::Slot(0, 0)
				[
					SNew(SButton)
					.Tag(ImportTag)
					.HAlign(HAlign_Center)
					.Text(LOCTEXT("Import", "Import"))
					.IsEnabled_Lambda([this]() { return GetRefusal().IsEmpty(); })
					.OnClicked(this, &SDNA3ImportDialog::Close, EClosing::Import)
				]
				+ SUniformGridPanel::Slot(1, 0)
				[
					SNew(SButton)
					.Tag(CancelTag)
					.HAlign(HAlign_Center)
					.Text(LOCTEXT("Cancel", "Cancel"))
					.OnClicked(this, &SDNA3ImportDialog::Close, EClosing::Cancel)
				]
			]
		]
	];
}

bool SDNA3ImportDialog::WasConfirmed() const
{
	return bConfirmed;
}

bool SDNA3ImportDialog::ShowModal(FDNA3ImportDialogModel& Model)
{
	const TSharedRef<SWindow> ModalWindow = SNew(SWindow)
		.Title(LOCTEXT("Title", "DNA3 Import Options"))
		.SizingRule(ESizingRule::UserSized)
		.ClientSize(FVector2f(640.0f, 760.0f))
		.MinWidth(520.0f)
		.MinHeight(560.0f)
		.SupportsMinimize(false)
		.SupportsMaximize(false);
	TSharedPtr<SDNA3ImportDialog> Dialog;
	ModalWindow->SetContent(SAssignNew(Dialog, SDNA3ImportDialog).Model(&Model).Window(ModalWindow));
	// The editor's main frame owns an import dialog, as it owns the engine's importers' own.
	const TSharedPtr<SWindow> ParentWindow = FModuleManager::Get().IsModuleLoaded("MainFrame") ? FModuleManager::LoadModuleChecked<IMainFrameModule>("MainFrame").GetParentWindow() : nullptr;
	FSlateApplication::Get().AddModalWindow(ModalWindow, ParentWindow, false);
	return Dialog->WasConfirmed();
}

TSharedRef<SWidget> SDNA3ImportDialog::MakeValidationSummary() const
{
	const FDNA3ImportSource& Source = Model->GetSource();
	using namespace UE::DNA3Editor;

	const TSharedRef<SVerticalBox> Summary = SNew(SVerticalBox);
	Summary->AddSlot().AutoHeight()
	[
		MakeDetailRow(SNew(STextBlock)
			.AutoWrapText(true)
			.ColorAndOpacity(Source.Image.IsValid() ? FSlateColor::UseForeground() : FSlateColor(FStyleColors::Error))
			.Text(Source.Image.IsValid()
				? LOCTEXT("Passed", "Passed the load and structural gates: the semantic validation judges each asset as it is imported")
				: LOCTEXT("Unreadable", "Refused, the file cannot be imported or listed")), 0.0f)
	];
	return Summary;
}

TSharedRef<SWidget> SDNA3ImportDialog::MakeListing()
{
	using namespace UE::DNA3Editor;
	using namespace UE::DNA3Editor::Private;

	FDNA3ImportDialogModel* Shown = Model;
	const TSharedRef<SScrollBox> Listing = SNew(SScrollBox);
	const TConstArrayView<FDNA3ImportDialogComposition> Compositions = Model->GetCompositions();
	for (int32 CompositionIndex = 0; CompositionIndex < Compositions.Num(); ++CompositionIndex)
	{
		const FDNA3ImportDialogComposition& Composition = Compositions[CompositionIndex];
		FString AssetIds;
		for (const uint32 AssetId : Composition.AssetIds)
		{
			AssetIds += FString::Printf(TEXT("%s%u"), AssetIds.IsEmpty() ? TEXT("") : TEXT(", "), AssetId);
		}
		const FText Row = FText::Format(LOCTEXT("CompositionRow", "Composition of asset {0}: {1}   every fragment of {2}|plural(one=asset,other=assets) {3}, as one asset"),
			FText::AsNumber(Composition.Id.assetId(), &FNumberFormattingOptions::DefaultNoGrouping()), NameOrUnnamed(Composition.Name),
			FText::AsNumber(Composition.AssetIds.Num()), FText::FromString(AssetIds));
		Listing->AddSlot()
		[
			MakeDetailRow(SNew(SCheckBox)
			.Tag(CompositionTickTag)
			.CheckBoxContentUsesAutoWidth(false)
			.IsChecked_Lambda([Shown, CompositionIndex]() { return Shown->GetCompositions()[CompositionIndex].bSelected ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
			.OnCheckStateChanged_Lambda([this, CompositionIndex](ECheckBoxState State)
			{
				Model->SetCompositionSelected(CompositionIndex, State == ECheckBoxState::Checked);
				System->Revalidate();
			})
			[
				SNew(STextBlock)
				.AutoWrapText(true)
				.Text(Row)
				.ToolTipText(Row)
			], 0.0f)
		];
	}
	const TConstArrayView<FDNA3ImportDialogAsset> Assets = Model->GetAssets();
	for (int32 AssetIndex = 0; AssetIndex < Assets.Num(); ++AssetIndex)
	{
		const FDNA3ImportDialogAsset& Asset = Assets[AssetIndex];
		const FText Row = FText::Format(LOCTEXT("AssetRow", "Asset {0}: {1}   (database {2}: {3})"),
			FText::AsNumber(Asset.AssetId, &FNumberFormattingOptions::DefaultNoGrouping()), NameOrUnnamed(Asset.Name),
			FText::AsNumber(Asset.DatabaseId, &FNumberFormattingOptions::DefaultNoGrouping()), NameOrUnnamed(Asset.DatabaseName));
		Listing->AddSlot()
		[
			MakeDetailRow(SNew(SCheckBox)
			.Tag(AssetTickTag)
			.CheckBoxContentUsesAutoWidth(false)
			.IsChecked_Lambda([Shown, AssetIndex]()
			{
				const int32 Num = Shown->GetNumSelectedFragments(AssetIndex);
				return Num == 0 ? ECheckBoxState::Unchecked : Num == Shown->GetAssets()[AssetIndex].Fragments.Num() ? ECheckBoxState::Checked : ECheckBoxState::Undetermined;
			})
			.OnCheckStateChanged_Lambda([this, AssetIndex](ECheckBoxState State)
			{
				Model->SetAssetSelected(AssetIndex, State == ECheckBoxState::Checked);
				System->Revalidate();
			})
			[
				SNew(STextBlock)
				.AutoWrapText(true)
				.Text(Row)
				.ToolTipText(Row)
			], 0.0f)
		];
		for (int32 FragmentIndex = 0; FragmentIndex < Asset.Fragments.Num(); ++FragmentIndex)
		{
			const FDNA3ImportDialogFragment& Fragment = Asset.Fragments[FragmentIndex];
			FString ObjectTypes;
			for (const FDNA3ImportDialogObjectType& ObjectType : Fragment.ObjectTypes)
			{
				ObjectTypes += FString::Printf(TEXT("%s%s %d"), ObjectTypes.IsEmpty() ? TEXT("") : TEXT(", "), ObjectType.Label, ObjectType.Num);
			}
			const FText FragmentRow = FText::Format(LOCTEXT("FragmentRow", "Fragment {0}: {1}   {2} {2}|plural(one=LOD,other=LODs)   {3}"),
				FText::AsNumber(Fragment.FragmentId, &FNumberFormattingOptions::DefaultNoGrouping()), NameOrUnnamed(Fragment.Name),
				FText::AsNumber(Fragment.NumLODs), ObjectTypes.IsEmpty() ? LOCTEXT("NoObjects", "no objects") : FText::FromString(ObjectTypes));
			Listing->AddSlot()
			[
				MakeDetailRow(SNew(SCheckBox)
				.Tag(FragmentTickTag)
				.CheckBoxContentUsesAutoWidth(false)
				.IsChecked_Lambda([Shown, AssetIndex, FragmentIndex]() { return Shown->GetAssets()[AssetIndex].Fragments[FragmentIndex].bSelected ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([this, AssetIndex, FragmentIndex](ECheckBoxState State)
				{
					Model->SetFragmentSelected(AssetIndex, FragmentIndex, State == ECheckBoxState::Checked);
					System->Revalidate();
				})
				[
					SNew(STextBlock)
					.AutoWrapText(true)
					.Text(FragmentRow)
					.ToolTipText(FragmentRow)
				], 20.0f)
			];
		}
	}
	return Listing;
}

FText SDNA3ImportDialog::GetRefusal() const
{
	const bool bPending = System->HasPendingChanges();
	if (!Model->CanImport() && !(bPending && Model->IsRefusedForTheCoordinateSystem()))
	{
		return Model->GetRefusal();
	}
	return bPending ? LOCTEXT("PendingChanges", "The coordinate system has changes that are not applied: apply or reset them.") : FText::GetEmpty();
}

FReply SDNA3ImportDialog::Close(EClosing Closing)
{
	bConfirmed = Closing == EClosing::Import && GetRefusal().IsEmpty();
	if (const TSharedPtr<SWindow> Shown = Window.Pin())
	{
		Shown->RequestDestroyWindow();
	}
	return FReply::Handled();
}

#undef LOCTEXT_NAMESPACE
