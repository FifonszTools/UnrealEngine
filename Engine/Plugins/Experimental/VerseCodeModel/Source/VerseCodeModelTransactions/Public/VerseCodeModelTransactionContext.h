// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/VersePath.h"
#include "Delegates/Delegate.h"
#include "Misc/CoreMiscDefines.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "UObject/WeakObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

#define UE_API VERSECODEMODELTRANSACTIONS_API

class FVerseEditScope;
class FVerseCodeModel;
class UObject;

namespace UE::VerseCodeModel::Transactions::Private
{
class FClassChange;
struct FHistoryPass;
}

/**
 * What undo records the edits of one code model with: the scopes open on it, and the object the editor's undo buffer
 * files their records under. The editor's own lives in UVerseCodeModelTransactionSubsystem; a test makes one over a code
 * model of its own and passes it to FVerseEditScope.
 */
class FVerseCodeModelTransactionContext : public TSharedFromThis<FVerseCodeModelTransactionContext>
{
private:
	struct FPrivateToken
	{
		explicit FPrivateToken() = default;
	};

public:
	/**
	 * Always shared: the records it stores hold it weakly, and expire once it is gone.
	 * @param InUndoTarget	The object the editor's undo buffer files the records under, and tells once it has applied them.
	 */
	[[nodiscard]] UE_API static TSharedRef<FVerseCodeModelTransactionContext> Create(FVerseCodeModel& InCodeModel, UObject& InUndoTarget);

	UE_API FVerseCodeModelTransactionContext(FPrivateToken, FVerseCodeModel& InCodeModel, UObject& InUndoTarget);

	UE_API ~FVerseCodeModelTransactionContext();

	UE_NONCOPYABLE(FVerseCodeModelTransactionContext)

	/** The code model whose edits the context records. */
	UE_API const FVerseCodeModel& GetCodeModel() const;

	UE_API FVerseCodeModel& GetMutableCodeModel();

	/**
	 * The object the editor's undo buffer files the records under; null once it is gone. For a record of something
	 * beside the model's classes that belongs in the same transaction as theirs.
	 */
	UE_API UObject* GetUndoTarget() const;

	/**
	 * Raised as a FVerseEditScope opens on a class, once the scope has captured it: what a listener does to the
	 * class here, such as a generator authoring a class it generated, is recorded with the edit and undone with it.
	 * An edit made on the class with no scope around it raises nothing.
	 */
	UE_API TMulticastDelegate<void(const UE::Core::FVersePath&)>& OnClassChangeOpening();

private:
	friend class FVerseEditScope;

	friend class UE::VerseCodeModel::Transactions::Private::FClassChange;

	void HandleClassAboutToChange(const UE::Core::FVersePath& ClassVersePath);

	/** The open scopes follow a class to its new path, where its state is captured when they close. */
	void HandleClassRenamed(const UE::Core::FVersePath& OldVersePath, const UE::Core::FVersePath& NewVersePath);

	/** What the records of the undo or redo being applied share, started by the first of them. */
	UE::VerseCodeModel::Transactions::Private::FHistoryPass& BeginHistoryPass();

	/** Ends the pass once the editor has applied every record of the undo or redo. */
	void HandleHistoryApplied();

	FVerseCodeModel& CodeModel;

	TWeakObjectPtr<UObject> UndoTarget;

	TMulticastDelegate<void(const UE::Core::FVersePath&)> ClassChangeOpeningEvent;

	/** Innermost last. A class a rename reaches while one is open joins the innermost. */
	TArray<FVerseEditScope*> OpenScopes;

	/** The scope putting its classes back, while it does: what that changes is not an edit for the open scopes to capture. */
	FVerseEditScope* RollingBackScope = nullptr;

	/** Null between two undos or redos. */
	TUniquePtr<UE::VerseCodeModel::Transactions::Private::FHistoryPass> HistoryPass;

	/** Whether the undo target tells when an undo or redo has been applied: without it, a pass ends with the record that began it. */
	bool bHearsHistoryApplied = false;
};

#undef UE_API
