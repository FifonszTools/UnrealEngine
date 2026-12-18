// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/VersePath.h"
#include "Internationalization/Text.h"
#include "Misc/CoreMiscDefines.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "VerseCodeModelResult.h"

#define UE_API VERSECODEMODELTRANSACTIONS_API

class FScopedTransaction;
class FVerseCodeModel;
class FVerseCodeModelClass;
class FVerseCodeModelTransactionContext;
class FVerseCodeModelVerseModule;

/**
 * One user action on the classes of a code model: one undo entry, one OnModelEdited per class that changed, a reason
 * when the action is refused, and every class it touched put back when it fails.
 *
 * The same holds for the own data members and functions of a module the model holds: the scope captures the module it
 * was opened on, each module handed out by GetMutableModule or FindMutable, and announces each one that changed once
 * through OnModelEdited when the action closes. A module's classes are captured as classes, each on its own. Adding
 * and removing a module is not recorded: a module that is not there at one end of the action is left as the action
 * left it.
 *
 * The scope captures each class the first time the action reaches it: the class it was opened on, each class handed
 * out by GetMutableClass or FindMutable, each class Touch names, and each class the model announces through
 * OnClassAboutToChange while the scope is open. When the last scope open on a context closes, every captured class that
 * changed is recorded for undo, while an editor transaction is open, and announced once through OnModelEdited, whether
 * or not undo is recording. A scope that closes while another is open on the same context hands what it captured, its
 * failure and the transaction it opened to that scope: only the last to close records, announces or rolls back.
 *
 * While any scope is open on a code model, the model's OnModelEdited is held, the model's own announcements included,
 * and released when the action closes: a scope kept open for a long gesture, such as a slider drag, delays every
 * announcement on that model until the gesture ends.
 *
 * Callers do not announce edits themselves: the scope is the one place that does.
 *
 * Opening announces the class through FVerseCodeModelTransactionContext::OnClassChangeOpening, once it is captured.
 */
class FVerseEditScope
{
public:
	/**
	 * Opens an editor transaction named Description and records the class's edits into it, on Transactions' code model.
	 * ClassVersePath may name a module instead, whose own members are then what the scope captures first.
	 */
	UE_API FVerseEditScope(const TSharedRef<FVerseCodeModelTransactionContext>& Transactions, const UE::Core::FVersePath& ClassVersePath, const FText& Description);

	/** As above, on the editor's code model and transactions. Does nothing outside the editor. */
	UE_API FVerseEditScope(const UE::Core::FVersePath& ClassVersePath, const FText& Description);

	/**
	 * A scope that joins the editor transaction already open, if any, instead of opening one. With none open, edits are
	 * still announced and rolled back on failure; nothing is recorded for undo.
	 */
	UE_API static FVerseEditScope JoinOpenTransaction(const TSharedRef<FVerseCodeModelTransactionContext>& Transactions, const UE::Core::FVersePath& ClassVersePath);

	/** As above, on the editor's code model and transactions. */
	UE_API static FVerseEditScope JoinOpenTransaction(const UE::Core::FVersePath& ClassVersePath);

	UE_API ~FVerseEditScope();

	UE_NONCOPYABLE(FVerseEditScope)

	/** Whether the scope has a code model to edit: false outside the editor for a scope on the editor's. */
	UE_API bool IsOpen() const;

	/** The code model the scope edits; null when it is not open. */
	UE_API FVerseCodeModel* GetMutableCodeModel() const;

	/**
	 * The class at ClassVersePath, captured for the action. Null when the model holds no such class. Valid until the
	 * scope closes, unless the action itself takes the class out.
	 */
	UE_API FVerseCodeModelClass* GetMutableClass(const UE::Core::FVersePath& ClassVersePath);

	/**
	 * The module at ModuleVersePath, its own members captured for the action. Null when the model holds no such module.
	 * Valid until the scope closes.
	 */
	UE_API FVerseCodeModelVerseModule* GetMutableModule(const UE::Core::FVersePath& ModuleVersePath);

	/**
	 * The node Path names, its root class or module captured for the action. Null when the path names nothing, for a
	 * node an inherited member step reaches: that node is the supertype's, so its edit would not be the root class's;
	 * and for a node of a class reached from a module root, which is the class's to capture.
	 * Paths are positional: one recorded before an insertion above its node names whatever took its place.
	 */
	UE_API FVerseCodeModelNode* FindMutable(const FVerseCodeModelNodePath& Path);

	template <typename TNodeClass>
	TNodeClass* FindMutableAs(const FVerseCodeModelNodePath& Path);

	/**
	 * Captures the class at ClassVersePath as it is now, for an edit the model does not announce before making it,
	 * such as RemoveClass. Without a class there, the capture is that it did not exist: rolling back removes one the
	 * action added.
	 */
	UE_API void Touch(const UE::Core::FVersePath& ClassVersePath);

	/**
	 * Refuses the action: when the outermost scope closes, every class the action touched is put back as it was and
	 * nothing is recorded or announced. The first reason given is kept.
	 */
	UE_API void Fail(const FText& Reason);

	/**
	 * Fails the action with Fallback unless bSucceeded, for a call that answers no reason of its own. Returns
	 * bSucceeded, so the call can be checked in line.
	 */
	UE_API bool Check(bool bSucceeded, const FText& Fallback);

	/** Fails the action with Result's reason unless it is ok. Returns whether it is, so a mutator's result can be checked in line. */
	UE_API bool Check(const FVerseCodeModelResult& Result);

	template <typename TNode>
	bool Check(const TVerseCodeModelNodeResult<TNode>& Result)
	{
		return Check(Result.ToResult());
	}

	UE_API bool HasFailed() const;

	/**
	 * Keeps the failures of the scopes nested in this one out of it: a nested scope that fails puts back only what it
	 * changed since it opened, and this scope goes on. For an action made of steps that may each be refused, such as a
	 * script that catches a tool's refusal and carries on; the action itself still fails through Fail.
	 */
	UE_API void ContainNestedFailures();

	/** Why the action failed; empty while it has not. */
	UE_API const FText& GetRefusal() const;

private:
	friend class FVerseCodeModelTransactionContext;

	struct FState;

	FVerseEditScope(TSharedPtr<FVerseCodeModelTransactionContext> InTransactions, const UE::Core::FVersePath& ClassVersePath);

	void Open(const UE::Core::FVersePath& ClassVersePath);

	void AppendClass(const UE::Core::FVersePath& ClassVersePath);

	/** Captures the module's own members, the first time the action reaches it. False for a path that names no module the model holds. */
	bool AppendModule(const UE::Core::FVersePath& ModuleVersePath);

	/** Moves the entry of the class at OldVersePath to NewVersePath, where the class now is. */
	void FollowRename(const UE::Core::FVersePath& OldVersePath, const UE::Core::FVersePath& NewVersePath);

	/** Hands the entries and the failure to Outer, which records and announces them when it closes. */
	void MergeInto(FVerseEditScope& Outer);

	/** Whether an open scope other than this one contains nested failures, so this one keeps snapshots of its own. */
	bool IsInsideContainingScope() const;

	/** As the outermost scope closes: puts back what changed when the action failed, records it otherwise, and announces it. */
	void Close();

	/**
	 * Stores an undo record per captured class and module that changed, while undo is recording. Returns the classes
	 * that changed, and adds the modules that did to OutChangedModules.
	 */
	TArray<UE::Core::FVersePath> Record(TArray<UE::Core::FVersePath>& OutChangedModules);

	/**
	 * Puts every captured class and module back as it was. Returns the classes that could not be put back, which stay
	 * changed, and adds the modules that could not to OutChangedModules.
	 */
	TArray<UE::Core::FVersePath> RollBack(TArray<UE::Core::FVersePath>& OutChangedModules);

	TUniquePtr<FScopedTransaction> Transaction;

	TSharedPtr<FVerseCodeModelTransactionContext> Transactions;

	TUniquePtr<FState> State;

	FText Refusal;

	bool bFailed = false;

	bool bContainsNestedFailures = false;
};

template <typename TNodeClass>
TNodeClass* FVerseEditScope::FindMutableAs(const FVerseCodeModelNodePath& Path)
{
	return CastNode<TNodeClass>(FindMutable(Path));
}

#undef UE_API
