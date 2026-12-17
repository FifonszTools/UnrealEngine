// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "IDirectoryWatcher.h"
#include "Async/Mutex.h"
#include "Containers/Map.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "Templates/SharedPointer.h"

/**
 * Proxy around the real directory watcher.
 * Allows this proxy to process external file-system changes that aren't OS specific.
 * With -NoDirectoryWatcher no OS watcher is created: registrations still succeed, but only changes passed to RegisterExternalChanges are delivered.
 * The OS watchers and the proxy's own state are game-thread only, so registrations made on other threads are queued and applied on the game thread.
 */
class FDirectoryWatcherProxy : public IDirectoryWatcher
{
public:
	FDirectoryWatcherProxy();
	virtual ~FDirectoryWatcherProxy();

	virtual bool RegisterDirectoryChangedCallback_Handle(const FString& Directory, const FDirectoryChanged& InDelegate, FDelegateHandle& OutHandle, uint32 Flags) override;
	virtual bool UnregisterDirectoryChangedCallback_Handle(const FString& Directory, FDelegateHandle InHandle) override;
	virtual void Tick(float DeltaSeconds) override;
	virtual bool DumpStats() override;

	/** Register external changes that the OS file watcher couldn't detect (eg, a file changing in a UE sandbox) */
	void RegisterExternalChanges(TArrayView<const FFileChangeData> FileChanges);

private:
	/** A registration or unregistration that couldn't be applied when requested, waiting to be applied on the game thread */
	struct FDeferredOperation
	{
		FString Directory;

		/** Unbound for an unregistration */
		FDirectoryChanged Delegate;

		/** The proxy handle that was returned to the caller */
		FDelegateHandle Handle;

		uint32 WatchFlags;

		bool bIsRegistration;
	};

	/** Deferred operations, in the order they were requested. Shared so that a scheduled apply task can detect that the proxy was destroyed. */
	struct FDeferredOperations
	{
		UE::FMutex Mutex;
		TArray<FDeferredOperation> Operations;

		/** True while a game-thread task to apply Operations is scheduled */
		bool bIsApplyScheduled = false;
	};

	bool RegisterDirectoryChangedCallback_GameThread(const FString& Directory, const FDirectoryChanged& InDelegate, FDelegateHandle Handle, uint32 Flags);
	bool UnregisterDirectoryChangedCallback_GameThread(const FString& Directory, FDelegateHandle InHandle);

	/** Queues an operation that can't be applied immediately, and schedules a game-thread task to apply it if one isn't already pending */
	void QueueDeferredOperation(FDeferredOperation&& Operation);

	/** Applies all queued operations. Called on the game thread before an operation is applied directly, so operations keep the order they were requested in. */
	void ApplyDeferredOperations();

	/** Register external changes that the OS file watcher couldn't detect (eg, a file changing in a UE sandbox) */
	void RegisterExternalChanges_GameThread(TArrayView<const FFileChangeData> FileChanges);

	/** Process pending external changes that the OS file watcher couldn't detect (eg, a file changing in a UE sandbox) */
	void ProcessPendingChanges();

	/** Individual watch callback */
	struct FWatchCallback
	{
		/** Delegate to call when directory changes happen */
		FDirectoryChanged Delegate;

		/** Handle returned to the caller, which can be issued before the registration is applied */
		FDelegateHandle Handle;

		/** Handle of the wrapper delegate registered with the internal directory watcher, invalid without an OS watcher */
		FDelegateHandle InnerHandle;

		/** Flags specified for this watch (see WatchOptions) */
		uint32 WatchFlags;

		/**
		 * Set when this is unregistered from within a callback, so it isn't invoked again while the unregistration waits to be applied.
		 * Shared with the wrapper delegate registered with the internal directory watcher, which checks it before forwarding.
		 */
		TSharedRef<bool> UnregisterPending;

		/** Directory as passed when registering, which the internal directory watcher needs to unregister (WatchMap's key is normalized) */
		FString Directory;
	};

	/** Internal directory watcher we act as a proxy for, null when OS directory watching is disabled */
	IDirectoryWatcher* Inner;

	/** Array of pending file changes to notify on Tick */
	TArray<FFileChangeData> PendingFileChanges;

	/** Map from absolute directories to watch requests for those directories */
	TMap<FString, TArray<FWatchCallback>> WatchMap;

	/** True if the WatchMap is pending a sort */
	bool bWatchMapPendingSort;

	/**
	 * True while Tick is dispatching callbacks. Nothing is applied then, because it would modify the containers being iterated: requests
	 * made from callbacks are queued, the scheduled task (which a callback can run by processing game-thread tasks) does nothing, and
	 * Tick applies the queue once dispatch is done.
	 */
	bool bIsTicking;

	TSharedRef<FDeferredOperations> DeferredOperations;
};
