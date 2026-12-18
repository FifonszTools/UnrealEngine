// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseCodeModelTransactionContext.h"

#include "Templates/Casts.h"
#include "UObject/Object.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelLog.h"
#include "VerseCodeModelTransactionChange.h"
#include "VerseCodeModelTransactionSubsystem.h"
#include "VerseEditScope.h"

TSharedRef<FVerseCodeModelTransactionContext> FVerseCodeModelTransactionContext::Create(FVerseCodeModel& InCodeModel, UObject& InUndoTarget)
{
	const TSharedRef<FVerseCodeModelTransactionContext> Context = MakeShared<FVerseCodeModelTransactionContext>(FPrivateToken{}, InCodeModel, InUndoTarget);

	// Bound weakly, so the context never has to unbind: the model may already be gone when the context goes, as the
	// editor's subsystems deinitialize in no set order.
	InCodeModel.Event().OnClassAboutToChange().AddSP(Context, &FVerseCodeModelTransactionContext::HandleClassAboutToChange);
	InCodeModel.Event().OnClassRenamed().AddSP(Context, &FVerseCodeModelTransactionContext::HandleClassRenamed);
	if (UVerseCodeModelTransactionSubsystem* Subsystem = Cast<UVerseCodeModelTransactionSubsystem>(&InUndoTarget))
	{
		Subsystem->OnHistoryApplied().AddSP(Context, &FVerseCodeModelTransactionContext::HandleHistoryApplied);
		Context->bHearsHistoryApplied = true;
	}
	return Context;
}

FVerseCodeModelTransactionContext::~FVerseCodeModelTransactionContext() = default;

UE::VerseCodeModel::Transactions::Private::FHistoryPass& FVerseCodeModelTransactionContext::BeginHistoryPass()
{
	if (!HistoryPass.IsValid())
	{
		HistoryPass = MakeUnique<UE::VerseCodeModel::Transactions::Private::FHistoryPass>();
	}

	return *HistoryPass;
}

void FVerseCodeModelTransactionContext::HandleHistoryApplied()
{
	if (HistoryPass.IsValid())
	{
		for (const TPair<UE::Core::FVersePath, UE::Core::FVersePath>& MovedAside : HistoryPass->MovedAside)
		{
			UE_LOGF(LogVerseCodeModel, Warning, "'%ls' was moved to '%ls' for another class to go back to its name, and no record of the transaction put it back.",
				*MovedAside.Key, *MovedAside.Value);
		}
	}

	HistoryPass.Reset();
}

void FVerseCodeModelTransactionContext::HandleClassRenamed(const UE::Core::FVersePath& OldVersePath, const UE::Core::FVersePath& NewVersePath)
{
	for (FVerseEditScope* Scope : OpenScopes)
	{
		Scope->FollowRename(OldVersePath, NewVersePath);
	}

	// It has left OpenScopes by then, and the entries it hands on are keyed by where each class is once put back.
	if (RollingBackScope != nullptr && !OpenScopes.Contains(RollingBackScope))
	{
		RollingBackScope->FollowRename(OldVersePath, NewVersePath);
	}
}

FVerseCodeModelTransactionContext::FVerseCodeModelTransactionContext(FPrivateToken, FVerseCodeModel& InCodeModel, UObject& InUndoTarget)
	: CodeModel(InCodeModel)
	, UndoTarget(&InUndoTarget)
{
}

const FVerseCodeModel& FVerseCodeModelTransactionContext::GetCodeModel() const
{
	return CodeModel;
}

FVerseCodeModel& FVerseCodeModelTransactionContext::GetMutableCodeModel()
{
	return CodeModel;
}

UObject* FVerseCodeModelTransactionContext::GetUndoTarget() const
{
	return UndoTarget.Get();
}

TMulticastDelegate<void(const UE::Core::FVersePath&)>& FVerseCodeModelTransactionContext::OnClassChangeOpening()
{
	return ClassChangeOpeningEvent;
}

void FVerseCodeModelTransactionContext::HandleClassAboutToChange(const UE::Core::FVersePath& ClassVersePath)
{
	// Reached by the record being applied before its own record is: that one is judged against what the class was.
	if (HistoryPass.IsValid() && !HistoryPass->StatesBefore.Contains(ClassVersePath))
	{
		HistoryPass->StatesBefore.Add(ClassVersePath, UE::VerseCodeModel::Transactions::Private::CaptureClass(CodeModel, ClassVersePath));
	}

	// A rollback only reaches classes the scope it undoes captured: captured here, an open scope would take the
	// refused state for the one to put back.
	if (RollingBackScope == nullptr && !OpenScopes.IsEmpty())
	{
		OpenScopes.Last()->AppendClass(ClassVersePath);
	}
}
