// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Widgets/SGaussianSplatImportDialog.h"
#include "GaussianSplatImportOptions.h"
#include "GaussianSplatImportValidation.h"

#include "IDetailsView.h"
#include "InputCoreTypes.h"
#include "Modules/ModuleManager.h"
#include "PropertyEditorModule.h"
#include "UObject/Package.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SSplitter.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/SHeaderRow.h"
#include "Widgets/Views/STableRow.h"

#define LOCTEXT_NAMESPACE "SGaussianSplatImportDialog"

namespace UE::GaussianSplatImportDialog::Private
{
	const FName FileColumnName(TEXT("File"));
	const FName NumSplatsColumnName(TEXT("NumSplats"));
}

class SGaussianSplatImportDialog::SImportItemRow : public SMultiColumnTableRow<FImportItemPtr>
{
public:
	SLATE_BEGIN_ARGS(SImportItemRow) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs, const TSharedRef<STableViewBase>& OwnerTable, FImportItemPtr InItem)
	{
		Item = InItem;
		SMultiColumnTableRow<FImportItemPtr>::Construct(FSuperRowType::FArguments(), OwnerTable);
	}

	virtual TSharedRef<SWidget> GenerateWidgetForColumn(const FName& ColumnName) override
	{
		if (ColumnName == UE::GaussianSplatImportDialog::Private::FileColumnName)
		{
			return
				SNew(SBox)
				.Padding(FMargin(4.0f, 0.0f, 0.0f, 0.0f))
				[
					SNew(STextBlock)
					.Text(FText::FromString(Item->Filename))
					.ToolTipText(FText::FromString(Item->Filename))
				];
		}
		if (ColumnName == UE::GaussianSplatImportDialog::Private::NumSplatsColumnName)
		{
			return
				SNew(SBox)
				.Padding(FMargin(4.0f, 0.0f, 0.0f, 0.0f))
				[
					SNew(STextBlock)
					.Text(Item->NumSplats.IsSet() ? FText::AsNumber(Item->NumSplats.GetValue()) : INVTEXT("-"))
				];
		}
		return SNullWidget::NullWidget;
	}

private:
	FImportItemPtr Item;
};

void SGaussianSplatImportDialog::Construct(const FArguments& InArgs)
{
	ParentWindow = InArgs._ParentWindow;

	Items.Reserve(InArgs._Filenames.Num());
	for (const FString& Filename : InArgs._Filenames)
	{
		FImportItemPtr Item = MakeShared<FImportItem>();
		Item->Filename = Filename;
		Item->Options.Reset(NewObject<UGaussianSplatImportOptions>(GetTransientPackage()));
		Item->NumSplats = GaussianSplat::ReadSplatCount(Filename);
		Items.Add(MoveTemp(Item));
	}

	FPropertyEditorModule& PropertyEditorModule = FModuleManager::GetModuleChecked<FPropertyEditorModule>("PropertyEditor");

	FDetailsViewArgs DetailsViewArgs;
	DetailsViewArgs.bAllowSearch = false;
	DetailsViewArgs.NameAreaSettings = FDetailsViewArgs::HideNameArea;
	DetailsView = PropertyEditorModule.CreateDetailView(DetailsViewArgs);

	ChildSlot
	.Padding(4.0f)
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot()
		.FillHeight(1.0f)
		[
			SNew(SSplitter)
			.Orientation(Orient_Vertical)
			+ SSplitter::Slot()
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot()
				.FillHeight(1.0f)
				[
					SAssignNew(ListView, SListView<FImportItemPtr>)
					.ListItemsSource(&Items)
					.SelectionMode(ESelectionMode::Multi)
					.OnGenerateRow(this, &SGaussianSplatImportDialog::OnGenerateRow)
					.OnSelectionChanged(this, &SGaussianSplatImportDialog::OnSelectionChanged)
					.HeaderRow
					(
						SNew(SHeaderRow)
						+ SHeaderRow::Column(UE::GaussianSplatImportDialog::Private::FileColumnName)
						.DefaultLabel(LOCTEXT("FileColumn", "File"))
						.FillWidth(0.8f)
						+ SHeaderRow::Column(UE::GaussianSplatImportDialog::Private::NumSplatsColumnName)
						.DefaultLabel(LOCTEXT("NumSplatsColumn", "Num Splats"))
						.FillWidth(0.2f)
					)
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(SBorder)
					.BorderImage(FAppStyle::Get().GetBrush("Brushes.Header"))
					.VAlign(VAlign_Center)
					.HAlign(HAlign_Left)
					[
						SNew(STextBlock)
						.Text(this, &SGaussianSplatImportDialog::GetFooterText)
					]
				]
			]
			+ SSplitter::Slot()
			.SizeRule(SSplitter::SizeToContent)
			.Resizable(true)
			.OnSlotResized(this, &SGaussianSplatImportDialog::OnDetailsSlotResized)
			[
				SNew(SBox)
				.HeightOverride(this, &SGaussianSplatImportDialog::GetDetailsHeightOverride)
				[
					DetailsView.ToSharedRef()
				]
			]
		]
		+ SVerticalBox::Slot()
		.AutoHeight()
		.HAlign(HAlign_Right)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.Padding(5.0f, 0.0f)
			[
				SNew(SButton)
				.Text(LOCTEXT("ImportButton", "Import"))
				.IsEnabled(!Items.IsEmpty())
				.OnClicked(this, &SGaussianSplatImportDialog::OnImportClicked)
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.Padding(5.0f, 0.0f)
			[
				SNew(SButton)
				.Text(LOCTEXT("CancelButton", "Cancel"))
				.OnClicked(this, &SGaussianSplatImportDialog::OnCancelClicked)
			]
		]
	];

	ListView->SetItemSelection(Items, true);
}

bool SGaussianSplatImportDialog::ShouldImport() const
{
	return bShouldImport;
}

TMap<FString, TObjectPtr<UGaussianSplatImportOptions>> SGaussianSplatImportDialog::GetImportOptions() const
{
	TMap<FString, TObjectPtr<UGaussianSplatImportOptions>> ImportOptions;
	ImportOptions.Reserve(Items.Num());
	for (const FImportItemPtr& Item : Items)
	{
		ImportOptions.Add(Item->Filename, Item->Options.Get());
	}
	return ImportOptions;
}

FReply SGaussianSplatImportDialog::OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
{
	if (InKeyEvent.GetKey() == EKeys::Escape)
	{
		return OnCancelClicked();
	}
	return SCompoundWidget::OnKeyDown(MyGeometry, InKeyEvent);
}

TSharedRef<ITableRow> SGaussianSplatImportDialog::OnGenerateRow(FImportItemPtr Item, const TSharedRef<STableViewBase>& OwnerTable)
{
	return SNew(SImportItemRow, OwnerTable, Item);
}

void SGaussianSplatImportDialog::OnSelectionChanged(FImportItemPtr Item, ESelectInfo::Type SelectInfo)
{
	TArray<UObject*> SelectedOptions;
	for (const FImportItemPtr& SelectedItem : ListView->GetSelectedItems())
	{
		SelectedOptions.Add(SelectedItem->Options.Get());
	}
	DetailsView->SetObjects(SelectedOptions);
}

FReply SGaussianSplatImportDialog::OnImportClicked()
{
	bShouldImport = true;
	CloseWindow();
	return FReply::Handled();
}

FReply SGaussianSplatImportDialog::OnCancelClicked()
{
	bShouldImport = false;
	CloseWindow();
	return FReply::Handled();
}

void SGaussianSplatImportDialog::CloseWindow()
{
	if (TSharedPtr<SWindow> Window = ParentWindow.Pin())
	{
		Window->RequestDestroyWindow();
	}
}

FOptionalSize SGaussianSplatImportDialog::GetDetailsHeightOverride() const
{
	return DetailsHeight.IsSet() ? FOptionalSize(DetailsHeight.GetValue()) : FOptionalSize();
}

void SGaussianSplatImportDialog::OnDetailsSlotResized(float NewHeight)
{
	DetailsHeight = NewHeight;
}

FText SGaussianSplatImportDialog::GetFooterText() const
{
	return FText::Format(LOCTEXT("FooterText", "{0} {0}|plural(one=File,other=Files) ({1} Selected)"), Items.Num(), ListView->GetNumItemsSelected());
}

#undef LOCTEXT_NAMESPACE