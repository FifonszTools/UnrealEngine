// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Ticker.h"
#include "Containers/UnrealString.h"
#include "Delegates/IDelegateInstance.h"
#include "Interfaces/IBackgroundHttpRequest.h"
#include "IO/HttpIoDispatcher.h"
#include "IO/IoHash.h"
#include "Misc/DateTime.h"
#include "Modules/ModuleManager.h"
#include "Templates/SharedPointer.h"

namespace UE::IoStore::BackgroundHandoff
{

class FLocalChunkStore;

/**
 * Hands the IoStore on-demand install requests that are waiting for the network to the platform
 * background downloader when the application leaves the foreground, and serves the chunks from
 * what it downloaded once the application is back or has been restarted. Best effort: anything
 * not downloaded in the background is downloaded by the game as usual. Only install requests made
 * with EOnDemandInstallOptions::AllowBackgroundDownload are handed over.
 *
 *   Leaving:   suspend the IoStore HTTP requests, merge the suspended install requests that allow
 *              it into ranges per remote file and submit them to the background downloader.
 *   Returning: after a few frames, so completions that queued up meanwhile are delivered, keep
 *              the finished ranges, cancel the rest and resume the requests.
 *   Restart:   ranges that finished while the application was not running are claimed from the
 *              background downloader, unfinished ones are cancelled.
 *
 * Game thread only.
 */
class FBackgroundHandoff final
	: public TSharedFromThis<FBackgroundHandoff>
{
public:
							FBackgroundHandoff();
							~FBackgroundHandoff();

	void					Start();
	void					Stop();

	void					OnWillDeactivate();
	void					OnHasReactivated();

private:
	enum class EState : uint8
	{
		/** In the foreground, requests flow normally. */
		Idle,
		/** In the background, requests suspended and possibly handed over. */
		Held,
		/** Back in the foreground, waiting for completions before resuming the requests. */
		Returning,
	};

	/** A range submitted to the background downloader. */
	struct FPendingPart
	{
		FString						RequestId;
		TArray<FString>				Urls;
		FIoHash						ChunkHash;
		FIoHttpRange				Range;
		TArray<FIoHttpRange>		Members;
		FDateTime					CreationTime;
		int32						Priority = 0;
		FBackgroundHttpRequestPtr	Request;
		/** Re-submitted at startup to claim a download that finished while the application was not running. */
		bool						bClaim = false;
	};

	void					HandOver(const FIoHttpBackgroundDownloads& Downloads);
	/** Submits the pending parts that have no request yet in one batch. */
	void					SubmitNewParts();
	void					OnPartCompleted(FBackgroundHttpRequestPtr Request, bool bWasSuccessful);
	enum class ECancelScope : uint8
	{
		All,
		ClaimsOnly,
	};
	void					CancelPendingParts(ECancelScope Scope);
	/** Logs how many claims succeeded once none is pending. */
	void					LogClaimsIfDone();
	void					FinishReturn();
	bool					TickReturn(float DeltaTime);

	void					Restore();
	void					ClaimPendingParts();
	void					OnModulesChanged(FName ModuleName, EModuleChangeReason Reason);

	void					SaveManifest();
	void					SaveManifestNextTick();
	FString					GetManifestPath() const;

	TSharedRef<FLocalChunkStore>	Store;
	TArray<FPendingPart>			PendingParts;
	FString							Directory;
	FIoHttpSuspension				Suspension;
	EState							State = EState::Idle;
	int32							FramesUntilReturn = 0;
	double							ClaimDeadline = 0.0;
	int32							ClaimCount = 0;
	int32							ClaimedCount = 0;
	FTSTicker::FDelegateHandle		ReturnTicker;
	FTSTicker::FDelegateHandle		ClaimTicker;
	FTSTicker::FDelegateHandle		SaveManifestTicker;
	FDelegateHandle					ModulesChangedHandle;
};

} // namespace UE::IoStore::BackgroundHandoff
