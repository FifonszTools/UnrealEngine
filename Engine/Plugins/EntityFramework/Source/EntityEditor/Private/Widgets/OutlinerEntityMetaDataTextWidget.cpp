// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Widgets/OutlinerEntityMetaDataTextWidget.h"

#include "Columns/SlateDelegateColumns.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Layout/Children.h"
#include "SceneOutlinerStandaloneTypes.h"
#include "Styling/SlateColor.h"
#include "Widgets/Text/STextBlock.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(OutlinerEntityMetaDataTextWidget)

FSlateColor UE::EntityEditor::NotLoadedEntityLook::GetNameAndIconColor()
{
	return FSlateColor::UseSubduedForeground();
}

TAttribute<FSlateColor> UE::EntityEditor::NotLoadedEntityLook::MakeSuffixColor(UE::Editor::DataStorage::ICoreProvider* DataStorage, UE::Editor::DataStorage::RowHandle WidgetRow)
{
	return MakeAttributeLambda([DataStorage, WidgetRow]() -> FSlateColor
	{
		const FExternalWidgetSelectionColumn* SelectionColumn = DataStorage->GetColumn<FExternalWidgetSelectionColumn>(WidgetRow);
		const bool bSelected = SelectionColumn != nullptr && SelectionColumn->IsSelected.IsValid() && SelectionColumn->IsSelected->IsBound() && SelectionColumn->IsSelected->Execute();
		return bSelected ? FSlateColor::UseSubduedForeground() : FSlateColor(FSceneOutlinerCommonLabelData::DarkColor);
	});
}

FOutlinerEntityMetaDataTextWidgetConstructor::FOutlinerEntityMetaDataTextWidgetConstructor()
	: Super(FOutlinerEntityMetaDataTextWidgetConstructor::StaticStruct())
{
}

TSharedPtr<SWidget> FOutlinerEntityMetaDataTextWidgetConstructor::CreateWidget(UE::Editor::DataStorage::ICoreProvider* DataStorage, UE::Editor::DataStorage::IUiProvider* DataStorageUi, UE::Editor::DataStorage::RowHandle TargetRow, UE::Editor::DataStorage::RowHandle WidgetRow, const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	if (!DataStorage || !DataStorage->IsRowAvailable(TargetRow))
	{
		return SNew(STextBlock);
	}

	const TSharedPtr<SWidget> LabelWidget = CreateNonEditableWidget(DataStorage, DataStorageUi, TargetRow, WidgetRow, Arguments);

	// The label is a box that holds the name, then the unique id suffix. Each one is a text block.
	FChildren* LabelParts = LabelWidget.IsValid() ? LabelWidget->GetChildren() : nullptr;
	const FName TextBlockType(TEXT("STextBlock"));
	if (LabelParts != nullptr && LabelParts->Num() > 0 && LabelParts->GetChildAt(0)->GetType() == TextBlockType)
	{
		// The entity is not loaded. Its name is shown subdued, as the outliner shows the name of an unloaded actor.
		StaticCastSharedRef<STextBlock>(LabelParts->GetChildAt(0))->SetColorAndOpacity(UE::EntityEditor::NotLoadedEntityLook::GetNameAndIconColor());
	}
	if (LabelParts != nullptr && LabelParts->Num() > 1 && LabelParts->GetChildAt(1)->GetType() == TextBlockType)
	{
		// The suffix is shown darker than the name, so that the name stands out.
		StaticCastSharedRef<STextBlock>(LabelParts->GetChildAt(1))->SetColorAndOpacity(UE::EntityEditor::NotLoadedEntityLook::MakeSuffixColor(DataStorage, WidgetRow));
	}

	return LabelWidget;
}
