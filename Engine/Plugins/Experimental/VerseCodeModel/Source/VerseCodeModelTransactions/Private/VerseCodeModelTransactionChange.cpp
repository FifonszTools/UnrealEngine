// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseCodeModelTransactionChange.h"

#include "Api/VerseCodeModelEvent.h"
#include "Api/VerseCodeModelQuery.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"
#include "UObject/Object.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelLog.h"
#include "VerseCodeModelTransactionContext.h"

namespace UE::VerseCodeModel::Transactions::Private
{

TOptional<FVerseCodeModelSavedClass> CaptureClass(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ClassVersePath)
{
	const TSharedPtr<const FVerseCodeModelClass> Class = CodeModel.FindClass(ClassVersePath).Pin();
	if (!Class.IsValid())
	{
		return TOptional<FVerseCodeModelSavedClass>();
	}

	return UE::VerseCodeModel::Serialization::Save(*Class);
}

FClassChange::FClassChange(
	TWeakPtr<FVerseCodeModelTransactionContext> InTransactions,
	UE::Core::FVersePath InClassVersePath,
	TOptional<FVerseCodeModelSavedClass> InRestore,
	TOptional<FVerseCodeModelSavedClass> InExpected,
	uint32 InProgramGeneration)
	: Transactions(MoveTemp(InTransactions))
	, ClassVersePath(MoveTemp(InClassVersePath))
	, Restore(MoveTemp(InRestore))
	, Expected(MoveTemp(InExpected))
	, ProgramGeneration(InProgramGeneration)
{
}

/** Where the class is now: the path the snapshot of its current state was taken at, or the scope's when it has none. */
static const UE::Core::FVersePath& GetCurrentVersePath(const TOptional<FVerseCodeModelSavedClass>& Expected, const UE::Core::FVersePath& ClassVersePath)
{
	return Expected.IsSet() ? Expected->GetVersePath() : ClassVersePath;
}

bool RestoreClass(FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ClassVersePath, const TOptional<FVerseCodeModelSavedClass>& Current, const TOptional<FVerseCodeModelSavedClass>& Restore,
	TMap<UE::Core::FVersePath, UE::Core::FVersePath>& MovedAside)
{
	// Not the scope's path: a rename moved the class since, and a swap's middle step opened on a name nothing has now.
	// Nor that path when the class was moved out of the way of one restored before it.
	UE::Core::FVersePath CurrentVersePath = GetCurrentVersePath(Current, ClassVersePath);
	MovedAside.RemoveAndCopyValue(UE::Core::FVersePath(CurrentVersePath), CurrentVersePath);

	TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(CurrentVersePath).Pin();
	if (!Restore.IsSet())
	{
		if (Class.IsValid() && !CodeModel.RemoveClass(CurrentVersePath))
		{
			UE_LOGF(LogVerseCodeModel, Warning, "'%ls' could not be taken out by the transaction.", *CurrentVersePath);
			return false;
		}
		return true;
	}

	const UE::Core::FVersePath& RestoredVersePath = Restore->GetVersePath();

	// A class RemoveClass took out is gone to FindClass until its save; undoing the removal brings it back.
	if (!Class.IsValid())
	{
		Class = CodeModel.RestoreRemovedClass(RestoredVersePath).Pin();
	}

	// One added to a file of its own was forgotten outright, leaving nothing to restore: a fresh add stands in,
	// and the saved form loaded below makes it the class it was, file and members alike.
	if (!Class.IsValid())
	{
		Class = CodeModel.AddClass(RestoredVersePath).Pin();
	}

	// Through the model, which moves the instance and what is keyed by its path; the saved form puts the rest back.
	if (!Class.IsValid())
	{
		UE_LOGF(LogVerseCodeModel, Warning, "'%ls' is no longer in the code model, so the transaction has nothing to put back.", *ClassVersePath);
		return false;
	}
	if (Class->GetVersePath() != RestoredVersePath)
	{
		// The class of another record may still hold the name, as after two classes swapped names in one action: it waits
		// under a name nothing has until its own record puts it back. Not the class itself, which FindClass also answers
		// at the path it was built under.
		const TSharedPtr<FVerseCodeModelClass> Occupant = CodeModel.Held().FindClass(RestoredVersePath).Pin();
		if (Occupant.IsValid() && Occupant != Class && Occupant->GetVersePath() == RestoredVersePath)
		{
			UE::Core::FVersePath AsideVersePath;
			for (int32 Index = 0; !AsideVersePath.IsValid() && Index < 1000; ++Index)
			{
				const FName AsideName(*FString::Printf(TEXT("vcm_moved_aside_%d"), Index));
				if (!CodeModel.Query().HasVersePath(MakeChildVersePath(GetVersePathParent(RestoredVersePath), AsideName)))
				{
					AsideVersePath = CodeModel.RenameClass(RestoredVersePath, AsideName);
				}
			}

			if (AsideVersePath.IsValid())
			{
				MovedAside.Add(RestoredVersePath, AsideVersePath);
			}
		}
	}
	if (Class->GetVersePath() != RestoredVersePath && !CodeModel.RenameClass(Class->GetVersePath(), FName(*GetVersePathLeaf(RestoredVersePath))).IsValid())
	{
		UE_LOGF(LogVerseCodeModel, Warning, "'%ls' could not be renamed back to '%ls' by the transaction.", *Class->GetVersePath(), *RestoredVersePath);
		return false;
	}
	if (!UE::VerseCodeModel::Serialization::Load(*Restore, *Class))
	{
		UE_LOGF(LogVerseCodeModel, Warning, "'%ls' could not be put back by the transaction.", *ClassVersePath);
		return false;
	}

	return true;
}

TUniquePtr<FChange> FClassChange::Execute(UObject* Object)
{
	const TSharedPtr<FVerseCodeModelTransactionContext> PinnedTransactions = Transactions.Pin();
	if (!PinnedTransactions.IsValid())
	{
		UE_LOGF(LogVerseCodeModel, Warning, "No code model to put '%ls' back into.", *ClassVersePath);
	}
	else
	{
		FHistoryPass& Pass = PinnedTransactions->BeginHistoryPass();
		if (RestoreClass(PinnedTransactions->CodeModel, ClassVersePath, Expected, Restore, Pass.MovedAside) && Restore.IsSet())
		{
			PinnedTransactions->CodeModel.Event().NotifyModelEdited(Restore->GetVersePath());
		}

		if (!PinnedTransactions->bHearsHistoryApplied)
		{
			PinnedTransactions->HandleHistoryApplied();
		}
	}

	return MakeUnique<FClassChange>(Transactions, ClassVersePath, Expected, Restore, ProgramGeneration);
}

bool FClassChange::HasExpired(UObject* Object) const
{
	const TSharedPtr<FVerseCodeModelTransactionContext> PinnedTransactions = Transactions.Pin();
	if (!PinnedTransactions.IsValid() || PinnedTransactions->CodeModel.GetProgramGeneration() != ProgramGeneration)
	{
		return true;
	}

	// Against the class as it was before the undo or redo being applied reached it, when it has: a record applied
	// before this one may have respelled the class, or moved it aside, and that is not a change made since the record.
	const UE::Core::FVersePath& CurrentVersePath = GetCurrentVersePath(Expected, ClassVersePath);
	if (PinnedTransactions->HistoryPass.IsValid())
	{
		if (const TOptional<FVerseCodeModelSavedClass>* Before = PinnedTransactions->HistoryPass->StatesBefore.Find(CurrentVersePath))
		{
			return !(*Before == Expected);
		}
	}

	return !(CaptureClass(PinnedTransactions->CodeModel, CurrentVersePath) == Expected);
}

FString FClassChange::ToString() const
{
	return FString::Printf(TEXT("Verse class edit: %s"), *ClassVersePath);
}

TOptional<FVerseCodeModelSavedModule> CaptureModule(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ModuleVersePath)
{
	// Choice: by kind first. An edit scope asks this of every path it is opened on, most of them classes, and FindModule
	// makes the module's node when the model does not hold it yet.
	if (CodeModel.Query().GetVersePathKind(ModuleVersePath) != EVersePathKind::Module)
	{
		return TOptional<FVerseCodeModelSavedModule>();
	}

	const TSharedPtr<const FVerseCodeModelVerseModule> Module = CodeModel.FindModule(ModuleVersePath).Pin();
	if (!Module.IsValid())
	{
		return TOptional<FVerseCodeModelSavedModule>();
	}

	return UE::VerseCodeModel::Serialization::Save(*Module);
}

bool RestoreModule(FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ModuleVersePath, const FVerseCodeModelSavedModule& Restore)
{
	const TSharedPtr<FVerseCodeModelVerseModule> Module = CodeModel.FindModule(ModuleVersePath).Pin();
	if (!Module.IsValid())
	{
		UE_LOGF(LogVerseCodeModel, Warning, "The module '%ls' is no longer in the code model, so the transaction has nothing to put back.", *ModuleVersePath);
		return false;
	}
	if (!UE::VerseCodeModel::Serialization::Load(Restore, *Module))
	{
		UE_LOGF(LogVerseCodeModel, Warning, "The module '%ls' could not be put back by the transaction.", *ModuleVersePath);
		return false;
	}

	return true;
}

FModuleChange::FModuleChange(
	TWeakPtr<FVerseCodeModelTransactionContext> InTransactions,
	UE::Core::FVersePath InModuleVersePath,
	FVerseCodeModelSavedModule InRestore,
	FVerseCodeModelSavedModule InExpected,
	uint32 InProgramGeneration)
	: Transactions(MoveTemp(InTransactions))
	, ModuleVersePath(MoveTemp(InModuleVersePath))
	, Restore(MoveTemp(InRestore))
	, Expected(MoveTemp(InExpected))
	, ProgramGeneration(InProgramGeneration)
{
}

TUniquePtr<FChange> FModuleChange::Execute(UObject* Object)
{
	const TSharedPtr<FVerseCodeModelTransactionContext> PinnedTransactions = Transactions.Pin();
	if (!PinnedTransactions.IsValid())
	{
		UE_LOGF(LogVerseCodeModel, Warning, "No code model to put the module '%ls' back into.", *ModuleVersePath);
	}
	else if (RestoreModule(PinnedTransactions->GetMutableCodeModel(), ModuleVersePath, Restore))
	{
		PinnedTransactions->GetMutableCodeModel().Event().NotifyModelEdited(ModuleVersePath);
	}

	return MakeUnique<FModuleChange>(Transactions, ModuleVersePath, Expected, Restore, ProgramGeneration);
}

bool FModuleChange::HasExpired(UObject* Object) const
{
	const TSharedPtr<FVerseCodeModelTransactionContext> PinnedTransactions = Transactions.Pin();
	if (!PinnedTransactions.IsValid() || PinnedTransactions->GetCodeModel().GetProgramGeneration() != ProgramGeneration)
	{
		return true;
	}

	const TOptional<FVerseCodeModelSavedModule> Current = CaptureModule(PinnedTransactions->GetCodeModel(), ModuleVersePath);
	return !Current.IsSet() || !(Current.GetValue() == Expected);
}

FString FModuleChange::ToString() const
{
	return FString::Printf(TEXT("Verse module edit: %s"), *ModuleVersePath);
}

} // namespace UE::VerseCodeModel::Transactions::Private
