// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UI/TedsAssetLabelWidget.h"

#include "Compatibility/SceneOutlinerTedsBridge.h"
#include "Columns/SlateDelegateColumns.h"
#include "Containers/StringFwd.h"
#include "Elements/Columns/TypedElementCompatibilityColumns.h"
#include "Elements/Columns/TypedElementMiscColumns.h"
#include "Elements/Framework/TypedElementAttributeBinding.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "IContentBrowserSingleton.h"
#include "TedsAssetDataColumns.h"
#include "TedsTableViewerUtils.h"
#include "UI/ResultWidgets.h"
#include "UI/TedsRegistration.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "TedsUniversalSearchModule"

//
// UTedsAssetLabelWidgetFactory
//

void UTedsAssetLabelWidgetFactory::RegisterWidgetConstructors(
	UE::Editor::DataStorage::ICoreProvider& DataStorage,
	UE::Editor::DataStorage::IUiProvider& DataStorageUi) const
{
	using namespace UE::UniversalSearch::UI;
	using namespace UE::Editor::DataStorage::Queries;
	
	DataStorageUi.RegisterWidgetFactory<FTedsAssetLabelWidgetConstructor>(
		DataStorageUi.FindPurpose(IUiProvider::FPurposeInfo("UniversalSearch", "SearchResult", "Label").GeneratePurposeID()),
		TColumn<FAssetNameColumn>() && TColumn<FAssetTag>());
}

//
// FTedsAssetLabelWidgetConstructor
//

FTedsAssetLabelWidgetConstructor::FTedsAssetLabelWidgetConstructor()
	: FAssetDataLabelWidgetConstructor(StaticStruct())
{
}

TSharedPtr<SWidget> FTedsAssetLabelWidgetConstructor::CreateWidget(UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi, UE::Editor::DataStorage::RowHandle TargetRow, UE::Editor::DataStorage::RowHandle WidgetRow,
	const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	UE::Editor::DataStorage::FAttributeBinder Binder(TargetRow, DataStorage);
	return SNew(STextBlock)
		.Text(Binder.BindData(&FAssetNameColumn::Name, [](const FName& Name) { return FText::FromName(Name); }))
		.Font(UE::UniversalSearch::UI::GetResultFont());
}

TConstArrayView<const UScriptStruct*> FTedsAssetLabelWidgetConstructor::GetAdditionalColumnsList() const
{
	using namespace UE::Editor::DataStorage;
	static TTypedElementColumnTypeList<FTedsAssetLabelWidgetTag, FWidgetContextMenuColumn, FWidgetDoubleClickedColumn> Columns;
	return Columns;
}

bool FTedsAssetLabelWidgetConstructor::SetColumns(UE::Editor::DataStorage::ICoreProvider* DataStorage, UE::Editor::DataStorage::RowHandle WidgetRow)
{
	if (FTypedElementRowReferenceColumn* DataRowColumn = DataStorage->GetColumn<FTypedElementRowReferenceColumn>(WidgetRow))
	{
		DataStorage->AddColumn(WidgetRow, FWidgetContextMenuColumn
			{
				.OnContextMenuOpening = MakeShared<FOnContextMenuOpening>(FOnContextMenuOpening::CreateLambda(
					[DataStorage, DataRow = DataRowColumn->Row]()
					{
						const bool bShouldCloseWindowAfterMenuSelection = true;
						FMenuBuilder MenuBuilder(bShouldCloseWindowAfterMenuSelection, nullptr);

						MenuBuilder.AddMenuEntry(
							LOCTEXT("SelectInContentBrowser", "Select in Content Browser"),
							LOCTEXT("SelectInContentBrowserTooltip", "Selects the asset in the Content Browser."),
							FSlateIcon(),
							FExecuteAction::CreateLambda([DataStorage, DataRow]()
								{
									OpenInContentBrowser(DataStorage, DataRow);
								}));
						return MenuBuilder.MakeWidget();
					}))
			});

		DataStorage->AddColumn(WidgetRow, FWidgetDoubleClickedColumn
			{
				.OnMouseButtonDoubleClick = MakeShared<FWidgetDoubleClickedColumn::FOnMouseButtonDoubleClick>(FWidgetDoubleClickedColumn::FOnMouseButtonDoubleClick::CreateLambda(
					[DataStorage, DataRow = DataRowColumn->Row](FTedsRowHandle UiRow)
					{
						OpenInContentBrowser(DataStorage, DataRow);
					}))
			});
	}
	return true;
}

void FTedsAssetLabelWidgetConstructor::OpenInContentBrowser(
	UE::Editor::DataStorage::ICoreProvider* DataStorage, UE::Editor::DataStorage::RowHandle DataRow)
{
	// SetSelectedPaths selects folders, so it didn't select the asset.
	if (const FAssetDataColumn_Experimental* AssetData = DataStorage->GetColumn<FAssetDataColumn_Experimental>(DataRow);
		AssetData && AssetData->AssetData.IsValid())
	{
		IContentBrowserSingleton::Get().SyncBrowserToAssets({ AssetData->AssetData });
	}
};	

#undef LOCTEXT_NAMESPACE
