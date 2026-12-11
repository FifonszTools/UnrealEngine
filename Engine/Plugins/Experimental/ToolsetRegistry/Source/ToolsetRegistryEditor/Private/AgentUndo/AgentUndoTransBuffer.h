// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Editor/TransBuffer.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/WeakObjectPtrTemplates.h"

#include "AgentUndoTransBuffer.generated.h"

namespace UE::ToolsetRegistry
{
	class FAgentUndoRecordStore;
}

/**
 * Transaction buffer for agent tool-call capture windows.
 *
 * Installed as the GEditor->Trans override while an agent tool call runs (see
 * UE::ToolsetRegistry::FAgentUndoRecorder, which owns one buffer per call), so
 * internal FScopedTransaction / BeginTransaction calls made by tools route here
 * instead of the editor's undo queue. Every transaction it begins is a
 * FAgentCaptureTransaction wired to the record store, so Modify() snapshots tee
 * into reinstancing-safe records.
 *
 * Undo and Redo are refused: applying the captured engine records would
 * flip-deserialize snapshots that go stale under Blueprint reinstancing - the
 * crash path this buffer exists to avoid. Rollback of agent work goes through
 * the record store instead.
 */
UCLASS(transient)
class UAgentUndoTransBuffer : public UTransBuffer
{
	GENERATED_BODY()

public:
	/**
	 * Wire the record store that transactions begun by this buffer capture into.
	 *
	 * Applies to transactions already begun as well as later ones, so clearing
	 * the store stops a transaction left open by work still in flight.
	 *
	 * @param InRecordStore Store receiving safe records; empty to stop
	 *        capturing. Held weakly, so it may outlive or predecease the buffer.
	 */
	void SetRecordStore(TWeakPtr<UE::ToolsetRegistry::FAgentUndoRecordStore> InRecordStore);

	/** Set what runs after each reset of this buffer. A reset empties the buffer but not the record store. */
	void SetOnReset(TFunction<void()> InOnReset);

	/**
	 * Set the editor's own undo buffer, which a span sets aside while this buffer is
	 * installed. Kept after the call closes, since the buffer can stay installed until
	 * its span ends.
	 *
	 * @param InEditorBuffer The editor's buffer, or null. Held weakly.
	 */
	void SetEditorBuffer(UTransactor* InEditorBuffer);

	/** @return The buffer set with SetEditorBuffer, or null if none was set or it is gone. */
	UTransactor* GetEditorBuffer() const;

	//~ Begin UTransactor Interface.
	virtual int32 Begin(const TCHAR* SessionContext, const FText& Description) override;
	/**
	 * Also resets the editor's own buffer while this buffer is installed: the editor
	 * resets undo through GEditor->Trans, and history left in its own buffer keeps what
	 * it recorded alive, such as the world a map load or new map replaces.
	 */
	virtual void Reset(const FText& Reason) override;
	virtual bool Undo(bool bCanRedo = true) override;
	virtual bool Redo() override;
	//~ End UTransactor Interface.

private:
	/** Store wired into transactions this buffer begins. */
	TWeakPtr<UE::ToolsetRegistry::FAgentUndoRecordStore> RecordStore;

	/** Runs after each reset of this buffer. */
	TFunction<void()> OnReset;

	/** The editor's own buffer, reset with this one while this one is installed. */
	TWeakObjectPtr<UTransactor> EditorBuffer;
};
