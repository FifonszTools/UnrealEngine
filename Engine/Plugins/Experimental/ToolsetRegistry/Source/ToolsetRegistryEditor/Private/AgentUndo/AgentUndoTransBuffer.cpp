// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AgentUndo/AgentUndoTransBuffer.h"

#include "Editor.h"
#include "Editor/EditorEngine.h"

#include "AgentUndo/AgentCaptureTransaction.h"
#include "AgentUndo/AgentUndoRecords.h"
#include "ToolsetRegistryEditor/Module.h"

void UAgentUndoTransBuffer::SetRecordStore(
	TWeakPtr<UE::ToolsetRegistry::FAgentUndoRecordStore> InRecordStore)
{
	RecordStore = InRecordStore;
	// Transactions copy the store at Begin, so re-point the ones already begun
	// too. One of them may still be open, and without this it would keep
	// capturing into a store its call no longer owns.
	//
	// Every transaction here is one Begin created, so the cast holds: the only
	// path that adds a new one is BeginInternal, and the reinsertions that End
	// and Cancel make only put back transactions that came out of this same
	// buffer.
	for (const TSharedRef<FTransaction>& Transaction : UndoBuffer)
	{
		static_cast<UE::ToolsetRegistry::FAgentCaptureTransaction&>(Transaction.Get())
			.SetRecordStore(InRecordStore);
	}
}

int32 UAgentUndoTransBuffer::Begin(const TCHAR* SessionContext, const FText& Description)
{
	const int32 Result =
		BeginInternal<UE::ToolsetRegistry::FAgentCaptureTransaction>(SessionContext, Description);
	// Only the outermost begin creates a transaction; wire it to the store.
	if (Result == 0 && UndoBuffer.Num() > 0)
	{
		static_cast<UE::ToolsetRegistry::FAgentCaptureTransaction&>(UndoBuffer.Last().Get())
			.SetRecordStore(RecordStore);
	}
	return Result;
}

void UAgentUndoTransBuffer::SetOnReset(TFunction<void()> InOnReset)
{
	OnReset = MoveTemp(InOnReset);
}

void UAgentUndoTransBuffer::SetEditorBuffer(UTransactor* InEditorBuffer)
{
	EditorBuffer = InEditorBuffer;
}

UTransactor* UAgentUndoTransBuffer::GetEditorBuffer() const
{
	return EditorBuffer.Get();
}

void UAgentUndoTransBuffer::Reset(const FText& Reason)
{
	Super::Reset(Reason);
	UTransactor* const EditorsOwnBuffer = EditorBuffer.Get();
	if (GEditor && GEditor->Trans == this && EditorsOwnBuffer && EditorsOwnBuffer != this)
	{
		if (EditorsOwnBuffer->IsActive())
		{
			// Reset cancels an open transaction through GUndo, which names this buffer's
			// transaction rather than the editor's.
			UE_LOGF(LogToolsetRegistryEditor, Warning,
				"Agent transaction buffer: the editor reset undo during an agent tool call, but "
				"its own undo buffer has a transaction open, so that history was kept");
		}
		else
		{
			EditorsOwnBuffer->Reset(Reason);
		}
	}
	if (OnReset)
	{
		OnReset();
	}
}

bool UAgentUndoTransBuffer::Undo(bool bCanRedo)
{
	// Flip-applying captured engine records is the reinstancing crash path this
	// buffer exists to avoid; agent rollback goes through the record store.
	UE_LOGF(LogToolsetRegistryEditor, Warning,
		"Agent transaction buffer: ignoring an undo request made during an agent tool call");
	return false;
}

bool UAgentUndoTransBuffer::Redo()
{
	UE_LOGF(LogToolsetRegistryEditor, Warning,
		"Agent transaction buffer: ignoring a redo request made during an agent tool call");
	return false;
}
