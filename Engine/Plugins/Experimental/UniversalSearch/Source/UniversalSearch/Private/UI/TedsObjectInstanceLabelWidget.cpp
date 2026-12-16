// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UI/TedsObjectInstanceLabelWidget.h"

#include "Columns/SlateDelegateColumns.h"
#include "Compatibility/SceneOutlinerTedsBridge.h"
#include "Elements/Columns/TypedElementCompatibilityColumns.h"
#include "Elements/Columns/TypedElementLabelColumns.h"
#include "Elements/Columns/TypedElementMiscColumns.h"
#include "Elements/Framework/TypedElementAttributeBinding.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "ILevelEditor.h"
#include "ISceneOutliner.h"
#include "LevelEditor.h"
#include "TedsOutlinerHelpers.h"
#include "Modules/ModuleManager.h"
#include "TedsTableViewerUtils.h"
#include "UI/ResultWidgets.h"
#include "UI/TedsRegistration.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "TedsUniversalSearchModule"

//
// UTedsObjectInstanceLabelWidgetFactory
//

void UTedsObjectInstanceLabelWidgetFactory::RegisterWidgetConstructors(
	UE::Editor::DataStorage::ICoreProvider& DataStorage,
	UE::Editor::DataStorage::IUiProvider& DataStorageUi) const
{
	using namespace UE::UniversalSearch::UI;
	using namespace UE::Editor::DataStorage::Queries;

	DataStorageUi.RegisterWidgetFactory<FTedsObjectInstanceLabelWidgetConstructor>(
		DataStorageUi.FindPurpose(IUiProvider::FPurposeInfo("UniversalSearch", "SearchResult", "Label").GeneratePurposeID()),
		TColumn<FTypedElementLabelColumn>() && TColumn<FTypedElementUObjectColumn>());
}




//
// FTedsObjectInstanceLabelWidgetConstructor
//

FTedsObjectInstanceLabelWidgetConstructor::FTedsObjectInstanceLabelWidgetConstructor()
	: FUObjectLabelWidgetConstructor(StaticStruct())
{
}

TSharedPtr<SWidget> FTedsObjectInstanceLabelWidgetConstructor::CreateWidget(UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi, UE::Editor::DataStorage::RowHandle TargetRow, UE::Editor::DataStorage::RowHandle WidgetRow,
	const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	UE::Editor::DataStorage::FAttributeBinder Binder(TargetRow, DataStorage);
	return SNew(STextBlock)
		.Text(Binder.BindText(&FTypedElementLabelColumn::Label))
		.Font(UE::UniversalSearch::UI::GetResultFont())
		.ToolTipText(Binder.BindText(&FTypedElementLabelColumn::Label));
}

TConstArrayView<const UScriptStruct*> FTedsObjectInstanceLabelWidgetConstructor::GetAdditionalColumnsList() const
{
	using namespace UE::Editor::DataStorage;
	static TTypedElementColumnTypeList<FTedsObjectInstanceLabelWidgetTag, FWidgetContextMenuColumn, FWidgetDoubleClickedColumn> Columns;
	return Columns;
}

bool FTedsObjectInstanceLabelWidgetConstructor::SetColumns(UE::Editor::DataStorage::ICoreProvider* DataStorage, UE::Editor::DataStorage::RowHandle WidgetRow)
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

						MenuBuilder.AddSubMenu(
							LOCTEXT("SelectInMenu", "Select in"),
							LOCTEXT("SelectInMenuTooltip", "Selects the instance in the selected tool."),
							FNewMenuDelegate::CreateLambda([DataStorage, DataRow](FMenuBuilder& SubMenuBuilder)
								{
									TWeakPtr<ILevelEditor> WeakLevelEditor = FModuleManager::GetModuleChecked<FLevelEditorModule>(TEXT("LevelEditor")).GetLevelEditorInstance();
									if (TSharedPtr<ILevelEditor> LevelEditorPin = WeakLevelEditor.Pin())
									{
										int32 OutlinerId = 1;
										for (TWeakPtr<ISceneOutliner> OutlinerPtr : LevelEditorPin->GetAllSceneOutliners())
										{
											if (OutlinerPtr.IsValid())
											{
												SubMenuBuilder.AddMenuEntry(
													FText::Format(INVTEXT("Outliner {0}"), FText::AsNumber(OutlinerId)),
													FText::GetEmpty(),
													FSlateIcon(FAppStyle::GetAppStyleSetName(), "LevelEditor.Tabs.Outliner"),
													FExecuteAction::CreateLambda([DataStorage, OutlinerPtr, DataRow]()
														{
															SelectInOutliner(DataStorage, OutlinerPtr, DataRow);
														}));
											}
											OutlinerId++;
										}
									}

								}));
						return MenuBuilder.MakeWidget();
					}))
			});

		DataStorage->AddColumn(WidgetRow, FWidgetDoubleClickedColumn
			{
				.OnMouseButtonDoubleClick = MakeShared<FWidgetDoubleClickedColumn::FOnMouseButtonDoubleClick>(FWidgetDoubleClickedColumn::FOnMouseButtonDoubleClick::CreateLambda(
					[DataStorage, DataRow = DataRowColumn->Row](FTedsRowHandle UiRow)
					{
						SelectInMostRecentOutliner(DataStorage, DataRow);
					}))
			});
	}
	return true;
}

void FTedsObjectInstanceLabelWidgetConstructor::SelectInOutliner(const UE::Editor::DataStorage::ICoreProvider* Storage, TWeakPtr<ISceneOutliner> Outliner, UE::Editor::DataStorage::RowHandle DataRow)
{
	if (TSharedPtr<ISceneOutliner> SceneOutliner = Outliner.Pin())
	{
		if (FSceneOutlinerTreeItemPtr FoundItem = UE::Editor::Outliner::Helpers::GetTreeItemFromRowHandle(Storage, SceneOutliner.ToSharedRef(), DataRow))
		{
			SceneOutliner->SetSelection([FoundItem](ISceneOutlinerTreeItem& Item)
			{
				return Item.GetID() == FoundItem->GetID();
			});
			SceneOutliner->FrameItem(FoundItem->GetID());
		}
	}
}

void FTedsObjectInstanceLabelWidgetConstructor::SelectInMostRecentOutliner(const UE::Editor::DataStorage::ICoreProvider* Storage, UE::Editor::DataStorage::RowHandle DataRow)
{
	TWeakPtr<ILevelEditor> WeakLevelEditor = FModuleManager::GetModuleChecked<FLevelEditorModule>(TEXT("LevelEditor")).GetLevelEditorInstance();
	if (TSharedPtr<ILevelEditor> LevelEditorPin = WeakLevelEditor.Pin())
	{
		SelectInOutliner(Storage, LevelEditorPin->GetMostRecentlyUsedSceneOutliner(), DataRow);
	}
}

#undef LOCTEXT_NAMESPACE
