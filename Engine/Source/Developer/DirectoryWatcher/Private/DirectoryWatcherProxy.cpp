// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DirectoryWatcherProxy.h"
#include "DirectoryWatcherPrivate.h"
#include "Async/TaskGraphInterfaces.h"
#include "Async/UniqueLock.h"
#include "CoreGlobals.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Tasks/Task.h"
#include "Templates/UnrealTemplate.h"

namespace DirectoryWatcherProxyUtil
{

FString GetAbsolutePath(const FString& InDirectory)
{
	FString AbsolutePath = FPaths::ConvertRelativePathToFull(InDirectory);
	AbsolutePath /= FString(); // Ensure a trailing slash
	return AbsolutePath;
}

}

FDirectoryWatcherProxy::FDirectoryWatcherProxy()
	: Inner(nullptr)
	, bWatchMapPendingSort(false)
	, bIsTicking(false)
	, DeferredOperations(MakeShared<FDeferredOperations>())
{
	if (FParse::Param(FCommandLine::Get(), TEXT("NoDirectoryWatcher")))
	{
		UE_LOGF(LogDirectoryWatcher, Display, "OS directory watching is disabled by -NoDirectoryWatcher; only engine-reported changes will be delivered.");
	}
	else
	{
		Inner = new FDirectoryWatcher();
	}
}

FDirectoryWatcherProxy::~FDirectoryWatcherProxy()
{
	delete Inner;
}

bool FDirectoryWatcherProxy::RegisterDirectoryChangedCallback_Handle(const FString& Directory, const FDirectoryChanged& InDelegate, FDelegateHandle& Handle, uint32 Flags)
{
	// The handle is the proxy's own rather than the OS watcher's so that it can be returned before a deferred registration is applied
	const FDelegateHandle NewHandle(FDelegateHandle::GenerateNewHandle);

	// During Tick's dispatch the request is queued too, because applying it would modify the containers being iterated
	if (IsInGameThread() && !bIsTicking)
	{
		ApplyDeferredOperations();
		if (!RegisterDirectoryChangedCallback_GameThread(Directory, InDelegate, NewHandle, Flags))
		{
			return false;
		}
	}
	else
	{
		QueueDeferredOperation(FDeferredOperation{ Directory, InDelegate, NewHandle, Flags, /*bIsRegistration*/ true });
	}

	Handle = NewHandle;
	return true;
}

bool FDirectoryWatcherProxy::UnregisterDirectoryChangedCallback_Handle(const FString& Directory, FDelegateHandle InHandle)
{
	// During Tick's dispatch the request is queued too, because applying it would modify the containers being iterated
	if (IsInGameThread() && !bIsTicking)
	{
		ApplyDeferredOperations();
		return UnregisterDirectoryChangedCallback_GameThread(Directory, InHandle);
	}

	if (IsInGameThread())
	{
		// Unregistering from within a callback: stop the callback being invoked straight away, as it was before unregistrations from
		// callbacks were queued, so that what it's bound to can be destroyed. Only a flag is set, so nothing being iterated is modified.
		if (TArray<FWatchCallback>* WatchCallbacks = WatchMap.Find(DirectoryWatcherProxyUtil::GetAbsolutePath(Directory)))
		{
			if (FWatchCallback* WatchCallback = WatchCallbacks->FindByPredicate([&InHandle](const FWatchCallback& InWatchCallback) { return InWatchCallback.Handle == InHandle; }))
			{
				*WatchCallback->UnregisterPending = true;
			}
		}
	}

	QueueDeferredOperation(FDeferredOperation{ Directory, FDirectoryChanged(), InHandle, 0, /*bIsRegistration*/ false });
	return true;
}

bool FDirectoryWatcherProxy::RegisterDirectoryChangedCallback_GameThread(const FString& Directory, const FDirectoryChanged& InDelegate, FDelegateHandle Handle, uint32 Flags)
{
	TSharedRef<bool> UnregisterPending = MakeShared<bool>(false);

	FDelegateHandle InnerHandle;
	if (Inner)
	{
		// The internal directory watcher calls its delegates directly, so it's given a wrapper that can suppress the callback while an
		// unregistration is pending. Each wrapper also has its own handle, so registrations of copies of one delegate stay independent.
		// The wrapper is only invoked during Tick's dispatch, so unregistering from it is deferred. The wrapper is destroyed with Inner,
		// before the proxy, so capturing this is safe.
		const FDirectoryChanged InnerDelegate = FDirectoryChanged::CreateLambda([this, Directory, Handle, InDelegate, UnregisterPending](const TArray<FFileChangeData>& FileChanges)
		{
			if (*UnregisterPending)
			{
				return;
			}

			if (!InDelegate.IsBound())
			{
				// What the delegate was bound to was destroyed without unregistering, so clean up the registration
				UnregisterDirectoryChangedCallback_Handle(Directory, Handle);
				return;
			}

			InDelegate.Execute(FileChanges);
		});

		if (!Inner->RegisterDirectoryChangedCallback_Handle(Directory, InnerDelegate, InnerHandle, Flags))
		{
			return false;
		}
	}

	TArray<FWatchCallback>& WatchCallbacks = WatchMap.FindOrAdd(DirectoryWatcherProxyUtil::GetAbsolutePath(Directory));
	WatchCallbacks.Add(FWatchCallback{ InDelegate, Handle, InnerHandle, Flags, MoveTemp(UnregisterPending), Directory });
	bWatchMapPendingSort = true;
	return true;
}

bool FDirectoryWatcherProxy::UnregisterDirectoryChangedCallback_GameThread(const FString& Directory, FDelegateHandle InHandle)
{
	const FString WatchPath = DirectoryWatcherProxyUtil::GetAbsolutePath(Directory);
	TArray<FWatchCallback>* WatchCallbacks = WatchMap.Find(WatchPath);
	if (!WatchCallbacks)
	{
		return false;
	}

	const int32 CallbackIndex = WatchCallbacks->IndexOfByPredicate([&InHandle](const FWatchCallback& InWatchCallback)
	{
		return InWatchCallback.Handle == InHandle;
	});
	if (CallbackIndex == INDEX_NONE)
	{
		return false;
	}

	const bool bSuccess = !Inner || Inner->UnregisterDirectoryChangedCallback_Handle(Directory, (*WatchCallbacks)[CallbackIndex].InnerHandle);

	WatchCallbacks->RemoveAt(CallbackIndex);
	if (WatchCallbacks->Num() == 0)
	{
		WatchMap.Remove(WatchPath);
	}

	return bSuccess;
}

void FDirectoryWatcherProxy::QueueDeferredOperation(FDeferredOperation&& Operation)
{
	bool bScheduleApply = false;
	{
		UE::TUniqueLock Lock(DeferredOperations->Mutex);
		DeferredOperations->Operations.Add(MoveTemp(Operation));
		if (!DeferredOperations->bIsApplyScheduled)
		{
			DeferredOperations->bIsApplyScheduled = true;
			bScheduleApply = true;
		}
	}

	if (bScheduleApply)
	{
		// A game-thread task rather than Tick, because only the editor engine ticks the directory watcher and commandlets also
		// register watches. The task and the proxy's destruction both happen on the game thread, so the pin can't race the destructor.
		// If the task runs from within a callback during Tick it leaves the operations queued, and Tick applies them after dispatch.
		UE::Tasks::Launch(UE_SOURCE_LOCATION, [this, WeakDeferredOperations = TWeakPtr<FDeferredOperations>(DeferredOperations)]()
		{
			if (WeakDeferredOperations.Pin() && !bIsTicking)
			{
				ApplyDeferredOperations();
			}
		}, UE::Tasks::ETaskPriority::Normal, UE::Tasks::EExtendedTaskPriority::GameThreadNormalPri);
	}
}

void FDirectoryWatcherProxy::ApplyDeferredOperations()
{
	check(IsInGameThread());

	TArray<FDeferredOperation> Operations;
	{
		UE::TUniqueLock Lock(DeferredOperations->Mutex);
		Operations = MoveTemp(DeferredOperations->Operations);
		DeferredOperations->bIsApplyScheduled = false;
	}

	for (const FDeferredOperation& Operation : Operations)
	{
		if (Operation.bIsRegistration)
		{
			if (!RegisterDirectoryChangedCallback_GameThread(Operation.Directory, Operation.Delegate, Operation.Handle, Operation.WatchFlags))
			{
				UE_LOGF(LogDirectoryWatcher, Warning, "Failed to watch %ls; the watch was deferred, so the failure can't be returned to the caller.", *Operation.Directory);
			}
		}
		else
		{
			UnregisterDirectoryChangedCallback_GameThread(Operation.Directory, Operation.Handle);
		}
	}
}

void FDirectoryWatcherProxy::Tick(float DeltaSeconds)
{
	ApplyDeferredOperations();

	{
		TGuardValue<bool> TickingGuard(bIsTicking, true);
		if (Inner)
		{
			Inner->Tick(DeltaSeconds);
		}
		ProcessPendingChanges();
	}

	// Apply anything queued during dispatch, which the scheduled task skipped
	ApplyDeferredOperations();
}

bool FDirectoryWatcherProxy::DumpStats()
{
	return Inner && Inner->DumpStats();
}

void FDirectoryWatcherProxy::RegisterExternalChanges(TArrayView<const FFileChangeData> FileChanges)
{
	if (IsInGameThread())
	{
		RegisterExternalChanges_GameThread(FileChanges);
	}
	else
	{
		UE::Tasks::Launch(UE_SOURCE_LOCATION, [this, FileChangesCopy = TArray<FFileChangeData>(FileChanges.GetData(), FileChanges.Num())]()
		{
			RegisterExternalChanges_GameThread(FileChangesCopy);
		}, UE::Tasks::ETaskPriority::Normal, UE::Tasks::EExtendedTaskPriority::GameThreadNormalPri);
	}
}

void FDirectoryWatcherProxy::RegisterExternalChanges_GameThread(TArrayView<const FFileChangeData> FileChanges)
{
	PendingFileChanges.Append(FileChanges.GetData(), FileChanges.Num());
}

void FDirectoryWatcherProxy::ProcessPendingChanges()
{
	if (PendingFileChanges.Num() == 0)
	{
		return;
	}

	// Ensure the map is sorted correctly (by path length)
	if (bWatchMapPendingSort)
	{
		WatchMap.KeySort([](const FString& InPathOne, const FString& InPathTwo) -> bool
		{
			return InPathOne.Len() < InPathTwo.Len();
		});
		bWatchMapPendingSort = false;
	}

	TMap<const FWatchCallback*, TArray<FFileChangeData>> PendingNotifies;

	// Filter the changes to work out which of the the watchers we should notify
	for (const FFileChangeData& FileChange : PendingFileChanges)
	{
		// Note: FFileChangeData doesn't tell us whether the changed item is a file or directory (Mac and 
		// Linux know this information, but Windows does not), so this is a crude hack to try and guess
		const bool bIsDirectory = FPaths::GetExtension(FileChange.Filename).IsEmpty();

		FString FileChangePath = FPaths::ConvertRelativePathToFull(FileChange.Filename);
		if (!bIsDirectory)
		{
			FileChangePath = FPaths::GetPath(MoveTemp(FileChangePath));
		}
		FileChangePath /= FString(); // Ensure a trailing slash

		// Walk the map of watches looking for complete or partial matches
		for (const auto& WatchMapPair : WatchMap)
		{
			const FString& WatchPath = WatchMapPair.Key;

			// If this watch path is longer that the change path then we can skip it
			if (WatchPath.Len() > FileChangePath.Len())
			{
				// The map is sorted by path length, so we can bail once we find a watch path longer than our change path
				break;
			}

			// If the change path starts with this watch path then this is something we should potentially notify
			if (FileChangePath.StartsWith(WatchPath))
			{
				const bool bIsParentPath = WatchPath.Len() < FileChangePath.Len();
				for (const FWatchCallback& WatchCallback : WatchMapPair.Value)
				{
					// Should we notify this path based on its flags?
					if ((!bIsParentPath || (WatchCallback.WatchFlags & IDirectoryWatcher::WatchOptions::IgnoreChangesInSubtree) == 0) &&
						(!bIsDirectory || (WatchCallback.WatchFlags & IDirectoryWatcher::WatchOptions::IncludeDirectoryChanges) != 0)
						)
					{
						TArray<FFileChangeData>& PendingNotifyFileChanges = PendingNotifies.FindOrAdd(&WatchCallback);
						PendingNotifyFileChanges.Add(FileChange);
					}
				}
			}
		}
	}
	PendingFileChanges.Reset();

	// Notify everything
	for (const auto& PendingNotifyPair : PendingNotifies)
	{
		const FWatchCallback& WatchCallback = *PendingNotifyPair.Key;
		if (*WatchCallback.UnregisterPending)
		{
			continue;
		}

		if (!WatchCallback.Delegate.IsBound())
		{
			// What the delegate was bound to was destroyed without unregistering, so clean up the registration (deferred, as this is
			// called during Tick's dispatch)
			UnregisterDirectoryChangedCallback_Handle(WatchCallback.Directory, WatchCallback.Handle);
			continue;
		}

		WatchCallback.Delegate.Execute(PendingNotifyPair.Value);
	}
}
