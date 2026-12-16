// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UI/ResultActions.h"

#include "Containers/Ticker.h"
#include "DataStorage/Features.h"
#include "DragAndDrop/AssetDragDropOp.h"
#include "Framework/Application/SlateApplication.h"
#include "Elements/Columns/TypedElementTypeInfoColumns.h"
#include "Elements/Framework/TypedElementQueryBuilder.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Framework/Notifications/NotificationManager.h"
#include "TedsActionColumns.h"
#include "TedsActionSystem.h"
#include "TedsAssetDataColumns.h"
#include "TedsStandardActions.h"
#include "UObject/UnrealType.h"
#include "Widgets/Notifications/SNotificationList.h"

#define LOCTEXT_NAMESPACE "UniversalSearchResultActions"

namespace UE::UniversalSearch::UI::ResultActions
{
	using namespace UE::Editor::DataStorage;

	static FRowHandleArrayView ViewOf(const RowHandle& Row)
	{
		return FRowHandleArrayView(&Row, 1, FRowHandleArrayView::EFlags::IsSorted | FRowHandleArrayView::EFlags::IsUnique);
	}

	/** Double-click and Enter run the first of these that applies. */
	static const FName DefaultActionOrder[] = { Actions::Standard::Open, Actions::Standard::Focus, Actions::Standard::Browse, Actions::Standard::Select };

	static RowHandle GetDefaultAction(const UActionSystem& ActionSystem, RowHandle DataRow)
	{
		return ActionSystem.GetDefaultAction(DataRow, DefaultActionOrder);
	}

	// Search is for finding things: only actions that take you to a result or tell you where it is, none that change it (Delete,
	// Place, Save...).
	static bool IsNavigationAction(ICoreProvider& Storage, RowHandle Action)
	{
		using namespace Actions::Standard;
		// Entity actions, named in EntityEditor's EntityMenuActions.h.
		static const FName CopyEntityFilePath = TEXT("CopyEntityFilePath");
		static const FName CopyEntityObjectPath = TEXT("CopyEntityObjectPath");
		static const FName OpenEntityInReferenceViewer = TEXT("OpenEntityInReferenceViewer");

		const Actions::FNameColumn* Name = Storage.GetColumn<Actions::FNameColumn>(Action);
		if (!Name)
		{
			return false;
		}
		const FName Value = Name->Value;
		return Value == Open || Value == Browse || Value == Focus || Value == Select || Value == CopyEntityFilePath || Value == CopyEntityObjectPath || Value == OpenEntityInReferenceViewer;
	}

	void GetEntries(TArray<FEntry>& OutEntries, ICoreProvider& Storage, RowHandle DataRow)
	{
		OutEntries.Reset();
		UActionSystem* ActionSystem = Storage.FindFactory<UActionSystem>();
		if (!ActionSystem || !Storage.IsRowAvailable(DataRow))
		{
			return;
		}

		TArray<RowHandle> ApplicableActions;
		ActionSystem->GetActions(ApplicableActions, ViewOf(DataRow));
		const RowHandle DefaultAction = GetDefaultAction(*ActionSystem, DataRow);
		TArray<Actions::FRowOutcome> Outcomes;
		TArray<RowHandle> Operations;
		for (RowHandle Action : ApplicableActions)
		{
			const Actions::FDisplayColumn* Display = Storage.GetColumn<Actions::FDisplayColumn>(Action);
			if (!Display || !IsNavigationAction(Storage, Action))
			{
				continue;
			}
			ActionSystem->Test(Outcomes, Action, ViewOf(DataRow));
			const FText Reason = Outcomes.IsEmpty() ? FText::GetEmpty() : Outcomes[0].Description;
			FEntry& Entry = OutEntries.Add_GetRef(FEntry{
				.Action = Action,
				.Label = Display->Label,
				.Tooltip = Reason.IsEmpty() ? Display->Tooltip : Reason,
				.Icon = Display->Icon,
				.bCanRun = !Outcomes.IsEmpty() && Outcomes[0].bSuccess,
				.bIsDefault = Action == DefaultAction });

			// With more than one way to carry out the action, e.g. a Verse class's asset editor and its source, let the user pick.
			ActionSystem->GetOperations(Operations, Action, DataRow);
			if (Operations.Num() > 1)
			{
				for (RowHandle Operation : Operations)
				{
					ActionSystem->Test(Outcomes, Action, ViewOf(DataRow), Operation);
					Entry.Choices.Add(FChoice{
						.Operation = Operation,
						.Label = ActionSystem->GetOperationLabel(Operation),
						.Tooltip = Outcomes.IsEmpty() ? FText::GetEmpty() : Outcomes[0].Description,
						.bCanRun = !Outcomes.IsEmpty() && Outcomes[0].bSuccess });
				}
			}
		}
		OutEntries.StableSort([](const FEntry& Lhs, const FEntry& Rhs) { return Lhs.bIsDefault && !Rhs.bIsDefault; });
	}

	TSharedPtr<SWidget> MakeMenu(ICoreProvider& Storage, RowHandle DataRow, TSharedPtr<SWidget> ExtraMenu)
	{
		TArray<FEntry> Entries;
		GetEntries(Entries, Storage, DataRow);
		// The TEDS actions replace the label widget's own menu, which repeats some of them; a result without actions keeps that menu.
		if (Entries.IsEmpty())
		{
			return ExtraMenu;
		}

		const bool bShouldCloseWindowAfterMenuSelection = true;
		FMenuBuilder MenuBuilder(bShouldCloseWindowAfterMenuSelection, nullptr);
		{
			MenuBuilder.BeginSection("Actions", LOCTEXT("ActionsSection", "Actions"));
			for (const FEntry& Entry : Entries)
			{
				MenuBuilder.AddMenuEntry(
					Entry.Label,
					Entry.Tooltip,
					Entry.Icon,
					FUIAction(
						FExecuteAction::CreateLambda([Action = Entry.Action, DataRow]() { RunAfterMenus(Action, DataRow); }),
						FCanExecuteAction::CreateLambda([bCanRun = Entry.bCanRun]() { return bCanRun; })));
				if (!Entry.Choices.IsEmpty())
				{
					MenuBuilder.AddSubMenu(
						FText::Format(LOCTEXT("ActionWith", "{0} With"), Entry.Label),
						LOCTEXT("ActionWithTooltip", "Choose where to do it."),
						FNewMenuDelegate::CreateLambda([Action = Entry.Action, Choices = Entry.Choices, DataRow](FMenuBuilder& SubMenu)
							{
								for (const FChoice& Choice : Choices)
								{
									SubMenu.AddMenuEntry(
										Choice.Label,
										Choice.Tooltip,
										FSlateIcon(),
										FUIAction(
											FExecuteAction::CreateLambda([Action, Operation = Choice.Operation, DataRow]() { RunAfterMenus(Action, DataRow, Operation); }),
											FCanExecuteAction::CreateLambda([bCanRun = Choice.bCanRun]() { return bCanRun; })));
								}
							}));
				}
			}
			MenuBuilder.EndSection();
		}
		return MenuBuilder.MakeWidget();
	}

	/** A Verse path row's type info row, by the Verse path registry's relation. */
	static RowHandle GetTypeInfoRow(const ICoreProvider& Storage, RowHandle Row)
	{
		const RelationTypeHandle TypeInfoOf = Storage.FindRelationType(TEXT("VersePathTypeInfoOf"));
		const RowHandle TypeInfoRow = Storage.IsValidRelationType(TypeInfoOf) ? Storage.GetRelationSubject(TypeInfoOf, Row) : InvalidRowHandle;
		return Storage.IsRowAvailable(TypeInfoRow) ? TypeInfoRow : InvalidRowHandle;
	}

	/**
	 * The asset a Verse result stands for, as the Verse Content Browser finds it: a class's own asset, or the one of the <Name>_reflected class
	 * search hides behind it; a module-level value's asset.
	 */
	static const FAssetDataColumn_Experimental* FindVerseAsset(const ICoreProvider& Storage, RowHandle DataRow)
	{
		using namespace UE::Editor::DataStorage::Queries;
		const RelationTypeHandle VerseTypeAsset = Storage.FindRelationType(TEXT("VerseTypeAsset"));
		if (!Storage.IsValidRelationType(VerseTypeAsset))
		{
			return nullptr;
		}
		auto GetAsset = [&Storage, VerseTypeAsset](RowHandle Row)
			{
				const RowHandle AssetRow = Row != InvalidRowHandle ? Storage.GetRelationObject(VerseTypeAsset, Row) : InvalidRowHandle;
				return Storage.IsRowAvailable(AssetRow) ? Storage.GetColumn<FAssetDataColumn_Experimental>(AssetRow) : nullptr;
			};

		if (const FAssetDataColumn_Experimental* Asset = GetAsset(GetTypeInfoRow(Storage, DataRow)))
		{
			return Asset;
		}
		const RelationTypeHandle SubClass = Storage.FindRelationType(TEXT("VersePathSubClass"));
		const RowHandle SuperRow = Storage.IsValidRelationType(SubClass) ? Storage.GetRelationObject(SubClass, DataRow) : InvalidRowHandle;
		static const UScriptStruct* NameColumn = "/Script/TedsVersePathRegistry.VersePathNameSegmentColumn"_TypeOptional;
		static const FNameProperty* NameProperty = NameColumn ? FindFProperty<FNameProperty>(NameColumn, TEXT("NameSegment")) : nullptr;
		const void* SuperName = NameProperty && Storage.IsRowAvailable(SuperRow) ? Storage.GetColumnData(SuperRow, NameColumn) : nullptr;
		if (SuperName && NameProperty->GetPropertyValue_InContainer(SuperName).ToString().EndsWith(TEXT("_reflected")))
		{
			if (const FAssetDataColumn_Experimental* Asset = GetAsset(GetTypeInfoRow(Storage, SuperRow)))
			{
				return Asset;
			}
		}
		const RelationTypeHandle ValueOf = Storage.FindRelationType(TEXT("VerseEntityFields.VerseFieldValueOf"));
		return Storage.IsValidRelationType(ValueOf) ? GetAsset(Storage.GetRelationSubject(ValueOf, DataRow)) : nullptr;
	}

	TSharedPtr<FDragDropOperation> MakePlaceDragDrop(ICoreProvider& Storage, RowHandle DataRow)
	{
		if (!Storage.IsRowAvailable(DataRow))
		{
			return nullptr;
		}
		FAssetData AssetData;
		if (const FAssetDataColumn_Experimental* AssetColumn = Storage.GetColumn<FAssetDataColumn_Experimental>(DataRow))
		{
			AssetData = AssetColumn->AssetData;
		}
		else if (const FAssetDataColumn_Experimental* VerseAsset = FindVerseAsset(Storage, DataRow))
		{
			AssetData = VerseAsset->AssetData;
		}
		else
		{
			// A Verse class declared only in code is dragged as its class.
			const RowHandle TypeInfoRow = GetTypeInfoRow(Storage, DataRow);
			const FTypedElementClassTypeInfoColumn* TypeInfo = TypeInfoRow != InvalidRowHandle
				? Storage.GetColumn<FTypedElementClassTypeInfoColumn>(TypeInfoRow)
				: nullptr;
			if (const UClass* Class = TypeInfo ? TypeInfo->TypeInfo.Get() : nullptr)
			{
				// A prefab's class is dragged as its prefab, as in the Placement panel.
				AssetData = Class->ClassGeneratedBy ? FAssetData(Class->ClassGeneratedBy) : FAssetData(Class, FAssetData::ECreationFlags::SkipAssetRegistryTagsGathering);
			}
		}
		return AssetData.IsValid() ? FAssetDragDropOp::New(AssetData) : TSharedPtr<FDragDropOperation>();
	}

	bool RunDefault(ICoreProvider& Storage, RowHandle DataRow)
	{
		UActionSystem* ActionSystem = Storage.FindFactory<UActionSystem>();
		const RowHandle Action = ActionSystem ? GetDefaultAction(*ActionSystem, DataRow) : InvalidRowHandle;
		if (Action == InvalidRowHandle || !IsNavigationAction(Storage, Action))
		{
			return false;
		}
		RunAfterMenus(Action, DataRow);
		return true;
	}

	void RunAfterMenus(RowHandle Action, RowHandle DataRow, RowHandle Operation)
	{
		// A dismissed menu's window goes away on a later frame. The frame limit keeps a menu that stays open from blocking the action.
		FTSTicker::GetCoreTicker().AddTicker(TEXT("UniversalSearchRunAction"), 0.0f,
			[Action, DataRow, Operation, FramesLeft = 10](float) mutable
			{
				const TSharedPtr<SWindow> Active = FSlateApplication::IsInitialized() ? FSlateApplication::Get().GetActiveTopLevelWindow() : nullptr;
				if (--FramesLeft > 0 && Active && Active->GetType() == EWindowType::Menu)
				{
					return true;
				}
				if (ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName))
				{
					Reveal(*Storage, Action, DataRow);
					Run(*Storage, Action, DataRow, Operation);
				}
				return false;
			});
	}

	void Reveal(ICoreProvider& Storage, RowHandle Action, RowHandle DataRow)
	{
		UActionSystem* ActionSystem = Storage.FindFactory<UActionSystem>();
		if (!ActionSystem || !Storage.IsRowAvailable(DataRow))
		{
			return;
		}
		const RowHandle Select = ActionSystem->FindAction(Actions::Standard::Select);
		const RowHandle Focus = ActionSystem->FindAction(Actions::Standard::Focus);
		TArray<RowHandle> Applicable;
		ActionSystem->GetActions(Applicable, ViewOf(DataRow));
		for (RowHandle RevealAction : { Select, Focus })
		{
			// Silently skipped when it can't run: the action itself still runs.
			if (RevealAction != Action && Applicable.Contains(RevealAction))
			{
				ActionSystem->Apply(RevealAction, ViewOf(DataRow));
			}
		}
	}

	bool Run(ICoreProvider& Storage, RowHandle Action, RowHandle DataRow, RowHandle Operation)
	{
		UActionSystem* ActionSystem = Storage.FindFactory<UActionSystem>();
		if (!ActionSystem || !Storage.IsRowAvailable(DataRow))
		{
			return false;
		}
		const Actions::FReport Report = ActionSystem->Apply(Action, ViewOf(DataRow), {}, Operation);
		if (Report.NumApplied > 0)
		{
			return true;
		}

		const Actions::FDisplayColumn* Display = Storage.GetColumn<Actions::FDisplayColumn>(Action);
		FNotificationInfo Info(FText::Format(LOCTEXT("ActionFailed", "{0} failed"), Display ? Display->Label : FText::GetEmpty()));
		if (!Report.Rows.IsEmpty())
		{
			Info.SubText = Report.Rows[0].Description;
		}
		Info.ExpireDuration = 4.0f;
		FSlateNotificationManager::Get().AddNotification(Info);
		return false;
	}
}

#undef LOCTEXT_NAMESPACE
