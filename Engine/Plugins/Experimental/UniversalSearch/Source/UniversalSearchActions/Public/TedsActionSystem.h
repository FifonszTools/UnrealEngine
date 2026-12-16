// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Map.h"
#include "DataStorage/Handles.h"
#include "Elements/Framework/TypedElementRowHandleArray.h"
#include "Elements/Interfaces/TypedElementDataStorageFactory.h"
#include "Internationalization/Text.h"
#include "TedsOperationResult.h"
#include "TedsOperationSystem.h"
#include "Templates/SubclassOf.h"
#include "Textures/SlateIcon.h"

#include "TedsActionSystem.generated.h"

#define UE_API UNIVERSALSEARCHACTIONS_API

class UScriptStruct;

namespace UE::Editor::DataStorage::Actions
{
	/** Everything needed to register an action. */
	struct FActionDescription
	{
		/** Unique verb, e.g. "Delete". */
		FName Name;
		/** The operation system whose operations carry out the action, e.g. UDeletionOperationSystem. */
		TSubclassOf<UOperationSystem> OperationSystem;
		FText Label;
		FText Tooltip;
		FSlateIcon Icon;
		/** Record Apply as one undoable transaction. */
		bool bTransacted = false;
	};

	/** Outcome of testing or applying an action for one source row. */
	struct FRowOutcome
	{
		RowHandle Source = InvalidRowHandle;
		bool bSuccess = false;
		/** Written by the operation, e.g. "Delete Actor." or "Actor is invalid." */
		FText Description;
	};

	/** What Apply did. */
	struct FReport
	{
		TArray<FRowOutcome> Rows;
		Operations::FResult Changes;
		int32 NumApplied = 0;
	};
}

/**
 * Named verbs, such as Delete, that callers (menus, shortcuts, scripts, agents) run on rows. Each action is a row; the operations
 * registered in its operation system carry it out per kind of data, the highest priority first.
 */
UCLASS(MinimalAPI)
class UActionSystem : public UEditorDataStorageFactory
{
	GENERATED_BODY()

public:
	UE_API virtual void PreRegister(UE::Editor::DataStorage::ICoreProvider& Storage) override;
	UE_API virtual void RegisterTables(UE::Editor::DataStorage::ICoreProvider& Storage) override;
	UE_API virtual void PostRegister(UE::Editor::DataStorage::ICoreProvider& Storage) override;
	UE_API virtual void PreShutdown(UE::Editor::DataStorage::ICoreProvider& Storage) override;

	/** Adds an action row. Returns the existing row if the name is already registered. */
	UE_API UE::Editor::DataStorage::RowHandle RegisterAction(UE::Editor::DataStorage::Actions::FActionDescription Description);
	UE_API void UnregisterAction(FName Name);

	UE_API UE::Editor::DataStorage::RowHandle FindAction(FName Name) const;
	/** All action rows in registration order. */
	UE_API TConstArrayView<UE::Editor::DataStorage::RowHandle> GetAllActions() const;

	/** Actions with at least one operation that accepts (probe call) at least one of the source rows. */
	UE_API void GetActions(TArray<UE::Editor::DataStorage::RowHandle>& OutActions, UE::Editor::DataStorage::FRowHandleArrayView SourceRows) const;

	/** The first of the named actions with an operation that accepts the source row, if any. */
	UE_API UE::Editor::DataStorage::RowHandle GetDefaultAction(UE::Editor::DataStorage::RowHandle SourceRow,
		TConstArrayView<FName> PreferredActions) const;

	/** The action's operations that accept the source row, in the order they're tried. For picking one, e.g. Open With. */
	UE_API void GetOperations(TArray<UE::Editor::DataStorage::RowHandle>& OutOperations, UE::Editor::DataStorage::RowHandle Action,
		UE::Editor::DataStorage::RowHandle SourceRow) const;

	/** The operation's label, or its name if it has none. */
	UE_API FText GetOperationLabel(UE::Editor::DataStorage::RowHandle Operation) const;

	/**
	 * Checks whether the action can run for each source row, without changing anything.
	 * @param Operation Only this operation of the action, instead of the first that can run.
	 */
	UE_API void Test(TArray<UE::Editor::DataStorage::Actions::FRowOutcome>& OutResults, UE::Editor::DataStorage::RowHandle Action,
		UE::Editor::DataStorage::FRowHandleArrayView SourceRows,
		UE::Editor::DataStorage::RowHandle Operation = UE::Editor::DataStorage::InvalidRowHandle) const;

	/**
	 * Runs the action on the source rows that pass Test.
	 * @param Options Tags added to each input row, e.g. FDeletionForceTag.
	 * @param Operation Only this operation of the action, instead of the first that can run.
	 */
	UE_API UE::Editor::DataStorage::Actions::FReport Apply(UE::Editor::DataStorage::RowHandle Action,
		UE::Editor::DataStorage::FRowHandleArrayView SourceRows, TConstArrayView<const UScriptStruct*> Options = {},
		UE::Editor::DataStorage::RowHandle Operation = UE::Editor::DataStorage::InvalidRowHandle) const;

	/** The operation system that carries out the action. */
	UE_API UOperationSystem* GetOperationSystem(UE::Editor::DataStorage::RowHandle Action) const;

private:
	void RegisterStandardActions();

	UE::Editor::DataStorage::ICoreProvider* StoragePtr = nullptr;
	UE::Editor::DataStorage::TableHandle ActionTable = UE::Editor::DataStorage::InvalidTableHandle;
	TArray<UE::Editor::DataStorage::RowHandle> ActionRows;
	TMap<FName, UE::Editor::DataStorage::RowHandle> ActionsByName;
};

#undef UE_API
