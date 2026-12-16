// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UI/TedsSettingsLabelWidget.h"

#include "Columns/SlateDelegateColumns.h"
#include "Compatibility/SceneOutlinerTedsBridge.h"
#include "Containers/StringFwd.h"
#include "Elements/Columns/TypedElementMiscColumns.h"
#include "Elements/Framework/TypedElementAttributeBinding.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Modules/ModuleManager.h"
#include "TedsSettingsColumns.h"
#include "UI/TedsRegistration.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Layout/SSpacer.h"
#include "Widgets/Text/STextBlock.h"
#include "ISettingsModule.h"

#define LOCTEXT_NAMESPACE "TedsUniversalSearchModule"

//
// UTedsSettingsLabelWidgetFactory
//

void UTedsSettingsLabelWidgetFactory::RegisterWidgetConstructors(
	UE::Editor::DataStorage::ICoreProvider& DataStorage,
	UE::Editor::DataStorage::IUiProvider& DataStorageUi) const
{
	using namespace UE::UniversalSearch::UI;
	using namespace UE::Editor::DataStorage::Queries;
	
	DataStorageUi.RegisterWidgetFactory<FTedsSettingsLabelWidgetConstructor>(
		DataStorageUi.FindPurpose(IUiProvider::FPurposeInfo("UniversalSearch", "SearchResult", "Label").GeneratePurposeID()),
		TColumn<FSettingsSectionTag>());
}




//
// FTedsSettingsLabelWidgetConstructor
//

FTedsSettingsLabelWidgetConstructor::FTedsSettingsLabelWidgetConstructor()
	: Super(StaticStruct())
{
}

TSharedPtr<SWidget> FTedsSettingsLabelWidgetConstructor::CreateWidget(
	UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi,
	UE::Editor::DataStorage::RowHandle DataRow,
	UE::Editor::DataStorage::RowHandle WidgetRow,
	const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	using namespace UE::Editor::DataStorage;
	
	auto NameToTextWithSeparator = 
		[](const FName& Data)
		{
			return FText::Format(INVTEXT("{0} - "), FText::FromName(Data));
		};

	FAttributeBinder Binder(DataRow, DataStorage);
	return 
		SNew(SHorizontalBox)
		// Container
		+SHorizontalBox::Slot()
			.AutoWidth()
		[
			SNew(STextBlock).Text(Binder.BindData(&FSettingsContainerReferenceColumn::ContainerName, NameToTextWithSeparator))
		]
		// Category
		+SHorizontalBox::Slot()
			.AutoWidth()
		[
			SNew(STextBlock).Text(Binder.BindData(&FSettingsCategoryReferenceColumn::CategoryName, NameToTextWithSeparator))
		]
		// Section
		+SHorizontalBox::Slot()
			.AutoWidth()
		[
			SNew(STextBlock).Text(Binder.BindText(&FSettingsNameColumn::Name))
		];
}

TConstArrayView<const UScriptStruct*> FTedsSettingsLabelWidgetConstructor::GetAdditionalColumnsList() const
{
	using namespace UE::Editor::DataStorage;
	static TTypedElementColumnTypeList<FTedsSettingsLabelWidgetTag, FWidgetContextMenuColumn, FWidgetDoubleClickedColumn> Columns;
	return Columns;
}

bool FTedsSettingsLabelWidgetConstructor::FinalizeWidget(UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi, UE::Editor::DataStorage::RowHandle Row, const TSharedPtr<SWidget>& Widget)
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
							LOCTEXT("OpenInEditorMenu", "Open in settings editor"),
							LOCTEXT("OpenInEditorMenuTooltip", "Opens the selected setting in the appropriate settings editor."),
							FSlateIcon(),
							FExecuteAction::CreateLambda([DataStorage, DataRow]()
								{
									OpenInSettingsEditor(DataStorage, DataRow);
								}));
						return MenuBuilder.MakeWidget();
					}))
			});

		DataStorage->AddColumn(Row, FWidgetDoubleClickedColumn
			{
				.OnMouseButtonDoubleClick = MakeShared<FWidgetDoubleClickedColumn::FOnMouseButtonDoubleClick>(FWidgetDoubleClickedColumn::FOnMouseButtonDoubleClick::CreateLambda(
					[DataStorage, DataRow = DataRowColumn->Row](FTedsRowHandle UiRow)
					{
						OpenInSettingsEditor(DataStorage, DataRow);
					}))
			});
	}
	return true;
}

void FTedsSettingsLabelWidgetConstructor::OpenInSettingsEditor(
	UE::Editor::DataStorage::ICoreProvider* DataStorage, UE::Editor::DataStorage::RowHandle DataRow)
{
	if (ISettingsModule* SettingsModule = FModuleManager::GetModulePtr<ISettingsModule>("Settings"))
	{
		FSettingsContainerReferenceColumn* Container = DataStorage->GetColumn<FSettingsContainerReferenceColumn>(DataRow);
		FSettingsCategoryReferenceColumn* Category = DataStorage->GetColumn<FSettingsCategoryReferenceColumn>(DataRow);
		FSettingsNameColumn* Section = DataStorage->GetColumn<FSettingsNameColumn>(DataRow);
		if (Container && Category && Section)
		{
			SettingsModule->ShowViewer(Container->ContainerName, Category->CategoryName, Section->Name);
		}
	}
}

#undef LOCTEXT_NAMESPACE
