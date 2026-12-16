// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UI/OnlineDocLabelWidget.h"

#include "Columns/SlateDelegateColumns.h"
#include "Containers/StringFwd.h"
#include "Elements/Columns/TypedElementCompatibilityColumns.h"
#include "Elements/Columns/TypedElementMiscColumns.h"
#include "Elements/Framework/TypedElementAttributeBinding.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "OnlineDocColumns.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Layout/SSpacer.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "OnlineDocUniversalSearchModule"

//
// UOnlineDocLabelWidgetFactory
//

void UOnlineDocLabelWidgetFactory::RegisterWidgetConstructors(
	UE::Editor::DataStorage::ICoreProvider& DataStorage,
	UE::Editor::DataStorage::IUiProvider& DataStorageUi) const
{
	using namespace UE::Editor::DataStorage::Queries;

	DataStorageUi.RegisterWidgetFactory<FOnlineDocLabelWidgetConstructor>(
		DataStorageUi.FindPurpose(IUiProvider::FPurposeInfo("UniversalSearch", "SearchResult", "Label").GeneratePurposeID()),
		TColumn<FOnlineDocLinkColumn>() && TColumn<FOnlineDocTag>());
}




//
// FOnlineDocLabelWidgetConstructor
//

FOnlineDocLabelWidgetConstructor::FOnlineDocLabelWidgetConstructor()
	: Super(StaticStruct())
{
}

TSharedPtr<SWidget> FOnlineDocLabelWidgetConstructor::CreateWidget(
	UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi,
	UE::Editor::DataStorage::RowHandle DataRow,
	UE::Editor::DataStorage::RowHandle WidgetRow,
	const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	using namespace UE::Editor::DataStorage;
	
	FAttributeBinder Binder(DataRow, DataStorage);
	return SNew(SVerticalBox)
		+SVerticalBox::Slot()
			.AutoHeight()
		[
			SNew(STextBlock)
				.Text(Binder.BindText(&FOnlineDocLinkColumn::Title))
				.ToolTipText(Binder.BindText(&FOnlineDocLinkColumn::Title))
				.Font(FAppStyle::Get().GetFontStyle("Font.Large.Bold"))
		]
		+SVerticalBox::Slot()
			.AutoHeight()
		[
			SNew(SHorizontalBox)
				+SHorizontalBox::Slot()
					.AutoWidth()
				[
					SNew(SSpacer)
						.Size(FVector2D(8.0f, 0.0f))
				]
				+SHorizontalBox::Slot()
					.FillWidth(1.0f)
				[
					// One line, as every result row in the palette is one height; the tooltip shows all of it.
					SNew(STextBlock)
						.Text(Binder.BindText(&FOnlineDocLinkColumn::Excerpt))
						.ToolTipText(Binder.BindText(&FOnlineDocLinkColumn::Excerpt))
						.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
				]
		];
}

TConstArrayView<const UScriptStruct*> FOnlineDocLabelWidgetConstructor::GetAdditionalColumnsList() const
{
	using namespace UE::Editor::DataStorage;
	static TTypedElementColumnTypeList<FOnlineDocLabelWidgetTag, FWidgetContextMenuColumn, FWidgetDoubleClickedColumn> Columns;
	return Columns;
}

bool FOnlineDocLabelWidgetConstructor::FinalizeWidget(UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi,
	UE::Editor::DataStorage::RowHandle Row, const TSharedPtr<SWidget>& Widget)
{
	if (FTypedElementRowReferenceColumn* DataRowColumn = DataStorage->GetColumn<FTypedElementRowReferenceColumn>(Row))
	{
		DataStorage->AddColumn(Row, FWidgetContextMenuColumn
			{
				.OnContextMenuOpening = MakeShared<FOnContextMenuOpening>(FOnContextMenuOpening::CreateLambda(
					[DataStorage, DataRow = DataRowColumn->Row]()
					{
						const bool bShouldCloseWindowAfterMenuSelection = true;
						FMenuBuilder MenuBuilder(bShouldCloseWindowAfterMenuSelection, nullptr);

						MenuBuilder.AddMenuEntry(
							LOCTEXT("OpenInBrowser", "Open in Browser"),
							LOCTEXT("OpenInBrowserTooltip", "Opens the OnlineDoc page in an external web browser."),
							FSlateIcon(),
							FExecuteAction::CreateLambda([DataStorage, DataRow]()
								{
									LaunchUrl(DataStorage, DataRow);
								}));
						return MenuBuilder.MakeWidget();
					}))
			});

		DataStorage->AddColumn(Row, FWidgetDoubleClickedColumn
			{
				.OnMouseButtonDoubleClick = MakeShared<FWidgetDoubleClickedColumn::FOnMouseButtonDoubleClick>(FWidgetDoubleClickedColumn::FOnMouseButtonDoubleClick::CreateLambda(
					[DataStorage, DataRow = DataRowColumn->Row](FTedsRowHandle UiRow)
					{
						LaunchUrl(DataStorage, DataRow);
					}))
			});
	}
	return true;
}

void FOnlineDocLabelWidgetConstructor::LaunchUrl(UE::Editor::DataStorage::ICoreProvider* DataStorage, UE::Editor::DataStorage::RowHandle DataRow)
{
	if (FOnlineDocLinkColumn* OnlineDocLink = DataStorage->GetColumn<FOnlineDocLinkColumn>(DataRow);
		OnlineDocLink && !OnlineDocLink->Url.IsEmpty())
	{
		FPlatformProcess::LaunchURL(*OnlineDocLink->Url, nullptr, nullptr);
	}
};

#undef LOCTEXT_NAMESPACE
