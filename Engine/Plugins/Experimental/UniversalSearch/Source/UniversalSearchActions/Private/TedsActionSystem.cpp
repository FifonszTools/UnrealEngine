// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TedsActionSystem.h"

#include "Deletion/DeletionOperationSystem.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "ScopedTransaction.h"
#include "Standard/StandardOperationSystems.h"
#include "Styling/AppStyle.h"
#include "TedsActionColumns.h"
#include "TedsOperationColumns.h"
#include "TedsOperationInput.h"
#include "TedsStandardActions.h"

#define LOCTEXT_NAMESPACE "TedsActionSystem"

namespace UE::Editor::DataStorage::Actions::Private
{
	/** Input rows for one action call, removed on scope exit. */
	struct FScopedInputRows
	{
		FScopedInputRows(const UOperationSystem& InOperations, FRowHandleArrayView SourceRows, bool bAddDescription)
			: Operations(InOperations)
		{
			bValid = Operations.CreateInputRows(Rows, SourceRows, bAddDescription);
		}
		~FScopedInputRows()
		{
			Operations.RemoveInputRows(Rows.GetRows());
		}
		UE_NONCOPYABLE(FScopedInputRows);

		const UOperationSystem& Operations;
		FRowHandleArray Rows;
		bool bValid = false;
	};

	static FRowHandleArrayView ViewOf(const RowHandle& Row)
	{
		return FRowHandleArrayView(&Row, 1, FRowHandleArrayView::EFlags::IsSorted | FRowHandleArrayView::EFlags::IsUnique);
	}

	/** Limits a call to one operation, or none if Operation is invalid. */
	static UOperationSystem::FFilter OnlyOperation(RowHandle Operation)
	{
		if (Operation == InvalidRowHandle)
		{
			return {};
		}
		return [Operation](const ICoreProvider&, RowHandle Row) { return Row == Operation; };
	}
}

void UActionSystem::PreRegister(UE::Editor::DataStorage::ICoreProvider& Storage)
{
	StoragePtr = &Storage;
}

void UActionSystem::RegisterTables(UE::Editor::DataStorage::ICoreProvider& Storage)
{
	using namespace UE::Editor::DataStorage::Actions;

	ActionTable = Storage.RegisterTable<FNameColumn, FDisplayColumn, FOperationSystemColumn>("ActionTable");
}

void UActionSystem::PostRegister(UE::Editor::DataStorage::ICoreProvider& Storage)
{
	RegisterStandardActions();
}

void UActionSystem::PreShutdown(UE::Editor::DataStorage::ICoreProvider& Storage)
{
	ActionRows.Reset();
	ActionsByName.Reset();
	StoragePtr = nullptr;
}

void UActionSystem::RegisterStandardActions()
{
	using namespace UE::Editor::DataStorage::Actions;

	RegisterAction(FActionDescription{
		.Name = Standard::Open,
		.OperationSystem = UOpenOperationSystem::StaticClass(),
		.Label = LOCTEXT("OpenLabel", "Open"),
		.Tooltip = LOCTEXT("OpenTooltip", "Opens the item in its editor."),
		.Icon = FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Edit") });
	RegisterAction(FActionDescription{
		.Name = Standard::Browse,
		.OperationSystem = UBrowseOperationSystem::StaticClass(),
		.Label = LOCTEXT("BrowseLabel", "Browse To"),
		.Tooltip = LOCTEXT("BrowseTooltip", "Shows the item in the browser that holds it."),
		.Icon = FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Search") });
	RegisterAction(FActionDescription{
		.Name = Standard::Focus,
		.OperationSystem = UFocusOperationSystem::StaticClass(),
		.Label = LOCTEXT("FocusLabel", "Focus"),
		.Tooltip = LOCTEXT("FocusTooltip", "Frames the item in the viewport."),
		.Icon = FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Visible") });
	RegisterAction(FActionDescription{
		.Name = Standard::Select,
		.OperationSystem = USelectOperationSystem::StaticClass(),
		.Label = LOCTEXT("SelectLabel", "Select"),
		.Tooltip = LOCTEXT("SelectTooltip", "Selects the item, in place of what's selected."),
		.Icon = FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.SelectInViewport") });
	RegisterAction(FActionDescription{
		.Name = Standard::Delete,
		.OperationSystem = UDeletionOperationSystem::StaticClass(),
		.Label = LOCTEXT("DeleteLabel", "Delete"),
		.Tooltip = LOCTEXT("DeleteTooltip", "Deletes the item."),
		.Icon = FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Delete"),
		.bTransacted = true });
}

UE::Editor::DataStorage::RowHandle UActionSystem::RegisterAction(UE::Editor::DataStorage::Actions::FActionDescription Description)
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::Editor::DataStorage::Actions;

	if (RowHandle* Existing = ActionsByName.Find(Description.Name))
	{
		return *Existing;
	}
	if (!StoragePtr || ActionTable == InvalidTableHandle || Description.Name.IsNone()
		|| !ensureMsgf(Description.OperationSystem && !Description.OperationSystem->HasAnyClassFlags(CLASS_Abstract),
			TEXT("Action '%s' needs a concrete operation system."), *Description.Name.ToString()))
	{
		return InvalidRowHandle;
	}

	const RowHandle Row = StoragePtr->AddRow(ActionTable);
	if (Row == InvalidRowHandle)
	{
		return InvalidRowHandle;
	}
	StoragePtr->AddColumn(Row, FNameColumn{ .Value = Description.Name });
	StoragePtr->AddColumn(Row, FDisplayColumn{ .Label = MoveTemp(Description.Label), .Tooltip = MoveTemp(Description.Tooltip),
		.Icon = MoveTemp(Description.Icon) });
	StoragePtr->AddColumn(Row, FOperationSystemColumn{ .Value = Description.OperationSystem.Get() });
	if (Description.bTransacted)
	{
		StoragePtr->AddColumn<FTransactedTag>(Row);
	}

	ActionRows.Add(Row);
	ActionsByName.Add(Description.Name, Row);
	return Row;
}

void UActionSystem::UnregisterAction(FName Name)
{
	UE::Editor::DataStorage::RowHandle Row;
	if (ActionsByName.RemoveAndCopyValue(Name, Row))
	{
		ActionRows.Remove(Row);
		if (StoragePtr)
		{
			StoragePtr->RemoveRow(Row);
		}
	}
}

UE::Editor::DataStorage::RowHandle UActionSystem::FindAction(FName Name) const
{
	const UE::Editor::DataStorage::RowHandle* Row = ActionsByName.Find(Name);
	return Row ? *Row : UE::Editor::DataStorage::InvalidRowHandle;
}

TConstArrayView<UE::Editor::DataStorage::RowHandle> UActionSystem::GetAllActions() const
{
	return ActionRows;
}

UOperationSystem* UActionSystem::GetOperationSystem(UE::Editor::DataStorage::RowHandle Action) const
{
	using namespace UE::Editor::DataStorage::Actions;

	const FOperationSystemColumn* Column = StoragePtr ? StoragePtr->GetColumn<FOperationSystemColumn>(Action) : nullptr;
	const UClass* Class = Column ? Column->Value.Get() : nullptr;
	return Class ? Cast<UOperationSystem>(StoragePtr->FindFactory(Class)) : nullptr;
}

void UActionSystem::GetActions(TArray<UE::Editor::DataStorage::RowHandle>& OutActions, UE::Editor::DataStorage::FRowHandleArrayView SourceRows) const
{
	using namespace UE::Editor::DataStorage;

	OutActions.Reset();
	if (SourceRows.IsEmpty())
	{
		return;
	}

	TArray<RowHandle> OperationRows;
	for (RowHandle Action : ActionRows)
	{
		const UOperationSystem* Operations = GetOperationSystem(Action);
		if (!Operations)
		{
			continue;
		}
		Actions::Private::FScopedInputRows Inputs(*Operations, SourceRows, false);
		if (!Inputs.bValid)
		{
			continue;
		}
		for (RowHandle Input : Inputs.Rows.GetRows())
		{
			Operations->GetOperations(OperationRows, Input);
			if (!OperationRows.IsEmpty())
			{
				OutActions.Add(Action);
				break;
			}
		}
	}
}

UE::Editor::DataStorage::RowHandle UActionSystem::GetDefaultAction(UE::Editor::DataStorage::RowHandle SourceRow,
	TConstArrayView<FName> PreferredActions) const
{
	using namespace UE::Editor::DataStorage;

	TArray<RowHandle> OperationRows;
	for (FName Name : PreferredActions)
	{
		const RowHandle Action = FindAction(Name);
		GetOperations(OperationRows, Action, SourceRow);
		if (!OperationRows.IsEmpty())
		{
			return Action;
		}
	}
	return InvalidRowHandle;
}

void UActionSystem::GetOperations(TArray<UE::Editor::DataStorage::RowHandle>& OutOperations, UE::Editor::DataStorage::RowHandle Action,
	UE::Editor::DataStorage::RowHandle SourceRow) const
{
	using namespace UE::Editor::DataStorage;

	OutOperations.Reset();
	const UOperationSystem* Operations = GetOperationSystem(Action);
	if (!Operations)
	{
		return;
	}
	Actions::Private::FScopedInputRows Inputs(*Operations, Actions::Private::ViewOf(SourceRow), false);
	if (Inputs.bValid && !Inputs.Rows.IsEmpty())
	{
		Operations->GetOperations(OutOperations, Inputs.Rows.GetRows()[0]);
	}
}

FText UActionSystem::GetOperationLabel(UE::Editor::DataStorage::RowHandle Operation) const
{
	using namespace UE::Editor::DataStorage::Operations;

	if (const FLabelColumn* Label = StoragePtr ? StoragePtr->GetColumn<FLabelColumn>(Operation) : nullptr)
	{
		return Label->Value;
	}
	const FNameColumn* Name = StoragePtr ? StoragePtr->GetColumn<FNameColumn>(Operation) : nullptr;
	return Name ? FText::FromName(Name->Value) : FText::GetEmpty();
}

void UActionSystem::Test(TArray<UE::Editor::DataStorage::Actions::FRowOutcome>& OutResults, UE::Editor::DataStorage::RowHandle Action,
	UE::Editor::DataStorage::FRowHandleArrayView SourceRows, UE::Editor::DataStorage::RowHandle Operation) const
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::Editor::DataStorage::Operations;

	OutResults.Reset();
	const UOperationSystem* Operations = GetOperationSystem(Action);
	if (!Operations)
	{
		return;
	}

	Actions::Private::FScopedInputRows Inputs(*Operations, SourceRows, true);
	if (!Inputs.bValid)
	{
		return;
	}
	Operations->Test(Inputs.Rows.GetRows(), Actions::Private::OnlyOperation(Operation));

	OutResults.Reserve(Inputs.Rows.GetRows().Num());
	for (RowHandle Input : Inputs.Rows.GetRows())
	{
		OutResults.Add(Actions::FRowOutcome{
			.Source = Utilities::GetSourceRow(*StoragePtr, Input),
			.bSuccess = StoragePtr->HasColumns<FTestResultTag>(Input),
			.Description = Utilities::GetDescription(*StoragePtr, Input) });
	}
}

UE::Editor::DataStorage::Actions::FReport UActionSystem::Apply(UE::Editor::DataStorage::RowHandle Action,
	UE::Editor::DataStorage::FRowHandleArrayView SourceRows, TConstArrayView<const UScriptStruct*> Options,
	UE::Editor::DataStorage::RowHandle Operation) const
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::Editor::DataStorage::Operations;

	Actions::FReport Report;
	const UOperationSystem* Operations = GetOperationSystem(Action);
	if (!Operations)
	{
		return Report;
	}

	Actions::Private::FScopedInputRows Inputs(*Operations, SourceRows, true);
	if (!Inputs.bValid)
	{
		return Report;
	}
	if (!Options.IsEmpty())
	{
		for (RowHandle Input : Inputs.Rows.GetRows())
		{
			StoragePtr->AddColumns(Input, Options);
		}
	}

	// Test first so the report can say what each row's operation will do; Apply only writes descriptions on failure.
	const UOperationSystem::FFilter Filter = Actions::Private::OnlyOperation(Operation);
	Operations->Test(Inputs.Rows.GetRows(), Filter);
	FRowHandleArray Passed;
	for (RowHandle Input : Inputs.Rows.GetRows())
	{
		const bool bPassed = StoragePtr->HasColumns<FTestResultTag>(Input);
		Report.Rows.Add(Actions::FRowOutcome{
			.Source = Utilities::GetSourceRow(*StoragePtr, Input),
			.bSuccess = bPassed,
			.Description = Utilities::GetDescription(*StoragePtr, Input) });
		if (bPassed)
		{
			Passed.Add(Input);
		}
	}
	if (Passed.IsEmpty())
	{
		return Report;
	}

	TOptional<FScopedTransaction> Transaction;
	if (StoragePtr->HasColumns<Actions::FTransactedTag>(Action))
	{
		const Actions::FDisplayColumn* Display = StoragePtr->GetColumn<Actions::FDisplayColumn>(Action);
		Transaction.Emplace(Display ? Display->Label : FText::FromName(StoragePtr->GetColumn<Actions::FNameColumn>(Action)->Value));
	}

	Report.NumApplied = Operations->Apply(Passed.GetRows(), Filter);

	int32 OutcomeIndex = 0;
	for (RowHandle Input : Inputs.Rows.GetRows())
	{
		Actions::FRowOutcome& Outcome = Report.Rows[OutcomeIndex++];
		if (!Outcome.bSuccess)
		{
			continue;
		}
		if (const FResultColumn* Result = StoragePtr->GetColumn<FResultColumn>(Input))
		{
			Report.Changes.Created.Append(Result->Value.Created.GetRows());
			Report.Changes.Changed.Append(Result->Value.Changed.GetRows());
			Report.Changes.Removed.Append(Result->Value.Removed.GetRows());
		}
		else if (StoragePtr->IsRowAvailable(Input))
		{
			Outcome.bSuccess = false;
			Outcome.Description = Utilities::GetDescription(*StoragePtr, Input);
		}
	}

	if (Transaction && Report.NumApplied == 0)
	{
		Transaction->Cancel();
	}
	return Report;
}

#undef LOCTEXT_NAMESPACE
