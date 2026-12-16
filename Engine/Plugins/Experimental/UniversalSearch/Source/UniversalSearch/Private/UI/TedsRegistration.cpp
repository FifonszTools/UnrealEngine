// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UI/TedsRegistration.h"

#include "TedsWidgetDecorator.h"
#include "Columns/SlateDelegateColumns.h"
#include "Columns/UniversalSearchWidgetColumns.h"
#include "DataStorage/Debug/Log.h"
#include "Elements/Columns/TypedElementLabelColumns.h"
#include "Elements/Framework/TypedElementQueryBuilder.h"
#include "Elements/Framework/TypedElementRegistry.h"
#include "Elements/Framework/TypedElementTestColumns.h"

#define LOCTEXT_NAMESPACE "UniversalSearch"

void UUniversalSearchTedsRegistrationFactory::RegisterWidgetPurposes(UE::Editor::DataStorage::IUiProvider& DataStorageUi) const
{
	UE::Editor::DataStorage::IUiProvider::FPurposeID GeneralRowLabelPurposeID =
		UE::Editor::DataStorage::IUiProvider::FPurposeInfo("General", "RowLabel", NAME_None).GeneratePurposeID();
	
	DataStorageUi.RegisterWidgetPurpose(
		UE::Editor::DataStorage::IUiProvider::FPurposeInfo("UniversalSearch", "SearchResult", "Label",
			UE::Editor::DataStorage::IUiProvider::EPurposeType::UniqueByNameAndColumn,
			LOCTEXT("SearchResultLabelPurpose", "Widgets that provide labels to be shown in the Universal Search's results."),
			GeneralRowLabelPurposeID));
	
	DataStorageUi.RegisterWidgetPurpose(
		UE::Editor::DataStorage::IUiProvider::FPurposeInfo("UniversalSearch", "SearchResult", "Details",
			UE::Editor::DataStorage::IUiProvider::EPurposeType::UniqueByNameAndColumn,
			LOCTEXT("SearchResultDetailsPurpose", "The widget used to display the details of single Universal Search result.")));
}

void UUniversalSearchTedsRegistrationFactory::RegisterWidgetConstructors(UE::Editor::DataStorage::ICoreProvider& DataStorage,
	UE::Editor::DataStorage::IUiProvider& DataStorageUi) const 
{
	UE::Editor::DataStorage::IUiProvider::FPurposeID PurposeID =
		UE::Editor::DataStorage::IUiProvider::FPurposeInfo("UniversalSearch", "SearchResult", "Label").GeneratePurposeID();

	DataStorageUi.RegisterDecoratorWidgetFactory(DataStorageUi.FindPurpose(PurposeID), FUniversalSearchResultsDecorator::StaticStruct(),
		FUniversalSearchDecoratorWidgetTag::StaticStruct());
}

FUniversalSearchResultsDecorator::FUniversalSearchResultsDecorator()
	: FTedsDecoratorWidgetConstructor(StaticStruct())
{
}

TSharedPtr<SWidget> FUniversalSearchResultsDecorator::CreateDecoratorWidget(TSharedPtr<SWidget> InChildWidget,
	UE::Editor::DataStorage::ICoreProvider* DataStorage, UE::Editor::DataStorage::IUiProvider* DataStorageUi,
	UE::Editor::DataStorage::RowHandle TargetRow, UE::Editor::DataStorage::RowHandle WidgetRow,
	const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	TSharedRef<SWidget> Widget = InChildWidget ? InChildWidget.ToSharedRef() : SNullWidget::NullWidget;
	return SNew(STedsWidgetDecorator)
				.UiRowHandle(WidgetRow)
				.Content()
				[
					Widget
				];
}

#undef LOCTEXT_NAMESPACE
