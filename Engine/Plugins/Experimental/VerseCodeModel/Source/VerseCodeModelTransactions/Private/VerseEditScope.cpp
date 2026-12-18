// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseEditScope.h"

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "CoreGlobals.h"
#include "Misc/ITransaction.h"
#include "Misc/Optional.h"
#include "Api/VerseCodeModelEvent.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "ScopedTransaction.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/Object.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelLog.h"
#include "VerseCodeModelSerialization.h"
#include "VerseCodeModelTransactionChange.h"
#include "VerseCodeModelTransactionContext.h"
#include "VerseCodeModelTransactionSubsystem.h"

#define LOCTEXT_NAMESPACE "VerseEditScope"

struct FVerseEditScope::FState
{
	struct FEntry
	{
		UE::Core::FVersePath ClassVersePath;

		/** The class as it stood when the scope first reached it. Unset when there was none: the edit adds the class, and undoing it removes the class. */
		TOptional<FVerseCodeModelSavedClass> Before;
	};

	struct FModuleEntry
	{
		UE::Core::FVersePath ModuleVersePath;

		/** The module's own members as they stood when the scope first reached it. */
		FVerseCodeModelSavedModule Before;
	};

	/** The class the scope was opened on first, then every class the edit reached while it was open. */
	TArray<FEntry> Entries;

	/** As Entries, for the modules whose own members the edit reached. */
	TArray<FModuleEntry> ModuleEntries;

	/** The paths a captured class had before a rename during the action: announcements of them are the class's own. */
	TArray<UE::Core::FVersePath> FormerVersePaths;
};

FVerseEditScope::FVerseEditScope(const TSharedRef<FVerseCodeModelTransactionContext>& InTransactions, const UE::Core::FVersePath& ClassVersePath, const FText& Description)
	: Transaction(MakeUnique<FScopedTransaction>(Description))
	, Transactions(InTransactions)
{
	Open(ClassVersePath);
}

FVerseEditScope::FVerseEditScope(const UE::Core::FVersePath& ClassVersePath, const FText& Description)
	: Transaction(MakeUnique<FScopedTransaction>(Description))
	, Transactions(UVerseCodeModelTransactionSubsystem::FindEditorTransactions().Pin())
{
	Open(ClassVersePath);
}

FVerseEditScope::FVerseEditScope(TSharedPtr<FVerseCodeModelTransactionContext> InTransactions, const UE::Core::FVersePath& ClassVersePath)
	: Transactions(MoveTemp(InTransactions))
{
	Open(ClassVersePath);
}

FVerseEditScope FVerseEditScope::JoinOpenTransaction(const TSharedRef<FVerseCodeModelTransactionContext>& InTransactions, const UE::Core::FVersePath& ClassVersePath)
{
	return FVerseEditScope(TSharedPtr<FVerseCodeModelTransactionContext>(InTransactions), ClassVersePath);
}

FVerseEditScope FVerseEditScope::JoinOpenTransaction(const UE::Core::FVersePath& ClassVersePath)
{
	return FVerseEditScope(UVerseCodeModelTransactionSubsystem::FindEditorTransactions().Pin(), ClassVersePath);
}

void FVerseEditScope::Open(const UE::Core::FVersePath& ClassVersePath)
{
	if (!Transactions.IsValid())
	{
		return;
	}

	State = MakeUnique<FState>();
	Transactions->CodeModel.Event().HoldModelEdited();
	Transactions->OpenScopes.Add(this);
	if (!AppendModule(ClassVersePath))
	{
		AppendClass(ClassVersePath);
	}

	// After the capture: what a listener does to the class is recorded with the edit, and undone with it.
	if (ClassVersePath.IsValid())
	{
		Transactions->ClassChangeOpeningEvent.Broadcast(ClassVersePath);
	}
}

void FVerseEditScope::AppendClass(const UE::Core::FVersePath& ClassVersePath)
{
	if (!State.IsValid() || !ClassVersePath.IsValid())
	{
		return;
	}

	// Inside a scope that contains nested failures, a nested scope snapshots each class itself, so it can put back
	// only its own part when it fails.
	const bool bOwnSnapshots = IsInsideContainingScope();
	for (const FVerseEditScope* OpenScope : Transactions->OpenScopes)
	{
		if (bOwnSnapshots && OpenScope != this)
		{
			continue;
		}
		for (const FState::FEntry& Entry : OpenScope->State->Entries)
		{
			if (Entry.ClassVersePath == ClassVersePath)
			{
				return;
			}
		}
	}

	State->Entries.Add(FState::FEntry{ ClassVersePath, UE::VerseCodeModel::Transactions::Private::CaptureClass(Transactions->CodeModel, ClassVersePath) });
}

bool FVerseEditScope::AppendModule(const UE::Core::FVersePath& ModuleVersePath)
{
	if (!State.IsValid() || !ModuleVersePath.IsValid())
	{
		return false;
	}

	// As AppendClass: one snapshot per action, unless a containing scope has each nested scope keep its own.
	const bool bOwnSnapshots = IsInsideContainingScope();
	for (const FVerseEditScope* OpenScope : Transactions->OpenScopes)
	{
		if (bOwnSnapshots && OpenScope != this)
		{
			continue;
		}
		for (const FState::FModuleEntry& Entry : OpenScope->State->ModuleEntries)
		{
			if (Entry.ModuleVersePath == ModuleVersePath)
			{
				return true;
			}
		}
	}

	TOptional<FVerseCodeModelSavedModule> Before = UE::VerseCodeModel::Transactions::Private::CaptureModule(Transactions->CodeModel, ModuleVersePath);
	if (!Before.IsSet())
	{
		return false;
	}

	State->ModuleEntries.Add(FState::FModuleEntry{ ModuleVersePath, MoveTemp(Before.GetValue()) });
	return true;
}

void FVerseEditScope::FollowRename(const UE::Core::FVersePath& OldVersePath, const UE::Core::FVersePath& NewVersePath)
{
	if (!State.IsValid())
	{
		return;
	}

	for (FState::FEntry& Entry : State->Entries)
	{
		if (Entry.ClassVersePath == OldVersePath)
		{
			Entry.ClassVersePath = NewVersePath;
			State->FormerVersePaths.AddUnique(OldVersePath);
		}
	}
}

FVerseEditScope::~FVerseEditScope()
{
	if (!State.IsValid())
	{
		return;
	}

	// Whichever scope of the context closes last closes the action, even when an enclosing one is destroyed first.
	const int32 Depth = Transactions->OpenScopes.Find(this);
	Transactions->OpenScopes.Remove(this);
	if (!Transactions->OpenScopes.IsEmpty())
	{
		MergeInto(*Transactions->OpenScopes[FMath::Max(Depth - 1, 0)]);

		// The scope merged into holds the announcements too, so nothing comes back here.
		const TArray<UE::Core::FVersePath> Held = Transactions->CodeModel.Event().ReleaseModelEdited();
		check(Held.IsEmpty());
		return;
	}

	Close();
}

bool FVerseEditScope::IsInsideContainingScope() const
{
	return Transactions.IsValid() && Transactions->OpenScopes.ContainsByPredicate([this](const FVerseEditScope* OpenScope)
	{
		return OpenScope != this && OpenScope->bContainsNestedFailures;
	});
}

void FVerseEditScope::ContainNestedFailures()
{
	bContainsNestedFailures = true;
}

void FVerseEditScope::MergeInto(FVerseEditScope& Outer)
{
	// Called once this scope has left OpenScopes, so the containing scope is among those still open.
	const bool bContained = Transactions->OpenScopes.ContainsByPredicate([](const FVerseEditScope* OpenScope) { return OpenScope->bContainsNestedFailures; });
	if (bContained && bFailed)
	{
		TArray<UE::Core::FVersePath> NotRestoredModules;
		RollBack(NotRestoredModules);
		bFailed = false;
	}
	if (bContained)
	{
		// An open scope that reached the class first holds the older snapshot, which is the one to keep.
		State->Entries.RemoveAll([this](const FState::FEntry& Entry)
		{
			return Transactions->OpenScopes.ContainsByPredicate([&Entry](const FVerseEditScope* OpenScope)
			{
				return OpenScope->State->Entries.ContainsByPredicate([&Entry](const FState::FEntry& Other) { return Other.ClassVersePath == Entry.ClassVersePath; });
			});
		});
	}
	if (bContained)
	{
		State->ModuleEntries.RemoveAll([this](const FState::FModuleEntry& Entry)
		{
			return Transactions->OpenScopes.ContainsByPredicate([&Entry](const FVerseEditScope* OpenScope)
			{
				return OpenScope->State->ModuleEntries.ContainsByPredicate([&Entry](const FState::FModuleEntry& Other) { return Other.ModuleVersePath == Entry.ModuleVersePath; });
			});
		});
	}
	Outer.State->Entries.Append(MoveTemp(State->Entries));
	Outer.State->ModuleEntries.Append(MoveTemp(State->ModuleEntries));
	for (const UE::Core::FVersePath& FormerVersePath : State->FormerVersePaths)
	{
		Outer.State->FormerVersePaths.AddUnique(FormerVersePath);
	}

	// The transaction this scope opened stays open until the action closes, which records into it: a scope that only
	// joined, with none open, would otherwise close with nothing to record into.
	if (Transaction.IsValid() && !Outer.Transaction.IsValid())
	{
		Outer.Transaction = MoveTemp(Transaction);
	}

	if (bFailed)
	{
		Outer.Fail(Refusal);
	}
}

void FVerseEditScope::Close()
{
	FVerseCodeModel& CodeModel = Transactions->CodeModel;
	TArray<UE::Core::FVersePath> ChangedModules;
	TArray<UE::Core::FVersePath> Changed = bFailed ? RollBack(ChangedModules) : Record(ChangedModules);

	// What the model announced on its own while the action was open, such as a class it took out or renamed, is
	// announced with the rest, each class once; a captured class the action left as it was is not, under any path it had.
	for (const UE::Core::FVersePath& HeldVersePath : CodeModel.Event().ReleaseModelEdited())
	{
		const bool bCaptured = State->FormerVersePaths.Contains(HeldVersePath)
			|| State->Entries.ContainsByPredicate([&HeldVersePath](const FState::FEntry& Entry) { return Entry.ClassVersePath == HeldVersePath; });
		if (!bCaptured && !ChangedModules.Contains(HeldVersePath))
		{
			Changed.AddUnique(HeldVersePath);
		}
	}

	// After every record is stored: a listener may open a scope of its own, which must not interleave with this one.
	for (const UE::Core::FVersePath& ClassVersePath : Changed)
	{
		CodeModel.Event().NotifyModelEdited(ClassVersePath);
	}
	for (const UE::Core::FVersePath& ModuleVersePath : ChangedModules)
	{
		CodeModel.Event().NotifyModelEdited(ModuleVersePath);
	}
}

TArray<UE::Core::FVersePath> FVerseEditScope::Record(TArray<UE::Core::FVersePath>& OutChangedModules)
{
	FVerseCodeModel& CodeModel = Transactions->CodeModel;
	UObject* UndoTarget = Transactions->UndoTarget.Get();
	const bool bRecording = GUndo != nullptr && UndoTarget != nullptr;

	TArray<UE::Core::FVersePath> Changed;
	for (FState::FEntry& Entry : State->Entries)
	{
		TOptional<FVerseCodeModelSavedClass> After = UE::VerseCodeModel::Transactions::Private::CaptureClass(CodeModel, Entry.ClassVersePath);
		if (After == Entry.Before)
		{
			continue;
		}

		Changed.AddUnique(Entry.ClassVersePath);
		if (bRecording)
		{
			GUndo->StoreUndo(UndoTarget, MakeUnique<UE::VerseCodeModel::Transactions::Private::FClassChange>(
				Transactions, Entry.ClassVersePath, MoveTemp(Entry.Before), MoveTemp(After), CodeModel.GetProgramGeneration()));
		}
	}

	for (FState::FModuleEntry& Entry : State->ModuleEntries)
	{
		TOptional<FVerseCodeModelSavedModule> After = UE::VerseCodeModel::Transactions::Private::CaptureModule(CodeModel, Entry.ModuleVersePath);
		if (!After.IsSet())
		{
			UE_LOGF(LogVerseCodeModel, Log, "The module '%ls' is gone from the code model at the end of the action, so no undo record is taken of its members.", *Entry.ModuleVersePath);
			continue;
		}
		if (After.GetValue() == Entry.Before)
		{
			continue;
		}

		OutChangedModules.AddUnique(Entry.ModuleVersePath);
		if (bRecording)
		{
			GUndo->StoreUndo(UndoTarget, MakeUnique<UE::VerseCodeModel::Transactions::Private::FModuleChange>(
				Transactions, Entry.ModuleVersePath, MoveTemp(Entry.Before), MoveTemp(After.GetValue()), CodeModel.GetProgramGeneration()));
		}
	}
	return Changed;
}

TArray<UE::Core::FVersePath> FVerseEditScope::RollBack(TArray<UE::Core::FVersePath>& OutChangedModules)
{
	FVerseCodeModel& CodeModel = Transactions->CodeModel;
	const TGuardValue<FVerseEditScope*> RollingBack(Transactions->RollingBackScope, this);

	// Latest first: each entry is restored over the state it was captured in, which the later entries changed.
	TArray<UE::Core::FVersePath> NotRestored;
	// The entries follow a class moved aside by themselves, as they follow any rename made while rolling back.
	TMap<UE::Core::FVersePath, UE::Core::FVersePath> MovedAside;
	for (int32 Index = State->Entries.Num() - 1; Index >= 0; --Index)
	{
		// A copy: renaming the class back moves the entry's own path under the restore.
		const UE::Core::FVersePath ClassVersePath = State->Entries[Index].ClassVersePath;
		const TOptional<FVerseCodeModelSavedClass>& Before = State->Entries[Index].Before;
		const TOptional<FVerseCodeModelSavedClass> Current = UE::VerseCodeModel::Transactions::Private::CaptureClass(CodeModel, ClassVersePath);
		MovedAside.Reset();
		if (!(Current == Before) && !UE::VerseCodeModel::Transactions::Private::RestoreClass(CodeModel, ClassVersePath, Current, Before, MovedAside))
		{
			NotRestored.AddUnique(State->Entries[Index].ClassVersePath);
		}
	}

	// After the classes: putting a class back under its name respells whoever names it, a module's members included, and
	// the module's own snapshot is what its members go back to.
	for (int32 Index = State->ModuleEntries.Num() - 1; Index >= 0; --Index)
	{
		const FState::FModuleEntry& Entry = State->ModuleEntries[Index];
		const TOptional<FVerseCodeModelSavedModule> Current = UE::VerseCodeModel::Transactions::Private::CaptureModule(CodeModel, Entry.ModuleVersePath);
		if (!Current.IsSet()
			|| (!(Current.GetValue() == Entry.Before) && !UE::VerseCodeModel::Transactions::Private::RestoreModule(CodeModel, Entry.ModuleVersePath, Entry.Before)))
		{
			OutChangedModules.AddUnique(Entry.ModuleVersePath);
		}
	}
	return NotRestored;
}

bool FVerseEditScope::IsOpen() const
{
	return State.IsValid();
}

FVerseCodeModel* FVerseEditScope::GetMutableCodeModel() const
{
	return Transactions.IsValid() ? &Transactions->CodeModel : nullptr;
}

FVerseCodeModelClass* FVerseEditScope::GetMutableClass(const UE::Core::FVersePath& ClassVersePath)
{
	if (!IsOpen())
	{
		return nullptr;
	}

	// The model holds the class it hands out until a build or RemoveClass, neither of which happens inside the action
	// unless the action does it.
	FVerseCodeModelClass* Class = Transactions->CodeModel.FindClass(ClassVersePath).Pin().Get();
	if (Class != nullptr)
	{
		AppendClass(Class->GetVersePath());
	}
	return Class;
}

FVerseCodeModelVerseModule* FVerseEditScope::GetMutableModule(const UE::Core::FVersePath& ModuleVersePath)
{
	if (!IsOpen() || !AppendModule(ModuleVersePath))
	{
		return nullptr;
	}

	return Transactions->CodeModel.FindModule(ModuleVersePath).Pin().Get();
}

FVerseCodeModelNode* FVerseEditScope::FindMutable(const FVerseCodeModelNodePath& Path)
{
	if (FVerseCodeModelClass* Root = GetMutableClass(Path.RootVersePath))
	{
		FVerseCodeModelNode* Node = Root->FindMutableDescendant(Path);
		return Node != nullptr && Node->GetOwningClass() == Root ? Node : nullptr;
	}

	FVerseCodeModelVerseModule* Module = GetMutableModule(Path.RootVersePath);
	FVerseCodeModelNode* Node = Module != nullptr ? Module->FindMutableDescendant(Path) : nullptr;
	return Node != nullptr && Node->GetOwningScope() == Module ? Node : nullptr;
}

void FVerseEditScope::Touch(const UE::Core::FVersePath& ClassVersePath)
{
	AppendClass(ClassVersePath);
}

void FVerseEditScope::Fail(const FText& Reason)
{
	if (!bFailed)
	{
		bFailed = true;
		Refusal = Reason.IsEmpty() ? LOCTEXT("NoReason", "The edit was refused.") : Reason;
	}
}

bool FVerseEditScope::Check(bool bSucceeded, const FText& Fallback)
{
	if (!bSucceeded)
	{
		Fail(Fallback);
	}

	return bSucceeded;
}

bool FVerseEditScope::Check(const FVerseCodeModelResult& Result)
{
	if (!Result.bOk)
	{
		Fail(Result.Reason);
	}

	return Result.bOk;
}

bool FVerseEditScope::HasFailed() const
{
	return bFailed;
}

const FText& FVerseEditScope::GetRefusal() const
{
	return Refusal;
}

#undef LOCTEXT_NAMESPACE
