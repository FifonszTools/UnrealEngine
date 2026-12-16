// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DataStorage/Features.h"
#include "Elements/Columns/TypedElementSelectionColumns.h"
#include "Elements/Framework/TypedElementQueryBuilder.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "HAL/IConsoleManager.h"
#include "Modules/ModuleManager.h"
#include "TedsActionColumns.h"
#include "TedsActionSystem.h"

DEFINE_LOG_CATEGORY_STATIC(LogTedsActions, Log, All);

namespace UE::Editor::DataStorage::Actions::Private
{
	/** Rows with a selection column, optionally limited to one selection set. */
	static FRowHandleArray GetSelectedRows(ICoreProvider& Storage, const FString* SelectionSet)
	{
		using namespace UE::Editor::DataStorage::Queries;

		FRowHandleArray Rows;
		const QueryHandle Query = Storage.RegisterQuery(Select().ReadOnly<FTypedElementSelectionColumn>().Compile());
		const FName SetName = SelectionSet ? FName(**SelectionSet) : NAME_None;
		Storage.RunQuery(Query, CreateDirectQueryCallbackBinding(
			[&Rows, SelectionSet, SetName](const IDirectQueryContext& Context, const FTypedElementSelectionColumn* Selection)
			{
				TConstArrayView<RowHandle> Handles = Context.GetRowHandles();
				for (int32 Index = 0; Index < Handles.Num(); ++Index)
				{
					if (!SelectionSet || Selection[Index].SelectionSet == SetName)
					{
						Rows.Add(Handles[Index]);
					}
				}
			}));
		Storage.UnregisterQuery(Query);
		return Rows;
	}

	static FString DescribeRow(const ICoreProvider& Storage, RowHandle Row)
	{
		const FNameColumn* Name = Storage.GetColumn<FNameColumn>(Row);
		return Name ? Name->Value.ToString() : FString::Printf(TEXT("Row %llu"), Row.AsNumber());
	}

	static bool GetSystem(ICoreProvider*& OutStorage, UActionSystem*& OutSystem)
	{
		OutStorage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		OutSystem = OutStorage ? OutStorage->FindFactory<UActionSystem>() : nullptr;
		if (!OutSystem)
		{
			UE_LOGF(LogTedsActions, Warning, "TEDS action system is not available.");
		}
		return OutSystem != nullptr;
	}

	static void ListActions(const TArray<FString>& Args)
	{
		ICoreProvider* Storage;
		UActionSystem* System;
		if (!GetSystem(Storage, System))
		{
			return;
		}

		FString SelectionSet;
		const bool bHasSet = Args.ContainsByPredicate([&SelectionSet](const FString& Arg) { return FParse::Value(*Arg, TEXT("-set="), SelectionSet); });
		const FRowHandleArray Selected = GetSelectedRows(*Storage, bHasSet ? &SelectionSet : nullptr);

		TArray<RowHandle> Applicable;
		System->GetActions(Applicable, Selected.GetRows());

		UE_LOGF(LogTedsActions, Display, "%d action(s) registered, %d selected row(s):", System->GetAllActions().Num(), Selected.GetRows().Num());
		for (RowHandle Action : System->GetAllActions())
		{
			const FDisplayColumn* Display = Storage->GetColumn<FDisplayColumn>(Action);
			UE_LOGF(LogTedsActions, Display, "  %ls%ls - %ls", *DescribeRow(*Storage, Action),
				Applicable.Contains(Action) ? TEXT(" [applies to selection]") : TEXT(""),
				Display ? *Display->Tooltip.ToString() : TEXT(""));
		}
	}

	static void RunAction(const TArray<FString>& Args)
	{
		ICoreProvider* Storage;
		UActionSystem* System;
		if (!GetSystem(Storage, System))
		{
			return;
		}
		if (Args.IsEmpty())
		{
			UE_LOGF(LogTedsActions, Warning, "Usage: TEDS.Actions.Run <Action> [-test] [-set=<SelectionSet>]");
			return;
		}

		const RowHandle Action = System->FindAction(FName(*Args[0]));
		if (Action == InvalidRowHandle)
		{
			UE_LOGF(LogTedsActions, Warning, "No action named '%ls'. Use TEDS.Actions.List.", *Args[0]);
			return;
		}

		bool bTestOnly = false;
		FString SelectionSet;
		bool bHasSet = false;
		for (int32 Index = 1; Index < Args.Num(); ++Index)
		{
			bTestOnly |= Args[Index] == TEXT("-test");
			bHasSet |= FParse::Value(*Args[Index], TEXT("-set="), SelectionSet);
		}

		const FRowHandleArray Selected = GetSelectedRows(*Storage, bHasSet ? &SelectionSet : nullptr);
		TArray<FRowOutcome> Outcomes;
		if (bTestOnly)
		{
			System->Test(Outcomes, Action, Selected.GetRows());
		}
		else
		{
			Outcomes = System->Apply(Action, Selected.GetRows()).Rows;
		}

		UE_LOGF(LogTedsActions, Display, "%ls '%ls' on %d row(s):", bTestOnly ? TEXT("Tested") : TEXT("Applied"), *Args[0], Outcomes.Num());
		for (const FRowOutcome& Outcome : Outcomes)
		{
			UE_LOGF(LogTedsActions, Display, "  Row %llu: %ls %ls", Outcome.Source.AsNumber(), Outcome.bSuccess ? TEXT("ok") : TEXT("failed"),
				*Outcome.Description.ToString());
		}
	}

	static FAutoConsoleCommand ListCommand(
		TEXT("TEDS.Actions.List"),
		TEXT("Lists the registered TEDS actions and which apply to the selection. Optional: -set=<SelectionSet>."),
		FConsoleCommandWithArgsDelegate::CreateStatic(&ListActions));

	static FAutoConsoleCommand RunCommand(
		TEXT("TEDS.Actions.Run"),
		TEXT("Runs a TEDS action on the selection. Usage: TEDS.Actions.Run <Action> [-test] [-set=<SelectionSet>]"),
		FConsoleCommandWithArgsDelegate::CreateStatic(&RunAction));
}

IMPLEMENT_MODULE(FDefaultModuleImpl, UniversalSearchActions)
