// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseCodeModelTransactionSubsystem.h"

#include "Editor.h"
#include "Modules/ModuleManager.h"
#include "Subsystems/SubsystemCollection.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelSubsystem.h"
#include "VerseCodeModelTransactionContext.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(VerseCodeModelTransactionSubsystem)

IMPLEMENT_MODULE(FDefaultModuleImpl, VerseCodeModelTransactions)

UVerseCodeModelTransactionSubsystem* UVerseCodeModelTransactionSubsystem::Get()
{
	return GEditor != nullptr ? GEditor->GetEditorSubsystem<UVerseCodeModelTransactionSubsystem>() : nullptr;
}

FSimpleMulticastDelegate& UVerseCodeModelTransactionSubsystem::OnHistoryApplied()
{
	return HistoryAppliedEvent;
}

void UVerseCodeModelTransactionSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);

	if (UVerseCodeModelSubsystem* CodeModelSubsystem = Collection.InitializeDependency<UVerseCodeModelSubsystem>())
	{
		EditorTransactions = FVerseCodeModelTransactionContext::Create(CodeModelSubsystem->GetMutableCodeModel(), *this);
	}
}

void UVerseCodeModelTransactionSubsystem::Deinitialize()
{
	EditorTransactions.Reset();

	Super::Deinitialize();
}

void UVerseCodeModelTransactionSubsystem::PostEditUndo()
{
	Super::PostEditUndo();

	HistoryAppliedEvent.Broadcast();
}

TWeakPtr<FVerseCodeModelTransactionContext> UVerseCodeModelTransactionSubsystem::GetEditorTransactions() const
{
	// Editor subsystems deinitialize in no set order, so this one may outlive the code model's: the context holds the
	// model by reference and cannot tell on its own that the model is gone.
	if (UVerseCodeModelSubsystem::Get() == nullptr)
	{
		return nullptr;
	}

	return EditorTransactions;
}

TWeakPtr<FVerseCodeModelTransactionContext> UVerseCodeModelTransactionSubsystem::FindEditorTransactions()
{
	const UVerseCodeModelTransactionSubsystem* Subsystem = Get();
	return Subsystem != nullptr ? Subsystem->GetEditorTransactions() : TWeakPtr<FVerseCodeModelTransactionContext>();
}
