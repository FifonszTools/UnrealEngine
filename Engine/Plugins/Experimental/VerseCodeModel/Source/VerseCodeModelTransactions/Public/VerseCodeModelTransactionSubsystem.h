// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Delegates/Delegate.h"
#include "EditorSubsystem.h"
#include "Templates/SharedPointer.h"

#include "VerseCodeModelTransactionSubsystem.generated.h"

#define UE_API VERSECODEMODELTRANSACTIONS_API

class FVerseCodeModelTransactionContext;

UCLASS(MinimalAPI)
class UVerseCodeModelTransactionSubsystem : public UEditorSubsystem
{
	GENERATED_BODY()

public:
	UE_API static UVerseCodeModelTransactionSubsystem* Get();

	UE_API FSimpleMulticastDelegate& OnHistoryApplied();

	UE_API virtual void Initialize(FSubsystemCollectionBase& Collection) override;

	UE_API virtual void Deinitialize() override;

	UE_API virtual void PostEditUndo() override;

	/**
	 * What undo records the editor's code model with, filing the records under this subsystem. Invalid outside the
	 * editor, and once the editor's code model is gone.
	 */
	UE_API TWeakPtr<FVerseCodeModelTransactionContext> GetEditorTransactions() const;

	/**
	 * GetEditorTransactions() of the editor's subsystem, and invalid where there is no subsystem. Pinned by the caller
	 * for the length of an edit, as GetEditorTransactions() is.
	 */
	UE_API static TWeakPtr<FVerseCodeModelTransactionContext> FindEditorTransactions();

private:
	FSimpleMulticastDelegate HistoryAppliedEvent;

	TSharedPtr<FVerseCodeModelTransactionContext> EditorTransactions;
};

#undef UE_API
