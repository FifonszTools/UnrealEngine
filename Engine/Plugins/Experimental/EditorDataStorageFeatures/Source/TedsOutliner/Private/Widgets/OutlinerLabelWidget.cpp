// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Widgets/OutlinerLabelWidget.h"

#include "Columns/SlateHeaderColumns.h"
#include "Elements/Columns/TypedElementCompatibilityColumns.h"
#include "Elements/Columns/TypedElementFolderColumns.h"
#include "Elements/Columns/TypedElementTypeInfoColumns.h"
#include "Elements/Columns/TypedElementLabelColumns.h"
#include "Layout/Margin.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Layout/SSpacer.h"
#include "Widgets/Text/STextBlock.h"
#include "Sorting/NaturalSortKey.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(OutlinerLabelWidget)

#define LOCTEXT_NAMESPACE "OutlinerLabelWidget"

namespace UE::Editor::DataStorage
{
	FText FOutlinerLabelWidgetSorter::GetShortName() const
	{
		return LOCTEXT("OutlinerLabelWidgetSorter", "Outliner Label Sorter");
	}

	FName FOutlinerLabelWidgetSorter::GetIdentifier() const
	{
		return "TedsOutliner.Label";
	}

	void FOutlinerLabelWidgetSorter::OnCacheScratch(const ICoreProvider& Storage, RowHandle Row,
		const FTypedElementLabelColumn* Column, FOutlinerLabelSortScratch& OutScratch) const
	{
		if (Column != nullptr)
		{
			OutScratch.SortKey = BuildNaturalSortKey(Column->Label);
			OutScratch.Priority = GetTypeInfoPriorityForRow(Storage, Row);
		}
	}

	int32 FOutlinerLabelWidgetSorter::OnCompare(const ICoreProvider& Storage, RowHandle Left,
		const FOutlinerLabelSortScratch& LeftScratch, RowHandle Right, const FOutlinerLabelSortScratch& RightScratch) const
	{
		return LeftScratch.Priority != RightScratch.Priority
			? LeftScratch.Priority - RightScratch.Priority
			: CompareNaturalSortKeys(LeftScratch.SortKey, RightScratch.SortKey);
	}

	FPrefixInfo FOutlinerLabelWidgetSorter::OnCalculatePrefix(const ICoreProvider& Storage, RowHandle Row,
		const FOutlinerLabelSortScratch& Scratch, uint32 ByteIndex) const
	{
		return CreateSortPrefix(ByteIndex, Scratch.Priority, TSortStringView(FSortCaseSensitive{}, Scratch.SortKey));
	}

	int32 FOutlinerLabelWidgetSorter::GetTypeInfoPriorityForRow(const ICoreProvider& Storage, RowHandle Row) const
	{
		const TableHandle Table = Storage.FindTable(Row);
		if (Storage.TableHasColumns<FEditorDataStorageWorldTag>(Table))
		{
			return 0;
		}
		
		if (Storage.TableHasColumns<FEditorDataStorageLevelTag>(Table))
		{
			return 1;
		}
		
		if(Storage.TableHasColumns<FFolderTag>(Table))
		{
			return 2;
		}
		
		return 3;
	}
}

void UOutlinerLabelWidgetFactory::RegisterWidgetConstructors(UE::Editor::DataStorage::ICoreProvider& DataStorage,
	UE::Editor::DataStorage::IUiProvider& DataStorageUi) const
{
	using namespace UE::Editor::DataStorage::Queries;
	DataStorageUi.RegisterWidgetFactory<FOutlinerLabelHeaderConstructor>(
		DataStorageUi.FindPurpose(UE::Editor::DataStorage::IUiProvider::FPurposeInfo("SceneOutliner", "Header", NAME_None).GeneratePurposeID()),
		TColumn<FTypedElementLabelColumn>());
	
	DataStorageUi.RegisterWidgetFactory<FOutlinerLabelHeaderConstructor>(
		DataStorageUi.FindPurpose(UE::Editor::DataStorage::IUiProvider::FPurposeInfo("SceneOutliner", "Header", NAME_None).GeneratePurposeID()),
		TColumn<FTypedElementLabelColumn>() && (TColumn<FTypedElementClassTypeInfoColumn>() || TColumn<FTypedElementScriptStructTypeInfoColumn>()));
    	
	DataStorageUi.RegisterWidgetFactory<FOutlinerLabelWidgetConstructor>(
		DataStorageUi.FindPurpose(UE::Editor::DataStorage::IUiProvider::FPurposeInfo("SceneOutliner", "RowLabel", NAME_None).GeneratePurposeID()),
		TColumn<FTypedElementLabelColumn>());

	DataStorageUi.RegisterWidgetFactory<FOutlinerLabelWidgetConstructor>(
		DataStorageUi.FindPurpose(UE::Editor::DataStorage::IUiProvider::FPurposeInfo("SceneOutliner", "Cell", NAME_None).GeneratePurposeID()),
		TColumn<FTypedElementLabelColumn>());

}

void UOutlinerLabelWidgetFactory::RegisterWidgetPurposes(UE::Editor::DataStorage::IUiProvider& DataStorageUi) const
{
	DataStorageUi.RegisterWidgetPurpose(
	UE::Editor::DataStorage::IUiProvider::FPurposeInfo("SceneOutliner", "RowLabel", "Icon",
		UE::Editor::DataStorage::IUiProvider::EPurposeType::UniqueByNameAndColumn,
		LOCTEXT("IconItemCellWidgetPurpose", "The icon widget to use in cells for the Scene Outliner specific to the Item label column.")));

	DataStorageUi.RegisterWidgetPurpose(
	UE::Editor::DataStorage::IUiProvider::FPurposeInfo("SceneOutliner", "RowLabel", "Text",
		UE::Editor::DataStorage::IUiProvider::EPurposeType::UniqueByNameAndColumn,
		LOCTEXT("TextItemCellWidgetPurpose", "The text widget to use in cells for the Scene Outliner specific to the Item label column.")));
}

static void GetAllColumns(TArray<TWeakObjectPtr<const UScriptStruct>>& OutColumns, const UE::Editor::DataStorage::ICoreProvider& DataStorage, UE::Editor::DataStorage::RowHandle Row)
{
	OutColumns.Empty();
	DataStorage.ListColumns(Row, [&OutColumns](const UScriptStruct& ColumnType)
		{
			OutColumns.Emplace(&ColumnType);
			return true;
		});
}

FOutlinerLabelHeaderConstructor::FOutlinerLabelHeaderConstructor()
	: FSimpleWidgetConstructor(StaticStruct())
{
}

FOutlinerLabelHeaderConstructor::FOutlinerLabelHeaderConstructor(const UScriptStruct* InTypeInfo)
	: FSimpleWidgetConstructor(InTypeInfo)
{
}

TSharedPtr<SWidget> FOutlinerLabelHeaderConstructor::CreateWidget(UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi, UE::Editor::DataStorage::RowHandle TargetRow, UE::Editor::DataStorage::RowHandle WidgetRow,
	const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	DataStorage->AddColumn(WidgetRow, FHeaderWidgetSizeColumn
	{
		.ColumnSizeMode = EColumnSizeMode::Fill,
		.Width = 5.0f
	});
	
	return SNew(STextBlock)
		.Text(LOCTEXT("OutlinerLabelHeaderText", "Item Label"));
}

TArray<TSharedPtr<const UE::Editor::DataStorage::FColumnSorterInterface>> FOutlinerLabelHeaderConstructor::ConstructColumnSorters(
	UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi,
	const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	using namespace UE::Editor::DataStorage;
	return TArray<TSharedPtr<const FColumnSorterInterface>>(
		{
			MakeShared<FOutlinerLabelWidgetSorter>()
		});
}

FOutlinerLabelWidgetConstructor::FOutlinerLabelWidgetConstructor()
	: FSimpleWidgetConstructor(StaticStruct())
{
}

TSharedPtr<SWidget> FOutlinerLabelWidgetConstructor::CreateWidget(UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi, UE::Editor::DataStorage::RowHandle TargetRow,
	UE::Editor::DataStorage::RowHandle WidgetRow, const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	if (DataStorage->IsRowAvailable(TargetRow))
	{
		UE::Editor::DataStorage::IUiProvider::FWidgetConstructorPtr OutIconWidgetConstructorPtr;
		UE::Editor::DataStorage::IUiProvider::FWidgetConstructorPtr OutTextWidgetConstructorPtr;

		auto AssignIconWidgetToColumn = [&OutIconWidgetConstructorPtr](UE::Editor::DataStorage::IUiProvider::FWidgetConstructorPtr WidgetConstructor, TConstArrayView<TWeakObjectPtr<const UScriptStruct>>)
			{
				OutIconWidgetConstructorPtr = MoveTemp(WidgetConstructor);
				return false;
			};

		auto AssignTextWidgetToColumn = [&OutTextWidgetConstructorPtr](UE::Editor::DataStorage::IUiProvider::FWidgetConstructorPtr WidgetConstructor, TConstArrayView<TWeakObjectPtr<const UScriptStruct>>)
			{
				OutTextWidgetConstructorPtr = MoveTemp(WidgetConstructor);
				return false;
			};

		TArray<TWeakObjectPtr<const UScriptStruct>> Columns;
		GetAllColumns(Columns, *DataStorage, TargetRow);
		DataStorageUi->CreateWidgetConstructors(
			DataStorageUi->FindPurpose(UE::Editor::DataStorage::IUiProvider::FPurposeInfo("SceneOutliner", "RowLabel", "Icon").GeneratePurposeID()),
			UE::Editor::DataStorage::IUiProvider::EMatchApproach::LongestMatch, Columns, Arguments, AssignIconWidgetToColumn);
		GetAllColumns(Columns, *DataStorage, TargetRow);
		DataStorageUi->CreateWidgetConstructors(
			DataStorageUi->FindPurpose(UE::Editor::DataStorage::IUiProvider::FPurposeInfo("SceneOutliner", "RowLabel", "Text").GeneratePurposeID()),
			UE::Editor::DataStorage::IUiProvider::EMatchApproach::LongestMatch, Columns, Arguments, AssignTextWidgetToColumn);

		static const FMargin ColumnItemPadding(8, 0);
		constexpr float IconNameHorizontalPadding = 8.f;

		TSharedPtr<SWidget> IconWidget = SNullWidget::NullWidget;
		TSharedPtr<SWidget> TextWidget = SNullWidget::NullWidget;

		if (OutIconWidgetConstructorPtr)
		{
			IconWidget = DataStorageUi->ConstructWidget(WidgetRow, *OutIconWidgetConstructorPtr, Arguments);
		}

		if (OutTextWidgetConstructorPtr)
		{
			TextWidget = DataStorageUi->ConstructWidget(WidgetRow, *OutTextWidgetConstructorPtr, Arguments);
		}

		if (!IconWidget.IsValid())
		{
			IconWidget = SNullWidget::NullWidget;
		}

		if (!TextWidget.IsValid())
		{
			TextWidget = SNullWidget::NullWidget;
		}

		return SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				IconWidget.ToSharedRef()
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			[
				SNew(SSpacer)
					.Size(FVector2D(5.0f, 0.0f))
			]
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			[
				TextWidget.ToSharedRef()
			];
	}

	return SNullWidget::NullWidget;
}

FText FOutlinerLabelWidgetConstructor::CreateWidgetDisplayNameText(
	UE::Editor::DataStorage::ICoreProvider* DataStorage, UE::Editor::DataStorage::RowHandle Row) const
{
	return LOCTEXT("OutlinerLabelDisplayText", "Item Label");
}

#undef LOCTEXT_NAMESPACE
