// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "Delegates/IDelegateInstance.h"
#include "Misc/Optional.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

#include "ToolsetRegistry/AgentUndoRecorder.h"
#include "AIAssistantStagingBackend.h"

class FObjectPreSaveContext;
class ISourceControlProvider;
class UPackage;

namespace UE::AIAssistant
{

/**
 * Staging backend that adds a per-agent undo queue around an optional
 * file-level backend.
 *
 * Each tool call runs inside a capture window: its object edits are recorded
 * as reinstancing-safe records instead of entering the editor's undo queue.
 * When the tool succeeds, the window commits as an undo entry for the call's
 * conversation; when it fails (scope Abort), the window's changes are rolled
 * back.
 *
 * The pending file list shows the union of both layers: the wrapped backend's
 * files merged with the packages touched by the conversation's committed undo
 * entries. Pending-file decisions resolve per layer: accept stops tracking;
 * reject rolls back through the wrapped file-level backend when one exists
 * (it owns disk state), otherwise by undoing all of the conversation's
 * entries through the record store.
 *
 * Once a touched package leaves revision control's pending state (submitted
 * or reverted), its changes are no longer the agent's to take back: they stop
 * being listed, and a reject leaves them alone. A submit can leave the
 * provider's cache showing the file still opened, and a save can leave it
 * showing the file clean, so whenever a tool call commits or the provider
 * reports a change, the backend asks it to re-read every touched package.
 *
 * A tool call is never blocked by the undo queue: if a capture window cannot
 * open (e.g. a user transaction is active), the call runs without rollback
 * for that window and the degradation is logged.
 *
 * The undo recorder is shared with other hosts, such as the MCP server, so the
 * backend acts only on the conversations it began tool calls for: Reset,
 * destruction, pending-file updates and the agent-created marking of saved
 * packages leave other conversations alone. Revision-control resampling still
 * covers every package any conversation touched.
 *
 * Instances must be created via MakeShared (scopes hold a weak reference to
 * survive backend teardown during an in-flight tool call).
 */
class FAgentUndoStagingBackend final
	: public IAgentStagingBackend
	, public TSharedFromThis<FAgentUndoStagingBackend>
{
public:
	/**
	 * Construct the decorator.
	 *
	 * @param InUndoRecorder Recorder the backend's tool calls capture into;
	 *        normally the one UAgentUndoSubsystem shares across the editor.
	 * @param InInnerBackend File-level backend to wrap; may be null when no
	 *        file-level staging is enabled.
	 */
	FAgentUndoStagingBackend(
		TSharedRef<ToolsetRegistry::FAgentUndoRecorder> InUndoRecorder,
		TSharedPtr<IAgentStagingBackend> InInnerBackend);
	virtual ~FAgentUndoStagingBackend() override;

	/** @return The undo recorder holding the capture windows and queues. */
	ToolsetRegistry::FAgentUndoRecorder& GetUndoRecorder();

	//~ Begin IAgentStagingBackend Interface.
	virtual FName GetBackendName() const override;
	virtual TValueOrError<TUniquePtr<IToolCallScope>, FString> BeginToolCall(
		const FString& ToolCallName,
		const TOptional<FString>& ToolCallId,
		const FString& ConversationId) override;
	virtual FPendingFileDecisionResult OnPendingFileDecision(
		const FOnPendingFileDecisionOptions& Options) override;
	virtual void SetOnUpdatePendingFileList(
		FOnUpdatePendingFileList InOnUpdatePendingFileList) override;
	virtual TArray<FPendingFileMetadata> GetPendingFiles(
		const FString& ConversationId) const override;
	virtual void Reset() override;
	//~ End IAgentStagingBackend Interface.

private:
	class FScope;

	// Lets specs record a package as agent-created without saving one for real,
	// and stand in for the revision control provider.
	friend class FAgentUndoStagingBackendTestAccessor;

	/** Where a touched package's file stands in revision control. */
	enum class ERevisionControlState : uint8
	{
		/** No provider, or the provider's cache holds no state for the file. */
		Unknown,
		/** Known to the provider and not tracked by it. */
		NotControlled,
		/** Pending local change: checked out, marked for add or delete, or modified. */
		Opened,
		/** Tracked and not opened in any changelist. */
		NotOpened,
	};

	/** What the provider reports about one known file. */
	struct FRevisionControlFileStatus
	{
		bool bProviderUsesCheckout = true;
		bool bCheckedOut = false;
		bool bAdded = false;
		bool bDeleted = false;
		bool bModified = false;
		bool bSourceControlled = false;
	};

	/**
	 * Classify a known file from what its provider reports.
	 *
	 * @param Status The provider's report for the file.
	 * @return Opened for a pending local change, NotOpened for a tracked file with
	 *         none, and NotControlled for an untracked file.
	 */
	static ERevisionControlState ClassifyRevisionControlState(
		const FRevisionControlFileStatus& Status);

	/**
	 * Files touched by the conversation's committed undo entries: the packages
	 * of the recorded objects, mapped to their files on disk.
	 */
	TArray<FPendingFileMetadata> GetOwnPendingFiles(const FString& ConversationId) const;

	/** Emit the merged (inner + own) pending file list for a conversation. */
	void EmitPendingFileList(const FString& ConversationId);

	/**
	 * Recorder entries-changed hook: re-sample revision control, emit the
	 * pending file lists of this backend's own conversations among those that
	 * changed, then ask for a refresh.
	 *
	 * @param ChangedConversationIds Conversations whose undo entries changed,
	 *        across every host sharing the recorder.
	 */
	void HandleUndoEntriesChanged(const TArray<FString>& ChangedConversationIds);

	/**
	 * Whether a conversation this backend began calls for has one capturing.
	 * Work a tool causes outside its own spans is still the agent's - a
	 * package it saves, for one - so package attribution asks this rather
	 * than which buffer is installed.
	 *
	 * @return true while one of this backend's conversations has a call capturing.
	 */
	bool IsAnyOwnConversationCapturing() const;

	/**
	 * Close the open captures and drop the entries of every conversation this
	 * backend began calls for, keeping their changes, and stop tracking them.
	 */
	void ForgetOwnConversations();

	/**
	 * Note a package as one the agent created, so its row reports Added rather
	 * than Modified.
	 *
	 * @param Package Package saved for the first time inside a tool call.
	 */
	void RecordPackageCreatedByAgent(UPackage& Package);

	/**
	 * Whether the package of this name is one the agent created.
	 *
	 * Game thread, and not from inside a package save: the set access is
	 * guarded, but resolving the name goes through FindPackage, which is fatal
	 * while garbage collection holds the UObject hash tables or while package
	 * data is being serialized.
	 *
	 * @param LongPackageName Package name, as the undo recorder reports it.
	 * @return True when a loaded package of that name was recorded as created.
	 */
	bool WasPackageCreatedByAgent(const FString& LongPackageName) const;

	/**
	 * Pre-save hook; records first saves that happen inside a capture window.
	 *
	 * Game thread only, like the rest of this class. The engine may raise a
	 * save on whichever thread is writing, and such a call is refused rather
	 * than served: the package then reports Modified instead of Added.
	 *
	 * @param Package Package being saved; ignored when null.
	 * @param Context Save context; a procedural save is never an agent edit.
	 */
	void HandlePackagePreSave(UPackage* Package, FObjectPreSaveContext Context);

	/**
	 * Forget the agent's changes to touched packages that this backend saw
	 * opened in revision control and that are now not opened, or no longer
	 * tracked: submitted or reverted, so a reject must no longer take them
	 * back. A package never seen opened is kept, since a writable file that was
	 * never checked out reads the same as a submitted one. Touched packages
	 * include those of calls still capturing.
	 */
	void ResampleRevisionControlStates();

	/** Provider state-changed hook: re-sample, then ask for a refresh. */
	void HandleRevisionControlStateChanged();

	/**
	 * Ask the provider to re-read every touched package's state: the operation
	 * that changed states (a submit among them) may not have re-read those
	 * files, and a cached clean state can predate the agent's save.
	 *
	 * No request is made while one is in flight, or in the frame a refresh
	 * completed: the provider raises its broadcast for that refresh's result in
	 * that frame, and a request then would refresh again for its own report.
	 */
	void RequestRevisionControlRefresh();

	/** Completion of a refresh asked for by RequestRevisionControlRefresh. */
	void HandleRevisionControlRefreshed();

	/**
	 * Move the state-changed subscription to the provider the editor switched to.
	 *
	 * @param OldProvider Provider the subscription is removed from.
	 * @param NewProvider Provider the subscription moves to.
	 */
	void HandleRevisionControlProviderChanged(
		ISourceControlProvider& OldProvider, ISourceControlProvider& NewProvider);

	/** Wrapped file-level backend; may be null. */
	TSharedPtr<IAgentStagingBackend> InnerBackend;

	/** Sink pending-file-list updates are emitted through; may be null. */
	FOnUpdatePendingFileList OnUpdatePendingFileList;

	/** Packages the agent created; weak, so a discarded package stops matching. */
	TSet<TWeakObjectPtr<UPackage>> PackagesCreatedByAgent;

	/** Subscription to UPackage::PreSavePackageWithContextEvent; removed on destruction. */
	FDelegateHandle PreSavePackageHandle;

	/** Reports a package's revision control state from the provider's cache. */
	TFunction<ERevisionControlState(const FString&)> RevisionControlStateQuery;

	/**
	 * Asks the provider to re-read the named packages' states into its cache,
	 * then calls the callback, which may run before this returns. Returns false
	 * when no provider can take the request; the callback is then not called.
	 */
	TFunction<bool(const TArray<FString>&, TFunction<void()>)> RevisionControlRefreshRequest;

	/** Whether a refresh asked for through RevisionControlRefreshRequest is pending. */
	bool bRevisionControlRefreshInFlight = false;

	/** Value of GFrameCounter when the last refresh completed; unset before the first. */
	TOptional<uint64> RevisionControlRefreshCompletedFrame;

	/** Touched packages last seen opened in revision control. */
	TSet<FString> PackagesOpenedInRevisionControl;

	/** Subscription to the current provider's state-changed event. */
	FDelegateHandle RevisionControlStateChangedHandle;

	/** Subscription to ISourceControlModule's provider-changed event. */
	FDelegateHandle RevisionControlProviderChangedHandle;

	/** Holds the capture windows and queues; shared with other hosts. */
	TSharedRef<ToolsetRegistry::FAgentUndoRecorder> UndoRecorder;

	/** Subscription to the recorder's entries-changed delegate; removed on destruction. */
	FDelegateHandle UndoEntriesChangedHandle;

	/** Conversations this backend began tool calls for, since construction or Reset. */
	TSet<FString> OwnConversationIds;
};

} // namespace UE::AIAssistant
