// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UI/TedsVersePathLabelWidget.h"

#include "DataStorage/Queries/Conditions.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "UI/ResultWidgets.h"
#include "Widgets/Text/STextBlock.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(TedsVersePathLabelWidget)

void UTedsVersePathLabelWidgetFactory::RegisterWidgetConstructors(UE::Editor::DataStorage::ICoreProvider& DataStorage,
	UE::Editor::DataStorage::IUiProvider& DataStorageUi) const
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::Editor::DataStorage::Queries;

	if (const UScriptStruct* NameColumn = UE::UniversalSearch::UI::GetVersePathNameColumn())
	{
		DataStorageUi.RegisterWidgetFactory<FTedsVersePathLabelWidgetConstructor>(
			DataStorageUi.FindPurpose(IUiProvider::FPurposeInfo("UniversalSearch", "SearchResult", "Label").GeneratePurposeID()),
			TColumn(NameColumn));
	}
}

FTedsVersePathLabelWidgetConstructor::FTedsVersePathLabelWidgetConstructor()
	: Super(StaticStruct())
{
}

TSharedPtr<SWidget> FTedsVersePathLabelWidgetConstructor::CreateWidget(UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi, UE::Editor::DataStorage::RowHandle DataRow,
	UE::Editor::DataStorage::RowHandle WidgetRow, const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	return SNew(STextBlock)
		.Text(FText::FromName(DataStorage ? UE::UniversalSearch::UI::GetVersePathName(*DataStorage, DataRow) : NAME_None))
		.Font(UE::UniversalSearch::UI::GetResultFont());
}
