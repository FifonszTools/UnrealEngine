// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "LoreSourceControlAPI.h"
#include "LoreSourceControlCached.h"
#include "LoreSourceControlCVars.h"
#include "LoreSourceControlGuidCache.h"
#include "LoreSourceControlMarkers.h"
#include "LoreSourceControlRevision.h"
#include "LoreSourceControlProgress.h"
#include "LoreSourceControlModule.h"
#include "LoreSourceControlNotification.h"
#include "LoreSourceControlSchema.h"
#include "LoreSourceControlSubmittable.h"
#include "LoreSourceControlTasks.h"
#include "LoreSourceControlUtils.h"
#include "Algo/Accumulate.h"
#include "Algo/AllOf.h"
#include "Async/Async.h"
#include "Async/ParallelFor.h"
#include "Compression/CompressedBuffer.h"
#include "Compression/OodleDataCompression.h"
#include "Containers/StringView.h"
#include "Delegates/Delegate.h"
#include "HAL/CriticalSection.h"
#include "HAL/FileManager.h"
#include "Memory/CompositeBuffer.h"
#include "Memory/SharedBuffer.h"
#include "ISourceControlModule.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/PathViews.h"
#include "Misc/FileHelper.h"
#include "Misc/ScopeExit.h"
#include "PlatformHttp.h"
#include "LoreCoreAPI.h"
#include "LoreArgs.h"
#include "LoreTypes.h"
#include "LoreEvents.h"

#define LOCTEXT_NAMESPACE "LoreSourceControl"

namespace
{

static bool gNoGarbageCollection = false;
TAutoConsoleVariable<bool> CVarLoreRevisionControlNoGarbageCollection(
	TEXT("Lore.Library.NoGarbageCollection"),
	gNoGarbageCollection,
	TEXT("Enables library `no_gc` flag."));

static int32 gStoreKeepAliveSeconds = 1;
TAutoConsoleVariable<int32> CVarLoreRevisionControlStoreKeepAliveSeconds(
	TEXT("Lore.Library.StoreKeepAliveSeconds"),
	gStoreKeepAliveSeconds,
	TEXT("Configures library time the in-memory store is kept alive (0 = disabled)."));

}

namespace
{

static const FString& GetDefaultUserString()
{
	static const FString CachedString = LOCTEXT("DefaultUser", "[Unknown user]").ToString();
	return CachedString;
}

static ELoreFoldChannels GetDefaultFoldChannels()
{
	if (LogSourceControl.GetVerbosity() >= ELogVerbosity::Verbose)
	{
		// Only print Lore library output when LogSourceControl is set to Verbose or higher.	
		return ELoreFoldChannels::Messages | ELoreFoldChannels::Warnings | ELoreFoldChannels::Errors;
	}
	else
	{
		return ELoreFoldChannels::Warnings | ELoreFoldChannels::Errors;
	}
}

}

namespace LoreSourceControlProgress
{

static TSharedPtr<ILoreSourceControlProgressReceiver> ProgressReceiver;			// Will be available on every thread due to LoreLib callbacks coming in on arbitrary threads.
static thread_local bool                              bProgressThread = false;	// Will be 'true' only on the thread performing a synchronous SCC operation.

FScopedProgressFeedback::FScopedProgressFeedback(TSharedPtr<ILoreSourceControlProgressReceiver> InProgressReceiver)
{
	if (ensureMsgf(!ProgressReceiver.IsValid(), TEXT("Detected multiple progress feedbacks.")))
	{
		ProgressReceiver = InProgressReceiver;
		bProgressThread = true;

		bValid = true;
	}
}

FScopedProgressFeedback::~FScopedProgressFeedback()
{
	if (bValid)
	{
		bProgressThread = false;
		ProgressReceiver.Reset();
	}
}

// NOTE: This does not support:
// - Nested progress scopes.
// - Parallel progress scopes.

FScopedProgress::FScopedProgress(int64 InTotal)
{
	ProgressId = FGuid::NewGuid();
	CurTicks = 0;
	MaxTicks = InTotal;
}

FScopedProgress::~FScopedProgress()
{
	ProgressId.Invalidate();
	CurTicks = 0;
	MaxTicks = 0;
}

void FScopedProgress::EnterProgress(int64 InProgress)
{
	CurTicks = FMath::Clamp(InProgress, 0ll, MaxTicks);

	if (ProgressReceiver.IsValid())
	{
		LoreSchema::FProgress Progress;
		Progress.MaxTicks = MaxTicks;
		Progress.CurTicks = CurTicks;
		Progress.Message = ProgressId.ToString();

		ProgressReceiver->ReceiveProgress(Progress);
	}
}

void FScopedProgress::EnterDelta(int64 InDelta)
{
	EnterProgress(CurTicks + InDelta);
}

}

namespace LoreSourceControlCached
{

static FCriticalSection Lock;

static FString UserId;
static FString UserName;

static TMap<FString, bool> LocalRewound;
static TMap<FString, bool> LocalAhead;
static TMap<FString, bool> RemoteAhead;

static TMap<FString, bool> RemoteAvailable;
static TMap<FString, bool> RemoteAuthorized;

static TMap<FString, FString> LocalRepositoryId;
static TMap<FString, FString> LocalBranchId;

static TMap<FString, FString> DefaultBranchId;											// The id of the default branch.
static TMap<FString, FString> DefaultBranchName;										// The name of the default branch.
static TMap<FString, FString> StagedRevisionId;											// The revision that is currently staged.
static TMap<FString, FString> MergedRevisionId;											// The revision that is currently being merged in.
static TMap<FString, FString> MergedParentRevisionId;									// The revision that is most recently merged in from the parent branch.
static TMap<FString, FString> CurrentRevisionId;										// The revision that is the current anchor.

static TMap<FString, TSet<FString>> BranchChanges;										// The set of file changes compared to the parent branch.
static TMap<FString, TSet<FString>> UnsavedChanges;										// The set of file changes compared to the last commit.
static TMap<FString, TSet<FString>> CombinedChanges;									// The set of combined file changes.
static TMap<FString, TSet<FString>> SubmittableChanges;									// The set of submittable file changes shown in the 'Submit Files' dialog.
static TMap<FString, TSet<FString>> DirectoryChanges;									// The set of directory changes.
static TMap<FString, TMap<FString, FLoreSourceControlBranchRef>> Branches;				// The branches.
static TMap<FString, TMap<FString, FLoreSourceControlSnapshotRef>> Revisions;			// The revisions.

static TMap<FString, FCompressedBuffer> InvokeEvents;									// The forwarded events of invoked methods whose output never changes, null terminated and compressed as one block, keyed on repository root, method and arguments.

} // namespace LoreSourceControlCached

// Conversion helpers from user id to user name.
namespace Helpers
{

static void ResolveUserIds(const FString& InRepositoryRoot, const TSet<FString>& InUserIds)
{
	FLoreSourceControlGuidCache& GuidCache = FLoreSourceControlModule::Get().GetGuidCache();

	TArray<FString> UserIds;
	if (InUserIds.Num() > 0)
	{
		UserIds.Reserve(InUserIds.Num());
		for (auto& UserId : InUserIds)
		{
			const FString UserName = GuidCache.Get(UserId, FString());

			if (UserName.IsEmpty())
			{
				UserIds.Emplace(UserId);
			}
		}
	}

	if (UserIds.Num() > 0)
	{
		TArray<FString> DummyMessages;
		TArray<FString> DummyWarnings;
		TArray<FString> DummyErrors;
		TMap<FString, FString> DummyUserInfos;
		LoreSourceControlAPI::RunAuthUserInfo(InRepositoryRoot, UserIds, DummyMessages, DummyWarnings, DummyErrors, DummyUserInfos);
	}
}

static void ResolveUserIds(const FString& InRepositoryRoot, TArray<FLoreSourceControlState>& InOutStates)
{
	FLoreSourceControlGuidCache& GuidCache = FLoreSourceControlModule::Get().GetGuidCache();

	TSet<FString> Unresolved;
	for (auto& State : InOutStates)
	{
		if (State.bLockedByOther)
		{
			const FString LockedByName = GuidCache.Get(State.OtherUserLockedId, FString());
			if (LockedByName.IsEmpty())
			{
				Unresolved.Emplace(State.OtherUserLockedId);
			}
		}
	}

	if (Unresolved.Num() > 0)
	{
		ResolveUserIds(InRepositoryRoot, Unresolved);
	}

	const FString& DefaultUser = GetDefaultUserString();
	for (auto& State : InOutStates)
	{
		if (State.bLockedByOther)
		{
			State.OtherUserLocked = GuidCache.Get(State.OtherUserLockedId, DefaultUser);
		}
	}
}

static void ResolveUserIds(const FString& InRepositoryRoot, TMap<FString, FLoreSourceControlState>& InOutStates)
{
	FLoreSourceControlGuidCache& GuidCache = FLoreSourceControlModule::Get().GetGuidCache();

	TSet<FString> Unresolved;
	for (auto& Entry : InOutStates)
	{
		const FLoreSourceControlState& State = Entry.Value;

		if (State.bLockedByOther)
		{
			const FString LockedByName = GuidCache.Get(State.OtherUserLockedId, FString());
			if (LockedByName.IsEmpty())
			{
				Unresolved.Emplace(State.OtherUserLockedId);
			}
		}
	}

	if (Unresolved.Num() > 0)
	{
		ResolveUserIds(InRepositoryRoot, Unresolved);
	}

	const FString& DefaultUser = GetDefaultUserString();
	for (auto& Entry : InOutStates)
	{
		FLoreSourceControlState& State = Entry.Value;

		if (State.bLockedByOther)
		{
			State.OtherUserLocked = GuidCache.Get(State.OtherUserLockedId, DefaultUser);
		}
	}
}

static void ResolveUserIds(const FString& InRepositoryRoot, TArray<TSharedRef<FLoreSourceControlRevision, ESPMode::ThreadSafe>>& InOutRevisions)
{
	FLoreSourceControlGuidCache& GuidCache = FLoreSourceControlModule::Get().GetGuidCache();

	TSet<FString> Unresolved;
	for (auto& Revision : InOutRevisions)
	{
		if (Revision->RevisionCreatedBy.Len() > 0)
		{
			const FString CreatedByName = GuidCache.Get(Revision->RevisionCreatedBy, FString());
			if (CreatedByName.IsEmpty())
			{
				Unresolved.Emplace(Revision->RevisionCreatedBy);
			}
		}

		if (Revision->RevisionCommittedBy.Len() > 0)
		{
			const FString CommittedByName = GuidCache.Get(Revision->RevisionCommittedBy, FString());
			if (CommittedByName.IsEmpty())
			{
				Unresolved.Emplace(Revision->RevisionCommittedBy);
			}
		}

		if (Revision->RevisionMergedBy.Len() > 0)
		{
			const FString MergedByName = GuidCache.Get(Revision->RevisionMergedBy, FString());
			if (MergedByName.IsEmpty())
			{
				Unresolved.Emplace(Revision->RevisionMergedBy);
			}
		}
	}

	if (Unresolved.Num() > 0)
	{
		ResolveUserIds(InRepositoryRoot, Unresolved);
	}

	const FString& DefaultUser = GetDefaultUserString();
	for (auto& Revision : InOutRevisions)
	{
		if (Revision->RevisionCreatedBy.Len() > 0)
		{
			Revision->RevisionCreatedBy = GuidCache.Get(Revision->RevisionCreatedBy, DefaultUser);
		}
		if (Revision->RevisionCommittedBy.Len() > 0)
		{
			Revision->RevisionCommittedBy = GuidCache.Get(Revision->RevisionCommittedBy, DefaultUser);
		}
		if (Revision->RevisionMergedBy.Len() > 0)
		{
			Revision->RevisionMergedBy = GuidCache.Get(Revision->RevisionMergedBy, DefaultUser);
		}
	}
}

static void ResolveUserIds(const FString& InRepositoryRoot, TArray<FLoreSourceControlSnapshotRef>& InOutRevisions)
{
	FLoreSourceControlGuidCache& GuidCache = FLoreSourceControlModule::Get().GetGuidCache();

	TSet<FString> Unresolved;
	for (auto& Revision : InOutRevisions)
	{
		if (Revision->CreatedById.Len() > 0)
		{
			const FString CreatedByName = GuidCache.Get(Revision->CreatedById, FString());
			if (CreatedByName.IsEmpty())
			{
				Unresolved.Emplace(Revision->CreatedById);
			}
		}

		if (Revision->CommittedById.Len() > 0)
		{
			const FString CommittedByName = GuidCache.Get(Revision->CommittedById, FString());
			if (CommittedByName.IsEmpty())
			{
				Unresolved.Emplace(Revision->CommittedById);
			}
		}

		if (Revision->MergedById.Len() > 0)
		{
			const FString MergedByName = GuidCache.Get(Revision->MergedById, FString());
			if (MergedByName.IsEmpty())
			{
				Unresolved.Emplace(Revision->MergedById);
			}
		}
	}

	if (Unresolved.Num() > 0)
	{
		ResolveUserIds(InRepositoryRoot, Unresolved);
	}

	const FString& DefaultUser = GetDefaultUserString();
	for (auto& Revision : InOutRevisions)
	{
		if (Revision->CreatedById.Len() > 0)
		{
			Revision->CreatedBy = GuidCache.Get(Revision->CreatedById, DefaultUser);
		}
		if (Revision->CommittedById.Len() > 0)
		{
			Revision->CommittedBy = GuidCache.Get(Revision->CommittedById, DefaultUser);
		}
		if (Revision->MergedById.Len() > 0)
		{
			Revision->MergedBy = GuidCache.Get(Revision->MergedById, DefaultUser);
		}
	}
}

static void ResolveUserIds(const FString& InRepositoryRoot, FLoreSourceControlSnapshotPtr& InOutRevision)
{
	FLoreSourceControlGuidCache& GuidCache = FLoreSourceControlModule::Get().GetGuidCache();

	TSet<FString> Unresolved;
	{
		if (InOutRevision->CreatedById.Len() > 0)
		{
			const FString CreatedByName = GuidCache.Get(InOutRevision->CreatedById, FString());
			if (CreatedByName.IsEmpty())
			{
				Unresolved.Emplace(InOutRevision->CreatedById);
			}
		}

		if (InOutRevision->CommittedById.Len() > 0)
		{
			const FString CommittedByName = GuidCache.Get(InOutRevision->CommittedById, FString());
			if (CommittedByName.IsEmpty())
			{
				Unresolved.Emplace(InOutRevision->CommittedById);
			}
		}

		if (InOutRevision->MergedById.Len() > 0)
		{
			const FString MergedByName = GuidCache.Get(InOutRevision->MergedById, FString());
			if (MergedByName.IsEmpty())
			{
				Unresolved.Emplace(InOutRevision->MergedById);
			}
		}
	}

	if (Unresolved.Num() > 0)
	{
		ResolveUserIds(InRepositoryRoot, Unresolved);
	}

	const FString& DefaultUser = GetDefaultUserString();
	{
		if (InOutRevision->CreatedById.Len() > 0)
		{
			InOutRevision->CreatedBy = GuidCache.Get(InOutRevision->CreatedById, DefaultUser);
		}
		if (InOutRevision->CommittedById.Len() > 0)
		{
			InOutRevision->CommittedBy = GuidCache.Get(InOutRevision->CommittedById, DefaultUser);
		}
		if (InOutRevision->MergedById.Len() > 0)
		{
			InOutRevision->MergedBy = GuidCache.Get(InOutRevision->MergedById, DefaultUser);
		}
	}
}

static void ResolveUserIds(const FString& InRepositoryRoot, TArray<FLoreSourceControlBranchRef>& InOutBranches)
{
	FLoreSourceControlGuidCache& GuidCache = FLoreSourceControlModule::Get().GetGuidCache();
	TSet<FString> Unresolved;

	for (auto& Branch : InOutBranches)
	{
		if (Branch->CreatedById.Len() > 0)
		{
			const FString CreatedByName = GuidCache.Get(Branch->CreatedById, FString());
			if (CreatedByName.IsEmpty())
			{
				Unresolved.Emplace(Branch->CreatedById);
			}
		}
	}

	if (Unresolved.Num() > 0)
	{
		ResolveUserIds(InRepositoryRoot, Unresolved);
	}

	const FString& DefaultUser = GetDefaultUserString();
	for (auto& Branch : InOutBranches)
	{
		Branch->CreatedBy = GuidCache.Get(Branch->CreatedById, DefaultUser);
	}
}

} // namespace Helpers

// Formatter helpers.
namespace Helpers
{

static FString FormatGuid(const FString& InGuid)
{
	FGuid Guid(InGuid);
	return Guid.ToString(EGuidFormats::DigitsLower);
}

static FString FormatRemoteUrl(const FString& InDefault)
{
	if (InDefault.IsEmpty())
	{
		return FLoreSourceControlModule::Get().GetBackendServer();
	}
	else
	{
		return InDefault;
	}
}

static FString FormatConfigValue(const FString& InRepositoryRoot, const TCHAR* InKey)
{
	const FString ConfigFileUrc = FPaths::Combine(InRepositoryRoot, TEXT(".urc"), TEXT("config.toml"));
	const FString ConfigFileLore = FPaths::Combine(InRepositoryRoot, TEXT(".lore"), TEXT("config.toml"));
	const FString ConfigFile = FPaths::FileExists(ConfigFileLore) ? ConfigFileLore : FPaths::FileExists(ConfigFileUrc) ? ConfigFileUrc : FString();
	if (FPaths::FileExists(ConfigFile))
	{
		TArray<FString> Lines;
		if (FFileHelper::LoadFileToStringArray(Lines, *ConfigFile))
		{
			for (const FString& Line : Lines)
			{
				FString Key;
				FString Val;
				if (Line.Split(TEXT("="), &Key, &Val))
				{
					Key.TrimStartAndEndInline();
					Val.TrimStartAndEndInline();
					if (Key == InKey)
					{
						return Val.TrimQuotes();
					}
				}
			}
		}
	}

	return FString();
}

// Returns the user name to use when the server has no authentication configured: EOS user name, else config 'identity'.
static FString FormatFallbackUserInfo(const FString& InRepositoryRoot)
{
	const FString EosUserName = FLoreSourceControlModule::Get().GetEosUserName();
	if (EosUserName.Len() > 0)
	{
		return EosUserName;
	}

	return FormatConfigValue(InRepositoryRoot, TEXT("identity"));
}

// Returns the config 'remote_url' or a default one.
static FString FormatRemoteUrl(const FString& InRepositoryRoot, const FString& InDefault)
{
	const FString RemoteUrl = FormatConfigValue(InRepositoryRoot, TEXT("remote_url"));
	if (RemoteUrl.Len() > 0)
	{
		return RemoteUrl;
	}
	else
	{
		return FormatRemoteUrl(InDefault);
	}
}

} // namespace Helpers

namespace LoreSourceControlHelpers
{

bool IsFileMergeable(const FString& InFile)
{
	const FStringView Extension = FPathViews::GetExtension(InFile, /*bIncludeDot=*/false);
	return Extension.Equals(TEXTVIEW("verse"), ESearchCase::IgnoreCase);
}

bool IsEmptyOrZeros(const FString& InString)
{
	for (const TCHAR& Char : InString)
	{
		if (Char != TCHAR('0') && Char != TCHAR('-'))
		{
			return false;
		}
	}
	return true;
}

bool IsCompatibleEosRemote(const FString& InRemote)
{
	const FString BackendServer = FLoreSourceControlModule::Get().GetBackendServer();
	return !BackendServer.IsEmpty() && FPlatformHttp::GetUrlDomain(InRemote) == FPlatformHttp::GetUrlDomain(BackendServer);
}

bool IsCompatibleVersion(const FString& InCompatibilityVersion)
{
	bool bIsCompatible = true;

	// Call the delegate on the main thread.
	LoreSourceControlTasks::ExecuteOnGameThreadAndWait(UE_SOURCE_LOCATION,
		[&InCompatibilityVersion, &bIsCompatible]()
		{
			if (FLoreSourceControlModule::Get().OnVersionCompatible().IsBound())
			{
				bIsCompatible = FLoreSourceControlModule::Get().OnVersionCompatible().Execute(InCompatibilityVersion);
			}
		}
	);

	return bIsCompatible;
}

bool IsCompatibleRevision(
	const FString& InRepositoryRoot,
	const FString& InRevision,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	const uint64 RevisionNumber = LoreSourceControlCached::GetRevisionNumber(InRevision);

	FString CompatibilityVersion;
	if (LoreSourceControlAPI::RunRevisionMetadataGet(InRepositoryRoot, InRevision, ID_Metadata_CompatibilityVersion, TArray<FString>(), OutMessages, OutWarnings, OutErrors, CompatibilityVersion))
	{
		const bool bIsCompatible = IsCompatibleVersion(CompatibilityVersion);
		if (!bIsCompatible)
		{
			const FString EditorVersion = FLoreSourceControlModule::Get().GetCompatibilityVersion();
			const FString RevisionVersion = CompatibilityVersion;

			const FString Error = FText::Format(
				LOCTEXT("LoreNotCompatible", "Incoming revision {0} ({1}) is not compatible with your editor version ({2})."),
				FText::AsNumber(RevisionNumber),
				FText::FromString(RevisionVersion),
				FText::FromString(EditorVersion)
			).ToString();
			OutErrors.Add(Error);
			return false;
		}
	}

	return true;
}

bool IsRevisionPushed(
	const FString& InRepositoryRoot,
	const FString& InRevision,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	TArray<FString> Messages;
	TArray<FString> Warnings;
	TArray<FString> Errors;

	FLoreSourceControlSnapshotPtr RevisionDescription;
	if (!LoreSourceControlAPI::RunRevisionInfo(InRepositoryRoot, InRevision, TArray<FString>(), OutMessages, OutWarnings, OutErrors, RevisionDescription))
	{
		return false;
	}

	const FString RemoteRevisionOnBranch = FString::Printf(TEXT("%s@%lld"), *RevisionDescription->BranchId, RevisionDescription->Sequence);

	// A commit uploads the revision to the remote so cannot merely use a hash check.
	// Only the remote branch having it at its number tells it is pushed.
	FLoreSourceControlSnapshotPtr RemoteRevision;
	if (LoreSourceControlAPI::RunRevisionInfo(InRepositoryRoot, RemoteRevisionOnBranch, TArray<FString>{ TEXT("--remote") }, Messages, Warnings, Errors, RemoteRevision))
	{
		OutMessages.Append(Messages);
		OutWarnings.Append(Warnings);
		OutErrors.Append(Errors);
		return RemoteRevision->Id == InRevision;
	}

	// Not found means the remote branch doesn't have the number yet, so it is not pushed.
	const bool bNotFound = Errors.ContainsByPredicate([](const FString& InError) { return InError.Contains(TEXT("not found"), ESearchCase::IgnoreCase); });
	if (!bNotFound)
	{
		OutMessages.Append(Messages);
		OutWarnings.Append(Warnings);
		OutErrors.Append(Errors);
	}

	return false;
}

void CacheLockState(const FString& InRepositoryRoot, const TArray<FLoreSourceControlLock>& InLocks, TArray<FLoreSourceControlState>& InOutStates)
{
	TMap<FString, FString> LockedBy;
	for (const FLoreSourceControlLock& Lock : InLocks)
	{
		LockedBy.Emplace(Lock.AbsolutePath, Lock.Owner);
	}

	const FString UserId = LoreSourceControlCached::GetUserId();
	for (FLoreSourceControlState& State : InOutStates)
	{
		State.bHasLockStatus = true;

		if (const FString* Owner = LockedBy.Find(State.GetFilename()))
		{
			const bool bLockByCurrentUser = Owner->Equals(UserId);

			State.bLocked = bLockByCurrentUser;
			State.bLockedByOther = !bLockByCurrentUser;
			State.OtherUserLockedId = !bLockByCurrentUser ? *Owner : FString();
		}
	}

	Helpers::ResolveUserIds(InRepositoryRoot, InOutStates);
}

// Makes sure the branch / revision information is up-to-date to ensure the editor makes informed decisions.
// State information should be up-to-date but CLI operations outside the editor can interfere.
bool CacheMinimalState(
	const FString& InRepositoryRoot,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	if (!LoreSourceControlAPI::RunRepositoryMinimalState(InRepositoryRoot, TArray<FString>(), OutMessages, OutWarnings, OutErrors))
	{
		return false;
	}

	const bool bRemoteAvailable = LoreSourceControlCached::GetRemoteAvailable(InRepositoryRoot);
	const bool bRemoteAuthorized = LoreSourceControlCached::GetRemoteAuthorized(InRepositoryRoot);
	if (!bRemoteAvailable || !bRemoteAuthorized)
	{
		return false;
	}

	TArray<FString> BranchIds;
	BranchIds.AddUnique(LoreSourceControlCached::GetBranchId(InRepositoryRoot));
	BranchIds.AddUnique(LoreSourceControlCached::GetLocalBranchId(InRepositoryRoot));

	for (const FString& BranchId : BranchIds)
	{
		FString BranchName = LoreSourceControlCached::GetBranchName(InRepositoryRoot, BranchId);
		if (BranchName.IsEmpty())
		{
			FLoreSourceControlBranchPtr Description;
			if (!LoreSourceControlAPI::RunBranchInfo(InRepositoryRoot, BranchId, OutMessages, OutWarnings, OutErrors, Description))
			{
				OutWarnings.Add(
					FText::Format(LOCTEXT("CacheErrorBranch", "Could not update cache for branch '{0}'."), FText::FromString(BranchId)).ToString()
				);
			}
			else
			{
				// This will remain empty if the user is on a branch that's been deleted as its info won't be cached.
				BranchName = LoreSourceControlCached::GetBranchName(InRepositoryRoot, BranchId);
				if (BranchName.IsEmpty())
				{
					OutWarnings.Add(
						FText::Format(LOCTEXT("CacheErrorBranchName", "Could not determine name for branch '{0}' - is the branch already deleted?"), FText::FromString(BranchId)).ToString()
					);
				}
			}
		}

		const FString& BranchHeadIdLocal = LoreSourceControlCached::GetBranchHeadIdLocal(InRepositoryRoot, BranchId);
		if (!BranchHeadIdLocal.IsEmpty())
		{
			const uint64 RevisionNumber = LoreSourceControlCached::GetRevisionNumber(BranchHeadIdLocal);
			if (RevisionNumber == 0)
			{
				FLoreSourceControlSnapshotPtr Description;
				if (!LoreSourceControlAPI::RunRevisionInfo(InRepositoryRoot, BranchHeadIdLocal, TArray<FString>(), OutMessages, OutWarnings, OutErrors, Description))
				{
					OutWarnings.Add(
						FText::Format(LOCTEXT("CacheErrorRevision", "Could not update revision cache for '{0}'."), FText::FromString(BranchHeadIdLocal)).ToString()
					);
				}
			}
		}

		const FString& BranchHeadIdRemote = LoreSourceControlCached::GetBranchHeadIdRemote(InRepositoryRoot, BranchId);
		if (!BranchHeadIdRemote.IsEmpty())
		{
			const uint64 RevisionNumber = LoreSourceControlCached::GetRevisionNumber(BranchHeadIdRemote);
			if (RevisionNumber == 0)
			{
				FLoreSourceControlSnapshotPtr Description;
				if (!LoreSourceControlAPI::RunRevisionInfo(InRepositoryRoot, BranchHeadIdRemote, TArray<FString>(), OutMessages, OutWarnings, OutErrors, Description))
				{
					OutWarnings.Add(
						FText::Format(LOCTEXT("CacheErrorRevision", "Could not update revision cache for '{0}'."), FText::FromString(BranchHeadIdRemote)).ToString()
					);
				}
			}
		}
	}

	return true;
}

FString GetRepositoryRemote(const FString& InRepositoryRoot, const FString& InDefault /* = FString() */)
{
	return Helpers::FormatRemoteUrl(InRepositoryRoot, InDefault);
}

FString GetRepositoryUrl(const FString& InRepositoryRemote, const FString& InRepositoryId)
{
	return FString::Printf(TEXT("%s/%s"), *InRepositoryRemote, *Helpers::FormatGuid(InRepositoryId));
}

} // namespace LoreSourceControlHelpers

const FString ID_BranchCategory_Personal = TEXT("personal");

const FString ID_Metadata_CompatibilityVersion = TEXT("*uefn.*CompatibilityVersion");
const FString ID_Metadata_MirroredRevision = TEXT("*uefn.*MirroredRevision");

// Constants.
static const FString ID_Metadata_Message = TEXT("message");
static const FString ID_Metadata_CreatedAt = TEXT("timestamp");
static const FString ID_Metadata_CreatedBy = TEXT("created-by");
static const FString ID_Metadata_CommittedBy = TEXT("committed-by");
static const FString ID_Metadata_MergedBy = TEXT("merged-by");
static const FString ID_Metadata_Branch = TEXT("branch");
static const FString ID_Metadata_PromotedFrom = TEXT("promoted-from");
static const FString ID_Metadata_RestoredFrom = TEXT("restored-from");

static const FString ID_Metadata_AssetName = TEXT("asset-name");
static const FString ID_Metadata_AssetClass = TEXT("asset-class");
static const FString ID_Metadata_Thumbnail = TEXT("thumbnail");
static const FString ID_Metadata_MetaJson = TEXT("meta-json");

namespace Helpers
{

// LoreLib function time logging.
struct FScopedCall
{
	FScopedCall(const TCHAR* InFunction, int32 InCount = 0)
		: Function(InFunction)
		, Count(InCount)
		, StartTime(0)
	{
		if (ensureMsgf(GetTls().IsEmpty(), TEXT("Detected multiple API calls in the same scope on this thread.")))
		{
			GetTls() = FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphensLower);
		}

		StartTime = FPlatformTime::Seconds();
	}

	FScopedCall(const TCHAR* InFunction, const TCHAR* InCorrelationId, int32 InCount = 0)
		: Function(InFunction)
		, Count(InCount)
		, StartTime(0)
	{
		if (ensureMsgf(GetTls().IsEmpty(), TEXT("Detected multiple API calls in the same scope on this thread.")))
		{
			GetTls() = InCorrelationId;
		}

		StartTime = FPlatformTime::Seconds();
	}

	~FScopedCall()
	{
		if (Count > 0)
		{
			UE_LOGF(LogSourceControl, Verbose, "[%ls] %ls on %d item(s) took %0.2f sec", *CorrelationId(), *Function, Count, FPlatformTime::Seconds() - StartTime);
		}
		else
		{
			UE_LOGF(LogSourceControl, Verbose, "[%ls] %ls took %0.2f sec", *CorrelationId(), *Function, FPlatformTime::Seconds() - StartTime);
		}

		GetTls().Empty();
	}

	FString Function;
	int32 Count;
	double StartTime;

	static const FString& CorrelationId()
	{
		return GetTls();
	}

private:
	static FString& GetTls()
	{
		static thread_local FString TlsCorrelationId;
		return TlsCorrelationId;
	}
};

} // namespace Helpers

// Conversion helpers from different types.
namespace Helpers
{

static ELoreState ToLoreState(const lore_file_action_t& InFileAction)
{
	ELoreState State = ELoreState::Unknown;
	switch (InFileAction)
	{
	case LORE_FILE_ACTION_KEEP:
		State = ELoreState::Modified;
		break;
	case LORE_FILE_ACTION_ADD:
		State = ELoreState::Added;
		break;
	case LORE_FILE_ACTION_DELETE:
		State = ELoreState::Deleted;
		break;
	case LORE_FILE_ACTION_MOVE:
		State = ELoreState::Added;
		break;
	case LORE_FILE_ACTION_COPY:
		State = ELoreState::Added;
		break;
	default:
		State = ELoreState::Unchanged;
		break;
	}

	return State;
}

static FDateTime ToDateTime(uint64 InTimestamp)
{
	return FDateTime(1970, 1, 1) + FTimespan::FromMilliseconds(StaticCast<double>(InTimestamp));
}

static FString ToPath(const FStringView& InRoot, const FStringView& InRelative)
{
	TStringBuilder<1024> PathBuilder;
	FPathViews::AppendPath(PathBuilder, InRoot);
	FPathViews::AppendPath(PathBuilder, InRelative);
	FPathViews::NormalizeFilename(PathBuilder);
	return FString::ConstructFromPtrSize(PathBuilder.GetData(), PathBuilder.Len());
}

static FString ToPath(const FStringView& InRoot, FLoreStringView InRelative)
{
	if (InRelative.IsEmpty())
	{
		return FString();
	}

	TStringBuilder<1024> Builder;
	FLoreStringView::AppendTo(Builder, InRelative);
	return ToPath(InRoot, Builder.ToView());
}

static FStringView ToString(const lore_file_action_t& InFileAction)
{
	// FileAction must match strings found in SSourceControlHistory.cpp
	switch (InFileAction)
	{
	case LORE_FILE_ACTION_KEEP:
		return TEXTVIEW("edit");
	case LORE_FILE_ACTION_ADD:
		return TEXTVIEW("add");
	case LORE_FILE_ACTION_DELETE:
		return TEXTVIEW("delete");
	case LORE_FILE_ACTION_MOVE:
		return TEXTVIEW("move");
	case LORE_FILE_ACTION_COPY:
		return TEXTVIEW("copy");
	}

	return TEXTVIEW("");
}

static FLoreSourceControlState ToState(const FString& InAbsolutePath, FLoreRepositoryStatusFileEventDataView Event, const FDateTime& InDateTime)
{
	FLoreSourceControlState State(InAbsolutePath);
	State.TimeStamp = InDateTime;

	State.State = ToLoreState(Event.GetAction());

	if (Event.IsConflict())
	{
		if (Event.IsConflictUnresolved())
		{
			State.ConflictState = ELoreConflictState::Conflict;
			State.ResolveState = ELoreResolveState::None;
		}
		else
		{
			State.ConflictState = ELoreConflictState::Resolved;
			State.ResolveState = ELoreResolveState::Merge;

			if (Event.IsConflictAutomerged())
			{
				State.ResolveState = ELoreResolveState::AutoMerge;
			}
			else if (Event.IsConflictMine())
			{
				State.ResolveState = ELoreResolveState::Mine;
			}
			else if (Event.IsConflictTheirs())
			{
				State.ResolveState = ELoreResolveState::Theirs;
			}
		}
	}

	State.bMergeable = LoreSourceControlHelpers::IsFileMergeable(InAbsolutePath);
	State.bExclusive = !State.bMergeable;

	return State;
}

static FLoreSourceControlState ToUnknownState(const FString& InAbsolutePath, const FDateTime& InDateTime)
{
	FLoreSourceControlState State(InAbsolutePath);
	State.TimeStamp = InDateTime;
	State.bMergeable = LoreSourceControlHelpers::IsFileMergeable(InAbsolutePath);
	State.bExclusive = !State.bMergeable;

	return State;
}

static FLoreSourceControlState ToUnchangedState(const FString& InAbsolutePath, const FDateTime& InDateTime)
{
	FLoreSourceControlState State = ToUnknownState(InAbsolutePath, InDateTime);
	State.State = ELoreState::Unchanged;

	return State;
}

static FLoreSourceControlState ToIgnoredState(const FString& InAbsolutePath, const FDateTime& InDateTime)
{
	FLoreSourceControlState State = ToUnknownState(InAbsolutePath, InDateTime);
	State.State = ELoreState::Ignored;

	return State;
}

static FLoreSourceControlAssetRef ToAsset(FLoreRevisionInfoDeltaEventDataView InEventData)
{
	FLoreSourceControlAssetRef Asset = MakeShared<FLoreSourceControlAsset>();
	Asset->AssetName = FString();
	Asset->AssetClass = FString();
	Asset->FilePath = InEventData.GetPath().ToString();
	Asset->Size = InEventData.GetSize();

	switch (InEventData.GetAction())
	{
	case LORE_FILE_ACTION_ADD:
		Asset->SnapshotState = TEXT("add");
		break;
	case LORE_FILE_ACTION_DELETE:
		Asset->SnapshotState = TEXT("removed");
		break;
	case LORE_FILE_ACTION_MOVE:
		Asset->SnapshotState = TEXT("add");
		break;
	case LORE_FILE_ACTION_COPY:
		Asset->SnapshotState = TEXT("add");
		break;
	case LORE_FILE_ACTION_KEEP:
		Asset->SnapshotState = TEXT("modified");
		break;
	default:
		checkNoEntry();
		break;
	}

	return Asset;
}

static FString ToString(FLoreMetadataView InValue)
{
	switch (InValue.GetType())
	{
	case LORE_METADATA_TYPE_ADDRESS:
		return InValue.GetAddress().GetHash().ToString() + TEXT("-") + InValue.GetAddress().GetContext().ToString();
	case LORE_METADATA_TYPE_BOOLEAN:
		return InValue.GetBoolean() ? TEXT("True") : TEXT("False");
	case LORE_METADATA_TYPE_BINARY:
		return TEXT("<binary>");
	case LORE_METADATA_TYPE_CONTEXT:
		return InValue.GetContext().ToString();
	case LORE_METADATA_TYPE_HASH:
		return InValue.GetHash().ToString();
	case LORE_METADATA_TYPE_NUMERIC:
		return FString::Printf(TEXT("%llu"), InValue.GetNumeric());
	case LORE_METADATA_TYPE_STRING:
		return InValue.GetString().ToString();
	default:
		return TEXT("<unsupported>");
	}
}

static void InitSnapshot(FLoreSourceControlSnapshot& OutSnapshot, const FLoreHash& InRevision, uint64 InRevisionNumber, const FLoreHash& InParentFirst, const FLoreHash& InParentOther)
{
	const FString ParentIdSelf = InParentFirst.ToString();
	const FString ParentIdMerge = InParentOther.ToString();

	OutSnapshot.Id = InRevision.ToString();
	OutSnapshot.Sequence = InRevisionNumber;
	OutSnapshot.Size = 0;
	OutSnapshot.bIsSkipped = false;
	OutSnapshot.PromotedFromSequence = 0;
	OutSnapshot.ParentIdSelf = LoreSourceControlHelpers::IsEmptyOrZeros(ParentIdSelf) ? FString() : ParentIdSelf;
	OutSnapshot.ParentIdMerge = LoreSourceControlHelpers::IsEmptyOrZeros(ParentIdMerge) ? FString() : ParentIdMerge;
}

static void ApplyMetadata(FLoreSourceControlSnapshot& InOutSnapshot, FLoreMetadataEventDataView InEvent)
{
	const FString Key = InEvent.GetKey().ToString();
	const FLoreMetadataView Value = InEvent.GetValue();
	if (Key == ID_Metadata_Message)
	{
		InOutSnapshot.Message = Value.GetString().ToString();
	}
	else if (Key == ID_Metadata_CreatedAt)
	{
		InOutSnapshot.CreatedAt = ToDateTime(Value.GetNumeric());
	}
	else if (Key == ID_Metadata_CreatedBy)
	{
		InOutSnapshot.CreatedById = Value.GetString().ToString();
	}
	else if (Key == ID_Metadata_CommittedBy)
	{
		InOutSnapshot.CommittedById = Value.GetString().ToString();
	}
	else if (Key == ID_Metadata_MergedBy)
	{
		InOutSnapshot.MergedById = Value.GetString().ToString();
	}
	else if (Key == ID_Metadata_Branch)
	{
		InOutSnapshot.BranchId = Value.GetContext().ToString();
	}
	else if (Key == ID_Metadata_PromotedFrom || Key == ID_Metadata_RestoredFrom)
	{
		switch (Value.GetType())
		{
		case LORE_METADATA_TYPE_NUMERIC:
			InOutSnapshot.PromotedFromSequence = Value.GetNumeric();
			break;
		case LORE_METADATA_TYPE_HASH:
			InOutSnapshot.PromotedFromId = Value.GetHash().ToString();
			break;
		}
	}
	else if (Key == ID_Metadata_CompatibilityVersion)
	{
		InOutSnapshot.CompatibilityVersion = Value.GetString().ToString();
	}
}

static TArray<FLoreSourceControlBranchPoint> ToBranchStack(FLoreBranchPointArrayView InStack)
{
	TArray<FLoreSourceControlBranchPoint> Result;
	Result.Reserve(InStack.Num());

	for (FLoreBranchPointView Point : InStack)
	{
		FLoreSourceControlBranchPoint& Element = Result.AddDefaulted_GetRef();
		Element.Branch = Point.GetBranch().ToString();
		Element.Revision = Point.GetRevision().ToString();
	}

	return Result;
}

static void ToFilenames(const TArray<FLoreSourceControlState>& InStates, TSet<FString>& OutFiles)
{
	OutFiles.Reserve(InStates.Num());

	for (const FLoreSourceControlState& State : InStates)
	{
		OutFiles.Emplace(State.GetFilename());
	}
}

static void ToFilenames(const TArray<FLoreSourceControlState>& InStates, TArray<FString>& OutFiles)
{
	OutFiles.Reserve(InStates.Num());

	for (const FLoreSourceControlState& State : InStates)
	{
		OutFiles.Emplace(State.GetFilename());
	}
}

static void ToRepositoryFilenames(const FString& InRepositoryRoot, const TArray<FLoreSourceControlState>& InStates, TArray<FString>& OutFiles)
{
	OutFiles.Reserve(InStates.Num());

	for (const FLoreSourceControlState& State : InStates)
	{
		const bool bSkip = State.IsIgnored() || State.IsUnknown() || !State.IsSourceControlled();
		if (!bSkip)
		{
			const FString& File = State.GetFilename();

			if (FPathViews::IsParentPathOf(InRepositoryRoot, File))
			{
				OutFiles.Emplace(File);
			}
		}
	}
}

static void ToRepositoryFilenames(const FString& InRepositoryRoot, const TArray<FString>& InPaths, TArray<FString>& OutPaths)
{
	OutPaths.Reserve(InPaths.Num());

	for (const FString& InPath : InPaths)
	{
		if (FPathViews::Equals(InRepositoryRoot, InPath))
		{
			OutPaths.Emplace(InPath);
		}
		else if (FPathViews::IsParentPathOf(InRepositoryRoot, InPath))
		{
			OutPaths.Emplace(InPath);
		}
	}
}

static FString ToCommonBasePath(const FString& InRepositoryRoot, const TArrayView<const FString>& InPaths)
{
	FString Result;

	if (InPaths.Num() == 0)
	{
		// Nothing to do.
	}
	else if (InPaths.Num() == 1)
	{
		Result = InPaths[0];
	}
	else
	{
		const FString& First = *Algo::MinElement(InPaths);
		const FString& Last  = *Algo::MaxElement(InPaths);

		int32 Length = FMath::Min(First.Len(), Last.Len());
		int32 Common = 0;
		for (int32 Index = 0; Index < Length; ++Index, ++Common)
		{
			if (First[Index] != Last[Index])
			{
				break;
			}
		}

		Result = First.Left(Common);
	}

	int32 Index;
	if (Result.Len() > InRepositoryRoot.Len() && Result.FindLastChar(TEXT('/'), Index))
	{
		Result = Result.Left(Index);
	}
	if (Result.Len() < InRepositoryRoot.Len())
	{
		Result.Empty();
	}
	if (Result.Len() >= InRepositoryRoot.Len() && !Result.StartsWith(InRepositoryRoot))
	{
		Result.Empty();
	}

	return Result;
}

} // namespace Helpers

// Defined with the other branch info calls; the fill-missing pass in Helpers needs it earlier.
namespace LoreSourceControlAPI
{
static bool RunBranchInfoRemote(const FString& InRepositoryRoot, const FString& InBranch);
}

// Helpers to update the guid cache.
namespace Helpers
{

static void UpdateGuidCache(const TArray<FString>& InKeys, const TArray<uint64>& InValues)
{
	FLoreSourceControlGuidCache& GuidCache = FLoreSourceControlModule::Get().GetGuidCache();

	check(InKeys.Num() == InValues.Num());

	GuidCache.AddOrUpdate(InKeys, InValues);
}

static void UpdateGuidCache(const TArray<FString>& InKeys, const TArray<FString>& InValues)
{
	FLoreSourceControlGuidCache& GuidCache = FLoreSourceControlModule::Get().GetGuidCache();

	check(InKeys.Num() == InValues.Num());

	GuidCache.AddOrUpdate(InKeys, InValues);
}

static void UpdateGuidCache(const TArray<FLoreSourceControlSnapshotRef>& InRevisions)
{
	TArray<FString> Keys;
	TArray<FString> Values;

	for (const FLoreSourceControlSnapshotRef& Revision : InRevisions)
	{
		Keys.Add(Revision->Id);
		Values.Add(FString::Printf(TEXT("%lld"), Revision->Sequence));

		Keys.Add(Revision->CreatedById);
		Values.Add(Revision->CreatedBy);

		Keys.Add(Revision->CommittedById);
		Values.Add(Revision->CommittedBy);

		Keys.Add(Revision->MergedById);
		Values.Add(Revision->MergedBy);
	}

	UpdateGuidCache(Keys, Values);
}

static void UpdateGuidCache(const FLoreSourceControlSnapshotRef& InRevision)
{
	TArray<FString> Keys;
	TArray<FString> Values;

	Keys.Add(InRevision->Id);
	Values.Add(FString::Printf(TEXT("%lld"), InRevision->Sequence));

	Keys.Add(InRevision->CreatedById);
	Values.Add(InRevision->CreatedBy);

	Keys.Add(InRevision->CommittedById);
	Values.Add(InRevision->CommittedBy);

	Keys.Add(InRevision->MergedById);
	Values.Add(InRevision->MergedBy);

	UpdateGuidCache(Keys, Values);
}

static void UpdateGuidCache(const TArray<FLoreSourceControlBranchRef>& InBranches)
{
	TArray<FString> Keys;
	TArray<FString> Values;

	for (const FLoreSourceControlBranchRef& Branch : InBranches)
	{
		Keys.Add(Branch->Id);
		Values.Add(Branch->Name);
	}

	UpdateGuidCache(Keys, Values);
}

static void UpdateGuidCache(const FLoreSourceControlBranchRef& InBranch)
{
	FLoreSourceControlGuidCache& GuidCache = FLoreSourceControlModule::Get().GetGuidCache();

	GuidCache.AddOrUpdate(InBranch->Id, InBranch->Name);
}

static void UpdateGuidCache(const TMap<FString, FString>& InEntries)
{
	FLoreSourceControlGuidCache& GuidCache = FLoreSourceControlModule::Get().GetGuidCache();

	GuidCache.AddOrUpdate(InEntries);
}

static void UpdateBranchCacheMissing(const FString& InRepositoryRoot, TArray<FString>& OutMessages, TArray<FString>& OutWarnings, TArray<FString>& OutErrors)
{
	TArray<FString> BranchesToQuery;

	// A local-only listing has no remote state, so its branches only need the remote view; uncached ancestors still need full information to be added.
	const bool bRemoteBranchesEnabled = LoreSourceControlCVars::CVarLoreRevisionControlBranchExplorerRemoteBranchesEnabled.GetValueOnAnyThread();
	TSet<FString> RemoteViewOnly;

	LoreSourceControlCached::Lock.Lock();
	{
		if (const TMap<FString, FLoreSourceControlBranchRef>* Branches = LoreSourceControlCached::Branches.Find(InRepositoryRoot))
		{
			for (const TPair<FString, FLoreSourceControlBranchRef>& Entry : *Branches)
			{
				const FLoreSourceControlBranchRef& Branch = Entry.Value;

				// We need to disambiguate between branches that have never been pushed and branches that have been archived remotely.
				// To populate the cache with accurate values for bDeletedLocal and bDeletedRemote fields we need to request more extensive branch information.
				if (Branch->HeadRemote.IsEmpty() && !Branch->bDeletedRemote)
				{
					BranchesToQuery.Emplace(Branch->Id);
					if (!bRemoteBranchesEnabled)
					{
						RemoteViewOnly.Add(Branch->Id);
					}
				}
				// We need to know the branch information from any branch in a branch stack that is not in the branch list.
				for (const FLoreSourceControlBranchPoint& BranchPoint : Branch->Stack)
				{
					if (!Branches->Contains(BranchPoint.Branch))
					{
						BranchesToQuery.Emplace(BranchPoint.Branch);
					}
				}
			}
		}
	}
	LoreSourceControlCached::Lock.Unlock();

	if (BranchesToQuery.Num() > 0)
	{
		ParallelFor(BranchesToQuery.Num(),
			[&InRepositoryRoot, &BranchesToQuery, &RemoteViewOnly](int32 Index)
			{
				if (RemoteViewOnly.Contains(BranchesToQuery[Index]))
				{
					LoreSourceControlAPI::RunBranchInfoRemote(InRepositoryRoot, BranchesToQuery[Index]);
					UE_LOGF(LogSourceControl, Log, "Explicit remote branch cache update for '%ls'.", *BranchesToQuery[Index]);
					return;
				}

				TArray<FString> DummyMessages;
				TArray<FString> DummyWarnings;
				TArray<FString> DummyErrors;

				FLoreSourceControlBranchPtr Description;
				LoreSourceControlAPI::RunBranchInfo(InRepositoryRoot, BranchesToQuery[Index], DummyMessages, DummyWarnings, DummyErrors, Description);
				UE_LOGF(LogSourceControl, Log, "Explicit branch cache update for '%ls'.", *BranchesToQuery[Index]);
			}
		);
	}
}

static void UpdateBranchCache(const FString& InRepositoryRoot, const FString& InBranch, const FString& InHeadLocal, const FString& InHeadRemote)
{
	const FString BranchId = LoreSourceControlCached::GetBranchId(InRepositoryRoot, InBranch);

	LoreSourceControlCached::Lock.Lock();
	{
		if (TMap<FString, FLoreSourceControlBranchRef>* Branches = LoreSourceControlCached::Branches.Find(InRepositoryRoot))
		{
			if (FLoreSourceControlBranchRef* BranchPtr = Branches->Find(BranchId))
			{
				FLoreSourceControlBranchRef Branch = MakeShared<FLoreSourceControlBranch>(**BranchPtr); // Copy-on-write.

				const bool bHeadLocalEmpty = LoreSourceControlHelpers::IsEmptyOrZeros(InHeadLocal);
				if (!bHeadLocalEmpty)
				{
					Branch->HeadLocal = InHeadLocal;
				}

				const bool bHeadRemoteEmpty = LoreSourceControlHelpers::IsEmptyOrZeros(InHeadRemote);
				if (!bHeadRemoteEmpty)
				{
					Branch->HeadRemote = InHeadRemote;
				}

				*BranchPtr = Branch;
			}
		}
	}
	LoreSourceControlCached::Lock.Unlock();
}

static void UpdateBranchCache(const FString& InRepositoryRoot, const FLoreSourceControlBranchRef& InDescription, bool bSyncDeletedLocal, bool bSyncDeletedRemote)
{
	LoreSourceControlCached::Lock.Lock();
	{
		TMap<FString, FLoreSourceControlBranchRef>& Branches = LoreSourceControlCached::Branches.FindOrAdd(InRepositoryRoot);
		if (FLoreSourceControlBranchRef* BranchPtr = Branches.Find(InDescription->Id))
		{
			FLoreSourceControlBranchRef Branch = MakeShared<FLoreSourceControlBranch>(**BranchPtr); // Copy-on-write.

			const bool bHeadLocalEmpty = LoreSourceControlHelpers::IsEmptyOrZeros(InDescription->HeadLocal);
			if (!bHeadLocalEmpty)
			{
				Branch->HeadLocal = InDescription->HeadLocal;
			}
			if (bSyncDeletedLocal)
			{
				Branch->bDeletedLocal = InDescription->bDeletedLocal;
			}

			const bool bHeadRemoteEmpty = LoreSourceControlHelpers::IsEmptyOrZeros(InDescription->HeadRemote);
			if (!bHeadRemoteEmpty)
			{
				Branch->HeadRemote = InDescription->HeadRemote;
			}
			if (bSyncDeletedRemote)
			{
				Branch->bDeletedRemote = InDescription->bDeletedRemote;
			}

			*BranchPtr = Branch;
		}
		else
		{
			Branches.Add(InDescription->Id, InDescription);
		}
	}
	LoreSourceControlCached::Lock.Unlock();
}

static void UpdateBranchCache(const FString& InRepositoryRoot, const TArray<FLoreSourceControlBranchRef>& InBranches)
{
	LoreSourceControlCached::Lock.Lock();
	{
		TMap<FString, FLoreSourceControlBranchRef>& Branches = LoreSourceControlCached::Branches.FindOrAdd(InRepositoryRoot);

		Branches.Reset();
		Branches.Reserve(InBranches.Num());

		for (const FLoreSourceControlBranchRef& Branch : InBranches)
		{
			Branches.Add(Branch->Id, Branch);
		}
	}
	LoreSourceControlCached::Lock.Unlock();
}

// Never inserts: a remote-view info only knows remote state, so an uncached branch stays uncached.
static void UpdateBranchCacheRemote(const FString& InRepositoryRoot, const FLoreSourceControlBranchRef& InDescription)
{
	LoreSourceControlCached::Lock.Lock();
	{
		if (TMap<FString, FLoreSourceControlBranchRef>* Branches = LoreSourceControlCached::Branches.Find(InRepositoryRoot))
		{
			if (FLoreSourceControlBranchRef* BranchPtr = Branches->Find(InDescription->Id))
			{
				// Copy-on-write: readers may hold the cached ref.
				FLoreSourceControlBranchRef Branch = MakeShared<FLoreSourceControlBranch>(**BranchPtr);
				if (!InDescription->HeadRemote.IsEmpty())
				{
					Branch->HeadRemote = InDescription->HeadRemote;
				}
				Branch->bDeletedRemote = InDescription->bDeletedRemote;
				*BranchPtr = Branch;
			}
		}
	}
	LoreSourceControlCached::Lock.Unlock();
}

static void UpdateRevisionCache(const FString& InRepositoryRoot, const TArray<FLoreSourceControlSnapshotRef>& InRevisions)
{
	LoreSourceControlCached::Lock.Lock();
	{
		TMap<FString, FLoreSourceControlSnapshotRef>& Revisions = LoreSourceControlCached::Revisions.FindOrAdd(InRepositoryRoot);

		for (const FLoreSourceControlSnapshotRef& Revision : InRevisions)
		{
			Revisions.Add(Revision->Id, Revision);
		}
	}
	LoreSourceControlCached::Lock.Unlock();
}

// Submittability is only evaluated when a file becomes combined; this relies on the cache being reset whenever the submittable rules can change (project, provider, mounts).
template <typename ContainerType>
static void UpdateCombinedChangesCache(const FString& InRepositoryRoot, const ContainerType& InFiles, const TSet<FString>& InChanged)
{
	const FLoreSourceControlSubmittable& Submittable = FLoreSourceControlModule::Get().GetSubmittable();

	LoreSourceControlCached::Lock.Lock();
	{
		const TSet<FString>& BranchChanges = LoreSourceControlCached::BranchChanges.FindOrAdd(InRepositoryRoot);
		const TSet<FString>& UnsavedChanges = LoreSourceControlCached::UnsavedChanges.FindOrAdd(InRepositoryRoot);
		TSet<FString>& CombinedChanges = LoreSourceControlCached::CombinedChanges.FindOrAdd(InRepositoryRoot);
		TSet<FString>& SubmittableChanges = LoreSourceControlCached::SubmittableChanges.FindOrAdd(InRepositoryRoot);

		if (InFiles.Num() > 0)
		{
			// Only the given files can have changed; a file stays combined while it's in either branch or unsaved changes.
			auto UpdateFile = [&BranchChanges, &UnsavedChanges, &CombinedChanges, &SubmittableChanges, &Submittable](const FString& File)
			{
				if (BranchChanges.Contains(File) || UnsavedChanges.Contains(File))
				{
					const bool bIsAlreadyCombined = CombinedChanges.Contains(File);

					if (!bIsAlreadyCombined)
					{
						CombinedChanges.Add(File);
					}
					if (!bIsAlreadyCombined && Submittable.IsFileSubmittable(File))
					{
						SubmittableChanges.Add(File);
					}
				}
				else
				{
					CombinedChanges.Remove(File);
					SubmittableChanges.Remove(File);
				}
			};

			for (const FString& File : InFiles)
			{
				UpdateFile(File);
			}
			for (const FString& File : InChanged)
			{
				UpdateFile(File);
			}
		}
		else
		{
			TSet<FString> NewCombinedChanges;
			NewCombinedChanges.Append(BranchChanges);
			NewCombinedChanges.Append(UnsavedChanges);

			for (const FString& File : CombinedChanges)
			{
				if (!NewCombinedChanges.Contains(File))
				{
					SubmittableChanges.Remove(File);
				}
			}
			for (const FString& File : NewCombinedChanges)
			{
				if (!CombinedChanges.Contains(File) && Submittable.IsFileSubmittable(File))
				{
					SubmittableChanges.Add(File);
				}
			}

			CombinedChanges = MoveTemp(NewCombinedChanges);
		}
	}
	LoreSourceControlCached::Lock.Unlock();
}

static void UpdateBranchChangesCache(const FString& InRepositoryRoot, const TArray<FString>& InFiles, const TSet<FString>& InChanged)
{
	if (InFiles.Num() > 0)
	{
		LoreSourceControlCached::Lock.Lock();
		{
			TSet<FString>& BranchChanges = LoreSourceControlCached::BranchChanges.FindOrAdd(InRepositoryRoot);

			for (const FString& File : InFiles)
			{
				BranchChanges.Remove(File);
			}
			for (const FString& File : InChanged)
			{
				BranchChanges.Emplace(File);
			}
		}
		LoreSourceControlCached::Lock.Unlock();
	}
	else
	{
		LoreSourceControlCached::Lock.Lock();
		{
			LoreSourceControlCached::BranchChanges.Emplace(InRepositoryRoot, InChanged);
		}
		LoreSourceControlCached::Lock.Unlock();
	}

	UpdateCombinedChangesCache(InRepositoryRoot, InFiles, InChanged);
}

template <typename ContainerType>
static void UpdateUnsavedChangesCache(const FString& InRepositoryRoot, const ContainerType& InFiles, const TSet<FString>& InChanged)
{
	if (InFiles.Num() > 0)
	{
		LoreSourceControlCached::Lock.Lock();
		{
			TSet<FString>& UnsavedChanges = LoreSourceControlCached::UnsavedChanges.FindOrAdd(InRepositoryRoot);

			for (const FString& File : InFiles)
			{
				UnsavedChanges.Remove(File);
			}
			for (const FString& File : InChanged)
			{
				UnsavedChanges.Emplace(File);
			}
		}
		LoreSourceControlCached::Lock.Unlock();
	}
	else
	{
		LoreSourceControlCached::Lock.Lock();
		{
			LoreSourceControlCached::UnsavedChanges.Emplace(InRepositoryRoot, InChanged);
		}
		LoreSourceControlCached::Lock.Unlock();
	}

	UpdateCombinedChangesCache(InRepositoryRoot, InFiles, InChanged);
}

template <typename ContainerType>
static void UpdateDirectoryChangesCache(const FString& InRepositoryRoot, const ContainerType& InDirectories, const TSet<FString>& InChanged)
{
	if (InDirectories.Num() > 0)
	{
		LoreSourceControlCached::Lock.Lock();
		{
			TSet<FString>& DirectoryChanges = LoreSourceControlCached::DirectoryChanges.FindOrAdd(InRepositoryRoot);

			for (const FString& Directory : InDirectories)
			{
				DirectoryChanges.Remove(Directory);
			}
			for (const FString& Directory : InChanged)
			{
				DirectoryChanges.Emplace(Directory);
			}
		}
		LoreSourceControlCached::Lock.Unlock();
	}
	else
	{
		LoreSourceControlCached::Lock.Lock();
		{
			LoreSourceControlCached::DirectoryChanges.Emplace(InRepositoryRoot, InChanged);
		}
		LoreSourceControlCached::Lock.Unlock();
	}
}

static void UpdateRewoundCache(const FString& InRepositoryRoot, bool bRewound)
{
	LoreSourceControlCached::Lock.Lock();
	{
		LoreSourceControlCached::LocalRewound.Add(InRepositoryRoot, bRewound);
	}
	LoreSourceControlCached::Lock.Unlock();
}

} // namespace Helpers

// Caches populated from events that any call may emit, applied once the call is done.
namespace Helpers
{

struct FRepositoryStatusRevisionCache
{
	void Capture(FLoreRepositoryStatusRevisionEventDataView InEvent)
	{
		bPopulated = true;
		RepositoryId = InEvent.GetRepository().ToString();
		BranchId = InEvent.GetBranch().ToString();
		StagedRevisionId = InEvent.GetRevisionStaged().ToString();
		MergedRevisionId = InEvent.GetRevisionMerged().ToString();
		MergedParentRevisionId = InEvent.GetRevisionMergedParentBranch().ToString();
		CurrentRevisionId = InEvent.GetRevision().ToString();
		LocalHeadRevisionId = InEvent.GetRevisionLocal().ToString();
		RemoteHeadRevisionId = InEvent.GetRevisionRemote().ToString();
		CurrentRevisionNumber = InEvent.GetRevisionNumber();
		LocalHeadRevisionNumber = InEvent.GetRevisionLocalNumber();
		RemoteHeadRevisionNumber = InEvent.GetRevisionRemoteNumber();
		bRemoteAvailable = InEvent.IsRemoteAvailable();
		bRemoteAuthorized = InEvent.IsRemoteAuthorized();
		bLocalAhead = InEvent.IsLocalAhead();
		bRemoteAhead = InEvent.IsRemoteAhead();
	}

	void Apply(const FString& InRepositoryRoot) const
	{
		if (!bPopulated)
		{
			return;
		}

		LoreSourceControlCached::Lock.Lock();
		{
			LoreSourceControlCached::LocalRepositoryId.Emplace(InRepositoryRoot, RepositoryId);
			LoreSourceControlCached::LocalBranchId.Emplace(InRepositoryRoot, BranchId);
			LoreSourceControlCached::StagedRevisionId.Emplace(InRepositoryRoot, StagedRevisionId);
			LoreSourceControlCached::MergedRevisionId.Emplace(InRepositoryRoot, MergedRevisionId);
			LoreSourceControlCached::MergedParentRevisionId.Emplace(InRepositoryRoot, MergedParentRevisionId);
			LoreSourceControlCached::CurrentRevisionId.Emplace(InRepositoryRoot, CurrentRevisionId);
			LoreSourceControlCached::RemoteAvailable.Emplace(InRepositoryRoot, bRemoteAvailable);
			LoreSourceControlCached::RemoteAuthorized.Emplace(InRepositoryRoot, bRemoteAuthorized);
			LoreSourceControlCached::LocalAhead.Emplace(InRepositoryRoot, bLocalAhead);
			LoreSourceControlCached::RemoteAhead.Emplace(InRepositoryRoot, bRemoteAhead);
		}
		LoreSourceControlCached::Lock.Unlock();

		TArray<FString> Keys{ CurrentRevisionId, LocalHeadRevisionId, RemoteHeadRevisionId };
		TArray<uint64> Values{ CurrentRevisionNumber, LocalHeadRevisionNumber, RemoteHeadRevisionNumber };
		UpdateGuidCache(Keys, Values);

		UpdateBranchCache(InRepositoryRoot, BranchId, LocalHeadRevisionId, RemoteHeadRevisionId);
	}

	bool bPopulated = false;

	FString RepositoryId;
	FString BranchId;
	FString StagedRevisionId;
	FString MergedRevisionId;
	FString MergedParentRevisionId;
	FString CurrentRevisionId;
	FString LocalHeadRevisionId;
	FString RemoteHeadRevisionId;
	uint64 CurrentRevisionNumber = 0;
	uint64 LocalHeadRevisionNumber = 0;
	uint64 RemoteHeadRevisionNumber = 0;

	bool bRemoteAvailable = true;
	bool bRemoteAuthorized = true;
	bool bLocalAhead = false;
	bool bRemoteAhead = false;
};

struct FBranchInfoCache
{
	void Capture(FLoreBranchInfoEventDataView InEvent)
	{
		bPopulated = true;
		BranchId = InEvent.GetId().ToString();
		LocalHeadRevisionId = InEvent.GetLatest().ToString();
		RemoteHeadRevisionId = InEvent.GetLatestRemote().ToString();
	}

	void Apply(const FString& InRepositoryRoot) const
	{
		if (!bPopulated)
		{
			return;
		}

		UpdateBranchCache(InRepositoryRoot, BranchId, LocalHeadRevisionId, RemoteHeadRevisionId);
	}

	bool bPopulated = false;

	FString BranchId;
	FString LocalHeadRevisionId;
	FString RemoteHeadRevisionId;
};

// Captures the repository status revision and branch info events that any call may emit incidentally.
struct FIncidentalCaches
{
	void Capture(FLoreEventView InEvent)
	{
		if (FLoreRepositoryStatusRevisionEventDataView RevisionEvent = InEvent.AsRepositoryStatusRevision())
		{
			RevisionCache.Capture(RevisionEvent);
		}
		else if (FLoreBranchInfoEventDataView BranchEvent = InEvent.AsBranchInfo())
		{
			BranchCache.Capture(BranchEvent);
		}
	}

	void Apply(const FString& InRepositoryRoot) const
	{
		RevisionCache.Apply(InRepositoryRoot);
		BranchCache.Apply(InRepositoryRoot);
	}

	FRepositoryStatusRevisionCache RevisionCache;
	FBranchInfoCache BranchCache;
};

// Drives the progress feedback of the branch calls that stream push, merge, sync or commit progress events.
class FBranchProgress
{
public:
	// Construct on the calling thread, the handler may not be invoked on it.
	FBranchProgress()
		: bProgress(LoreSourceControlProgress::bProgressThread)
	{
	}

	void Handle(FLoreEventView InEvent)
	{
		if (FLoreBranchPushFragmentBeginEventDataView PushFragmentBeginEvent = InEvent.AsBranchPushFragmentBegin())
		{
			// Lore uploads the linked repositories, or the layers, of a push at the same time, so their uploads share one progress.		

			if (RepositoryProgresses.Num() > 0)
			{
				// The progress dialog keeps the total a progress begins with, so a new total begins a new progress.
				Progress.Reset();
			}

			RepositoryProgresses.Add({ PushFragmentBeginEvent.GetRepository(), PushFragmentBeginEvent.GetFragments() });

			const uint64 Total = Algo::TransformAccumulate(RepositoryProgresses, &FRepositoryProgress::Total, uint64(0));
			Begin(Total);

			const uint64 Complete = Algo::TransformAccumulate(RepositoryProgresses, &FRepositoryProgress::Complete, uint64(0));
			EnterProgress(Complete);
		}
		else if (FLoreBranchPushFragmentProgressEventDataView PushFragmentProgressEvent = InEvent.AsBranchPushFragmentProgress())
		{
			if (FRepositoryProgress* RepositoryProgress = RepositoryProgresses.FindByPredicate([&PushFragmentProgressEvent](const FRepositoryProgress& Other) { return Other.Repository == PushFragmentProgressEvent.GetRepository() && !Other.bEnded; }))
			{
				RepositoryProgress->Complete = PushFragmentProgressEvent.GetComplete();
			}

			const uint64 Complete = Algo::TransformAccumulate(RepositoryProgresses, &FRepositoryProgress::Complete, uint64(0));
			EnterProgress(Complete);
		}
		else if (FLoreBranchPushFragmentEndEventDataView PushFragmentEndEvent = InEvent.AsBranchPushFragmentEnd())
		{
			if (FRepositoryProgress* RepositoryProgress = RepositoryProgresses.FindByPredicate([&PushFragmentEndEvent](const FRepositoryProgress& Other) { return Other.Repository == PushFragmentEndEvent.GetRepository() && !Other.bEnded; }))
			{
				RepositoryProgress->Complete = RepositoryProgress->Total;
				RepositoryProgress->bEnded = true;
			}

			const bool bAllEnded = Algo::AllOf(RepositoryProgresses, &FRepositoryProgress::bEnded);
			if (bAllEnded)
			{
				Reset();
			}
		}
		else if (InEvent.AsBranchMergeAbortBegin() || InEvent.AsBranchMergeIntoSyncBegin() || InEvent.AsBranchMergeStartBegin() || InEvent.AsBranchSwitchBegin() || InEvent.AsRevisionCommitBegin() || InEvent.AsRevisionRestoreSyncBegin())
		{
			ensureMsgf(!Progress.IsValid(), TEXT("This should not happen."));
		}
		else if (InEvent.AsBranchMergeAbortEnd() || InEvent.AsBranchMergeIntoFileEnd() || InEvent.AsBranchMergeIntoFragmentEnd() || InEvent.AsBranchMergeIntoSyncEnd() || InEvent.AsBranchMergeStartEnd() || InEvent.AsBranchSwitchEnd() || InEvent.AsRevisionCommitEnd() || InEvent.AsRevisionSyncRevision() || InEvent.AsRevisionRestoreSyncEnd())
		{
			Progress.Reset();
		}
		else if (FLoreBranchMergeIntoFileBeginEventDataView MergeIntoFileBeginEvent = InEvent.AsBranchMergeIntoFileBegin())
		{
			Begin(MergeIntoFileBeginEvent.GetCount());
		}
		else if (InEvent.AsBranchMergeIntoFile())
		{
			if (Progress.IsValid())
			{
				Progress->EnterDelta(1);
			}
		}
		else if (FLoreBranchMergeIntoFragmentBeginEventDataView MergeIntoFragmentBeginEvent = InEvent.AsBranchMergeIntoFragmentBegin())
		{
			Begin(MergeIntoFragmentBeginEvent.GetFragments());
		}
		else if (FLoreBranchMergeIntoFragmentProgressEventDataView MergeIntoFragmentProgressEvent = InEvent.AsBranchMergeIntoFragmentProgress())
		{
			EnterProgress(MergeIntoFragmentProgressEvent.GetComplete());
		}
		else if (FLoreRevisionSyncProgressEventDataView SyncEvent = InEvent.AsRevisionSyncProgress())
		{
			if (!SyncEvent.IsDiscoveryComplete())
			{
				ensure(!Progress.IsValid());
				return;
			}
			// Falls back to file counts when the sync reports no byte totals.
			const bool bBytes = SyncEvent.GetBytesUpdateTotal() != 0;
			if (!Progress.IsValid())
			{
				Begin(bBytes ? SyncEvent.GetBytesUpdateTotal() : SyncEvent.GetFileUpdateTotal() + SyncEvent.GetFileDeleteTotal());
			}
			EnterProgress(bBytes ? SyncEvent.GetBytesUpdate() : SyncEvent.GetFileUpdate() + SyncEvent.GetFileDelete());
		}
		else if (FLoreRevisionCommitProgressEventDataView CommitEvent = InEvent.AsRevisionCommitProgress())
		{
			const FLoreRevisionCommitCountDataView Count = CommitEvent.GetCount();
			if (!Count.IsDiscoveryComplete())
			{
				ensure(!Progress.IsValid());
				return;
			}
			if (!Progress.IsValid())
			{
				Begin(Count.GetBytesTotal());
			}
			EnterProgress(Count.GetBytesTransferred());
		}
	}

	void Reset()
	{
		Progress.Reset();
		RepositoryProgresses.Reset();
	}

private:
	struct FRepositoryProgress
	{
		FLoreRepositoryId Repository;
		uint64 Total = 0;
		uint64 Complete = 0;
		bool bEnded = false;
	};

	void Begin(uint64 InTotal)
	{
		using namespace LoreSourceControlProgress;

		ensureMsgf(!Progress.IsValid(), TEXT("This should not happen."));

		Progress = bProgress ? MakeUnique<FScopedProgress>(StaticCast<int64>(InTotal)) : nullptr;
	}

	void EnterProgress(uint64 InCurrent)
	{
		if (Progress.IsValid())
		{
			Progress->EnterProgress(StaticCast<int64>(InCurrent));
		}
	}

private:
	TUniquePtr<LoreSourceControlProgress::FScopedProgress> Progress;
	TArray<FRepositoryProgress> RepositoryProgresses;
	bool bProgress;
};

} // namespace Helpers

namespace Helpers
{

// Builds the global arguments shared by every library call, reading the current CVar configuration.
static FLoreGlobalArgs MakeGlobalArgs(const FString& InRepositoryPath, const FString& InCorrelationId)
{
	const int32 KeepAliveSeconds = CVarLoreRevisionControlStoreKeepAliveSeconds.GetValueOnAnyThread();

	FLoreGlobalArgs Globals{};
	Globals
		.SetRepositoryPath(InRepositoryPath)
		.SetCorrelationId(InCorrelationId)
		.SetIdentity(LoreSourceControlCached::GetUserId())
		.SetNoGc(CVarLoreRevisionControlNoGarbageCollection.GetValueOnAnyThread())
		.SetStoreKeepAlive(KeepAliveSeconds > 0)
		.SetStoreKeepAliveSeconds(KeepAliveSeconds);

	return Globals;
}

} // namespace Helpers

namespace Json
{

// Type serializers.
template <typename W, typename T>
void Serialize(W& Writer, const FString& Key, const T& Value)
{
	Writer->WriteValue(Key, Value);
}

template <typename W>
void Serialize(W& Writer, const FString& Key, const uint64_t& Value)
{
	// Required for Linux.
	Writer->template WriteValue<uint64>(Key, StaticCast<uint64>(Value));
}

template <typename W>
void Serialize(W& Writer, const FString& Key, const lore_branch_location_t& Value)
{
	switch (Value)
	{
	case LORE_BRANCH_LOCATION_LOCAL:
		Serialize(Writer, Key, TEXT("local"));
		break;
	case LORE_BRANCH_LOCATION_REMOTE:
		Serialize(Writer, Key, TEXT("remote"));
		break;
	default:
		Serialize(Writer, Key, TEXT("<unsupported>"));
		break;
	}
}

// Object serializers.
template <typename W>
void Serialize(W& Writer, const FLoreBranchPointView& Data)
{
	Writer->WriteObjectStart();
	Serialize(Writer, TEXT("branch"), Data.GetBranch().ToString());
	Serialize(Writer, TEXT("revision"), Data.GetRevision().ToString());
	Writer->WriteObjectEnd();
}

template <typename W>
void Serialize(W& Writer, const FString& Key, const FLoreBranchPointArrayView& Value)
{
	Writer->WriteArrayStart(Key);
	for (const FLoreBranchPointView Point : Value)
	{
		Serialize(Writer, Point);
	}
	Writer->WriteArrayEnd();
}

template <typename W>
void Serialize(W& Writer, const FLoreBranchInfoEventDataView& Data)
{
	Writer->WriteObjectStart();
	Serialize(Writer, TEXT("tagName"), TEXT("branchInfo"));
	Writer->WriteObjectStart(TEXT("data"));
	Serialize(Writer, TEXT("id"), Data.GetId().ToString());
	Serialize(Writer, TEXT("name"), Data.GetName().ToString());
	Serialize(Writer, TEXT("category"), Data.GetCategory().ToString());
	Serialize(Writer, TEXT("latest"), Data.GetLatest().ToString());
	Serialize(Writer, TEXT("latestRemote"), Data.GetLatestRemote().ToString());
	Serialize(Writer, TEXT("parent"), Data.GetParent().ToString());
	Serialize(Writer, TEXT("branchPoint"), Data.GetBranchPoint().ToString());
	Serialize(Writer, TEXT("stack"), Data.GetStack());
	Serialize(Writer, TEXT("creator"), Data.GetCreator().ToString());
	Serialize(Writer, TEXT("created"), StaticCast<uint64_t>(Data.GetCreated()));
	Serialize(Writer, TEXT("archived"), Data.IsArchived());
	Writer->WriteObjectEnd();
	Writer->WriteObjectEnd();
}

template <typename W>
void Serialize(W& Writer, const FLoreBranchListBeginEventDataView& Data)
{
	Writer->WriteObjectStart();
	Serialize(Writer, TEXT("tagName"), TEXT("branchListBegin"));
	Writer->WriteObjectStart(TEXT("data"));
	Serialize(Writer, TEXT("location"), Data.GetLocation());
	Writer->WriteObjectEnd();
	Writer->WriteObjectEnd();
}

template <typename W>
void Serialize(W& Writer, const FLoreBranchListEntryEventDataView& Data)
{
	Writer->WriteObjectStart();
	Serialize(Writer, TEXT("tagName"), TEXT("branchListEntry"));
	Writer->WriteObjectStart(TEXT("data"));
	Serialize(Writer, TEXT("location"), Data.GetLocation());
	Serialize(Writer, TEXT("id"), Data.GetId().ToString());
	Serialize(Writer, TEXT("name"), Data.GetName().ToString());
	Serialize(Writer, TEXT("category"), Data.GetCategory().ToString());
	Serialize(Writer, TEXT("latest"), Data.GetLatest().ToString());
	Serialize(Writer, TEXT("stack"), Data.GetStack());
	Serialize(Writer, TEXT("creator"), Data.GetCreator().ToString());
	Serialize(Writer, TEXT("created"), StaticCast<uint64_t>(Data.GetCreated()));
	Serialize(Writer, TEXT("isCurrent"), Data.IsCurrent());
	Writer->WriteObjectEnd();
	Writer->WriteObjectEnd();
}

template <typename W>
void Serialize(W& Writer, const FLoreBranchListEndEventDataView& Data)
{
	Writer->WriteObjectStart();
	Serialize(Writer, TEXT("tagName"), TEXT("branchListEnd"));
	Writer->WriteObjectStart(TEXT("data"));
	Serialize(Writer, TEXT("location"), Data.GetLocation());
	Serialize(Writer, TEXT("count"), StaticCast<uint64_t>(Data.GetCount()));
	Writer->WriteObjectEnd();
	Writer->WriteObjectEnd();
}

template <typename W>
void Serialize(W& Writer, const FLoreRevisionInfoEventDataView& Data)
{
	Writer->WriteObjectStart();
	Serialize(Writer, TEXT("tagName"), TEXT("revisionInfo"));
	Writer->WriteObjectStart(TEXT("data"));
	Serialize(Writer, TEXT("repository"), Data.GetRepository().ToString());
	Serialize(Writer, TEXT("revision"), Data.GetRevision().ToString());
	Serialize(Writer, TEXT("revisionNumber"), StaticCast<uint64_t>(Data.GetRevisionNumber()));
	Writer->WriteArrayStart(TEXT("parent"));
	Writer->WriteValue(Data.GetParentFirst().ToString());
	Writer->WriteValue(Data.GetParentOther().ToString());
	Writer->WriteArrayEnd();
	Writer->WriteObjectEnd();
	Writer->WriteObjectEnd();
}

template <typename W>
void Serialize(W& Writer, const FLoreRevisionHistoryEventDataView& Data)
{
	Writer->WriteObjectStart();
	Serialize(Writer, TEXT("tagName"), TEXT("revisionHistory"));
	Writer->WriteObjectStart(TEXT("data"));
	Serialize(Writer, TEXT("repository"), Data.GetRepository().ToString());
	Serialize(Writer, TEXT("branch"), Data.GetBranch().ToString());
	Writer->WriteObjectEnd();
	Writer->WriteObjectEnd();
}

template <typename W>
void Serialize(W& Writer, const FLoreRevisionHistoryEntryEventDataView& Data)
{
	Writer->WriteObjectStart();
	Serialize(Writer, TEXT("tagName"), TEXT("revisionHistoryEntry"));
	Writer->WriteObjectStart(TEXT("data"));
	Serialize(Writer, TEXT("revision"), Data.GetRevision().ToString());
	Serialize(Writer, TEXT("revisionNumber"), StaticCast<uint64_t>(Data.GetRevisionNumber()));
	Writer->WriteArrayStart(TEXT("parent"));
	Writer->WriteValue(Data.GetParentFirst().ToString());
	Writer->WriteValue(Data.GetParentOther().ToString());
	Writer->WriteArrayEnd();
	Writer->WriteObjectEnd();
	Writer->WriteObjectEnd();
}

template <typename W>
void Serialize(W& Writer, const FLoreRepositoryDataEventDataView& Data)
{
	Writer->WriteObjectStart();
	Serialize(Writer, TEXT("tagName"), TEXT("repositoryData"));
	Writer->WriteObjectStart(TEXT("data"));
	Serialize(Writer, TEXT("remote_url"), Data.GetRemoteUrl().ToString());
	Serialize(Writer, TEXT("id"), Data.GetId().ToString());
	Serialize(Writer, TEXT("name"), Data.GetName().ToString());
	Serialize(Writer, TEXT("description"), Data.GetDescription().ToString());
	Serialize(Writer, TEXT("default_branch"), Data.GetDefaultBranch().ToString());
	Serialize(Writer, TEXT("default_branch_name"), Data.GetDefaultBranchName().ToString());
	Serialize(Writer, TEXT("creator"), Data.GetCreator().ToString());
	Serialize(Writer, TEXT("created"), StaticCast<uint64_t>(Data.GetCreated()));
	Writer->WriteObjectEnd();
	Writer->WriteObjectEnd();
}

template <typename W>
void Serialize(W& Writer, const FLoreMetadataEventDataView& Data)
{
	const FString Key = Data.GetKey().ToString();
	const FLoreMetadataView MetadataValue = Data.GetValue();
	FString Type;
	FString Value = Helpers::ToString(MetadataValue);

	switch (MetadataValue.GetType())
	{
	case LORE_METADATA_TYPE_ADDRESS:
		Type = TEXT("address");
		break;
	case LORE_METADATA_TYPE_BOOLEAN:
		// The shared helper capitalizes booleans for display, the JSON keeps them lowercase.
		Type = TEXT("boolean");
		Value = MetadataValue.GetBoolean() ? TEXT("true") : TEXT("false");
		break;
	case LORE_METADATA_TYPE_BINARY:
		Type = TEXT("binary");
		break;
	case LORE_METADATA_TYPE_CONTEXT:
		Type = TEXT("context");
		break;
	case LORE_METADATA_TYPE_HASH:
		Type = TEXT("hash");
		break;
	case LORE_METADATA_TYPE_NUMERIC:
		Type = TEXT("numeric");
		break;
	case LORE_METADATA_TYPE_STRING:
		Type = TEXT("string");
		break;
	default:
		break;
	}

	Writer->WriteObjectStart();
	Serialize(Writer, TEXT("tagName"), TEXT("metadata"));
	Writer->WriteObjectStart(TEXT("data"));
	Serialize(Writer, TEXT("key"), Key);
	Writer->WriteObjectStart(TEXT("value"));
	Serialize(Writer, TEXT("tagName"), Type);
	Serialize(Writer, TEXT("data"), Value);
	Writer->WriteObjectEnd();
	Writer->WriteObjectEnd();
	Writer->WriteObjectEnd();
}

template <typename W>
void Serialize(W& Writer, const FLoreAuthUserInfoEventDataView& Data)
{
	Writer->WriteObjectStart();
	Serialize(Writer, TEXT("tagName"), TEXT("authUserInfo"));
	Writer->WriteObjectStart(TEXT("data"));
	Serialize(Writer, TEXT("id"), Data.GetId().ToString());
	Serialize(Writer, TEXT("name"), Data.GetName().ToString());
	Writer->WriteObjectEnd();
	Writer->WriteObjectEnd();
}

template <typename W>
void Serialize(W& Writer, const FLoreCompleteEventDataView& Data)
{
	Writer->WriteObjectStart();
	Serialize(Writer, TEXT("tagName"), TEXT("complete"));
	Writer->WriteObjectStart(TEXT("data"));
	Serialize(Writer, TEXT("status"), Data.GetStatus());
	Writer->WriteObjectEnd();
	Writer->WriteObjectEnd();
}

template <typename W>
void Serialize(W& Writer, const FLoreEndEventDataView& Data)
{
	// The end payload is a placeholder with no getter, so it is always serialized as zero.
	Writer->WriteObjectStart();
	Serialize(Writer, TEXT("tagName"), TEXT("end"));
	Writer->WriteObjectStart(TEXT("data"));
	Serialize(Writer, TEXT("unused"), uint32(0));
	Writer->WriteObjectEnd();
	Writer->WriteObjectEnd();
}

template <typename T>
FString ToJsonString(const T& Data)
{
	FString JsonString;
	auto JsonWriter = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR> >::Create(&JsonString);
	Json::Serialize(JsonWriter, Data);
	JsonWriter->Close();

	return JsonString;
}

TSharedPtr<FJsonObject> FromJsonString(const FString& JsonString)
{
	const TSharedRef<TJsonReader<>> JsonReader = TJsonReaderFactory<>::Create(JsonString);
	TSharedPtr<FJsonObject> JsonObject;
	FJsonSerializer::Deserialize(JsonReader, JsonObject);
	return JsonObject;
}

}

// Forwards the events of the invoked methods.
namespace Helpers
{

// Captures the events cached once the call is done, and hands the ones the invoked methods emit to the handler as JSON.
static void ForwardInvokeEvent(FLoreEventView InEvent, const LoreSourceControlAPI::FOnEvent& InHandler, const FString& InCorrelationId, FIncidentalCaches& OutCaches)
{
	OutCaches.Capture(InEvent);

	FString JsonString;
	if (const FLoreCompleteEventDataView CompleteEvent = InEvent.AsComplete())
	{
		JsonString = Json::ToJsonString(CompleteEvent);
	}
	else if (const FLoreEndEventDataView EndEvent = InEvent.AsEnd())
	{
		JsonString = Json::ToJsonString(EndEvent);
	}
	else if (const FLoreBranchInfoEventDataView BranchInfoEvent = InEvent.AsBranchInfo())
	{
		JsonString = Json::ToJsonString(BranchInfoEvent);
	}
	else if (const FLoreBranchListBeginEventDataView BranchListBeginEvent = InEvent.AsBranchListBegin())
	{
		JsonString = Json::ToJsonString(BranchListBeginEvent);
	}
	else if (const FLoreBranchListEntryEventDataView BranchListEntryEvent = InEvent.AsBranchListEntry())
	{
		JsonString = Json::ToJsonString(BranchListEntryEvent);
	}
	else if (const FLoreBranchListEndEventDataView BranchListEndEvent = InEvent.AsBranchListEnd())
	{
		JsonString = Json::ToJsonString(BranchListEndEvent);
	}
	else if (const FLoreRepositoryDataEventDataView RepositoryDataEvent = InEvent.AsRepositoryData())
	{
		JsonString = Json::ToJsonString(RepositoryDataEvent);
	}
	else if (const FLoreRevisionInfoEventDataView RevisionInfoEvent = InEvent.AsRevisionInfo())
	{
		JsonString = Json::ToJsonString(RevisionInfoEvent);
	}
	else if (const FLoreRevisionHistoryEventDataView RevisionHistoryEvent = InEvent.AsRevisionHistory())
	{
		JsonString = Json::ToJsonString(RevisionHistoryEvent);
	}
	else if (const FLoreRevisionHistoryEntryEventDataView RevisionHistoryEntryEvent = InEvent.AsRevisionHistoryEntry())
	{
		JsonString = Json::ToJsonString(RevisionHistoryEntryEvent);
	}
	else if (const FLoreMetadataEventDataView MetadataEvent = InEvent.AsMetadata())
	{
		JsonString = Json::ToJsonString(MetadataEvent);
	}
	else if (const FLoreAuthUserInfoEventDataView AuthUserInfoEvent = InEvent.AsAuthUserInfo())
	{
		JsonString = Json::ToJsonString(AuthUserInfoEvent);
	}
	else
	{
		return;
	}

	InHandler.ExecuteIfBound(InCorrelationId, TEXT("lore:event"), JsonString);
}

} // namespace Helpers

namespace LoreSourceControlHelpers
{

// Queries all files that are locked on a given branch by a given user.
bool RunLockQuery(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	const FString& InOwner,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TArray<FLoreSourceControlLock>& OutLocks)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		const auto Handler = [&InRepositoryRoot, &OutLocks](FLoreEventView Event, uint64 UserContext) {
			if (FLoreLockFileQueryEventDataView QueryEvent = Event.AsLockFileQuery())
			{
				FString AbsolutePath = ToPath(InRepositoryRoot, QueryEvent.GetPath());
				FString Branch = QueryEvent.GetBranch().ToString();
				FString Owner = QueryEvent.GetOwner().ToString();

				OutLocks.Add(FLoreSourceControlLock{ MoveTemp(AbsolutePath), MoveTemp(Branch), MoveTemp(Owner) });
			}
			};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreLockFileQueryArgs Args{};
		Args
			.SetBranch(InBranch)
			.SetOwner(InOwner);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreLockFileQuery(Globals, Args, Callback);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		return Result.IsSuccess();
	}
}

// Queries all files that are locked on a given branch.
bool RunLockQuery(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutLockedByYou,
	TSet<FString>& OutLockedByOther)
{
	TArray<FLoreSourceControlLock> Locks;
	if (!RunLockQuery(InRepositoryRoot, InBranch, FString(), OutMessages, OutWarnings, OutErrors, Locks))
	{
		return false;
	}

	OutLockedByYou.Reserve(Locks.Num());
	OutLockedByOther.Reserve(Locks.Num());

	const FString UserId = LoreSourceControlCached::GetUserId();
	for (FLoreSourceControlLock& Lock : Locks)
	{
		if (Lock.Owner.Equals(UserId))
		{
			OutLockedByYou.Add(MoveTemp(Lock.AbsolutePath));
		}
		else
		{
			OutLockedByOther.Add(MoveTemp(Lock.AbsolutePath));
		}
	}

	return true;
}

// Queries all files that are not at the head revision.
bool RunHeadQuery(
	const FString& InRepositoryRoot,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		const FString& SourceRevisionId = LoreSourceControlCached::GetLocalRevisionId(InRepositoryRoot);
		const FString& TargetRevisionId = LoreSourceControlCached::GetLatestRevisionId(InRepositoryRoot);
		const bool bSourceRevisionEmpty = LoreSourceControlHelpers::IsEmptyOrZeros(SourceRevisionId);
		const bool bTargetRevisionEmpty = LoreSourceControlHelpers::IsEmptyOrZeros(TargetRevisionId);
		if (SourceRevisionId != TargetRevisionId && !bSourceRevisionEmpty && !bTargetRevisionEmpty)
		{
			FIncidentalCaches Caches;

			const auto Handler = [&InRepositoryRoot, &OutFiles, &Caches](FLoreEventView Event, uint64 UserContext)
			{
				Caches.Capture(Event);

				if (FLoreRevisionDiffFileEventDataView DiffEvent = Event.AsRevisionDiffFile())
				{
					const bool bIsFile = DiffEvent.IsOldFile() || DiffEvent.IsNewFile();
					if (bIsFile)
					{
						OutFiles.Emplace(ToPath(InRepositoryRoot, DiffEvent.GetPath()));
					}
				}
			};

			FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

			FLoreRevisionDiffArgs Args{};
			Args
				.SetRevisionSource(SourceRevisionId)
				.SetRevisionTarget(TargetRevisionId);

			FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

			FLoreResult Result = LoreCore::LoreRevisionDiff(Globals, Args, Callback);

			Caches.Apply(InRepositoryRoot);

			OutMessages.Append(MoveTemp(Result.Messages));
			OutWarnings.Append(MoveTemp(Result.Warnings));
			OutErrors.Append(MoveTemp(Result.Errors));

			if (!Result.IsSuccess())
			{
				return false;
			}
		}
	}

	return true;
}

bool RunLockStatus(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	const TArray<FString>& InFiles,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutLockedByYou,
	TSet<FString>& OutLockedByOther)
{
	using namespace Helpers;

	TArray<FString> RepositoryFiles;
	Helpers::ToRepositoryFilenames(InRepositoryRoot, InFiles, RepositoryFiles);

	if (RepositoryFiles.Num() > 0)
	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__), InFiles.Num());

		const FString UserId = LoreSourceControlCached::GetUserId();
		TSet<FString> LockedByYou;
		TSet<FString> LockedByOther;

		const auto Handler = [&InRepositoryRoot, &LockedByYou, &LockedByOther, &UserId](FLoreEventView Event, uint64 UserContext)
			{
				if (FLoreLockFileStatusEventDataView StatusEvent = Event.AsLockFileStatus())
				{
					FString AbsolutePath = ToPath(InRepositoryRoot, StatusEvent.GetPath());
					FString Owner = StatusEvent.GetOwner().ToString();

					const bool bLockByCurrentUser = Owner.Equals(UserId);
					if (bLockByCurrentUser)
					{
						LockedByYou.Add(MoveTemp(AbsolutePath));
					}
					else
					{
						LockedByOther.Add(MoveTemp(AbsolutePath));
					}
				}
			};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreLockFileStatusArgs Args{};
		Args
			.SetPaths(RepositoryFiles)
			.SetBranch(InBranch);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreLockFileStatus(Globals, Args, Callback);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}

		Swap(LockedByYou, OutLockedByYou);
		Swap(LockedByOther, OutLockedByOther);
	}

	return true;
}

// Queries the status of the given files, or of the whole workspace without files.
bool RunFileStatus(
	const FString& InRepositoryRoot,
	const TArray<FString>& InParameters,
	const TArray<FString>& InFiles,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TMap<FString, FLoreSourceControlState>& OutStates)
{
	using namespace Helpers;

	const bool bScan = InParameters.Contains(TEXT("--scan"));

	const FDateTime DateTimeNow = FDateTime::Now();

	TSet<FString> Files;
	TSet<FString> Directories;
	TSet<FString> DirectoriesDeleted;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__), InFiles.Num());

		const auto HandlerRepositoryStatusFile = [&InRepositoryRoot, &DateTimeNow, &OutStates, &Files, &Directories, &DirectoriesDeleted](FLoreRepositoryStatusFileEventDataView Event)
		{
			const FString AbsolutePath = ToPath(InRepositoryRoot, Event.GetPath());

			// TODO: Check behavior when dealing with directories.

			const bool bIsFile = (Event.GetType() == LORE_NODE_TYPE_FILE);
			if (bIsFile)
			{
				// Note:
				// It's possible to receive multiple events for the same file, because LoreLib determines
				// changes between different states (vs staged, vs merged, vs filesystem).

				if (Event.IsMerged())
				{
					FLoreSourceControlState State = ToState(AbsolutePath, Event, DateTimeNow);
					State.bMerged = true;

					OutStates.Emplace(AbsolutePath, MoveTemp(State));
				}
				else if (Event.IsStaged())
				{
					OutStates.Emplace(AbsolutePath, ToState(AbsolutePath, Event, DateTimeNow));
				}
				else
				{
					if (!OutStates.Contains(AbsolutePath))
					{
						OutStates.Emplace(AbsolutePath, ToState(AbsolutePath, Event, DateTimeNow));
					}
				}

				Files.Emplace(AbsolutePath);
			}

			const bool bIsDirectory = (Event.GetType() == LORE_NODE_TYPE_DIRECTORY);
			const bool bIsDelete = (Event.GetAction() == LORE_FILE_ACTION_DELETE);
			if (bIsDirectory)
			{
				Directories.Emplace(AbsolutePath);
			}
			if (bIsDirectory && bIsDelete)
			{
				DirectoriesDeleted.Emplace(AbsolutePath);
			}
		};

		const auto HandlerFilterExclude = [&InRepositoryRoot, &DateTimeNow, &OutStates](FLoreFilterExcludeEventDataView Event)
		{
			const FString AbsolutePath = ToPath(InRepositoryRoot, Event.GetPath());

			// TODO: Check behavior when dealing with directories.

			const bool bIsFile = !FPathViews::GetExtension(AbsolutePath).IsEmpty();
			if (bIsFile)
			{
				OutStates.Emplace(AbsolutePath, ToIgnoredState(AbsolutePath, DateTimeNow));
			}
		};

		FRepositoryStatusRevisionCache RevisionCache;

		const auto Handler = [&HandlerRepositoryStatusFile, &HandlerFilterExclude, &RevisionCache](FLoreEventView Event, uint64 UserContext)
		{
			if (FLoreRepositoryStatusFileEventDataView RepositoryEvent = Event.AsRepositoryStatusFile())
			{
				HandlerRepositoryStatusFile(RepositoryEvent);
			}
			else if (FLoreFilterExcludeEventDataView FilterEvent = Event.AsFilterExclude())
			{
				HandlerFilterExclude(FilterEvent);
			}
			else if (FLoreRepositoryStatusRevisionEventDataView RevisionEvent = Event.AsRepositoryStatusRevision())
			{
				RevisionCache.Capture(RevisionEvent);
			}
		};

		TArray<FString> RepositoryFiles;
		Helpers::ToRepositoryFilenames(InRepositoryRoot, InFiles, RepositoryFiles);

		// The Editor can request status on files outside the repository.
		// See if all files got filtered out, and if so, avoid doing a 'whole repository query' by passing in 0 paths.
		if (InFiles.Num() == 0 || RepositoryFiles.Num() > 0)
		{
			FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

			FLoreRepositoryStatusArgs Args{};
			Args
				.SetStaged(true)
				.SetScan(bScan)
				.SetSyncPoint(LoreSourceControlCached::GetBranchCategory(InRepositoryRoot) == ID_BranchCategory_Personal)
				.SetPaths(RepositoryFiles);

			FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

			FLoreResult Result = LoreCore::LoreRepositoryStatus(Globals, Args, Callback);

			RevisionCache.Apply(InRepositoryRoot);

			OutMessages.Append(MoveTemp(Result.Messages));
			OutWarnings.Append(MoveTemp(Result.Warnings));
			OutErrors.Append(MoveTemp(Result.Errors));

			if (!Result.IsSuccess())
			{
				return false;
			}

			// Update file cache.
			{
				UpdateUnsavedChangesCache(InRepositoryRoot, RepositoryFiles, Files);
			}
			// Update directory cache if there's anything to add.
			if (Directories.Num() > 0)
			{
				UpdateDirectoryChangesCache(InRepositoryRoot, Directories, Directories);
			}
		}
	}

	// Unless it scans, Lore reports a deleted directory as one entry; report the files it held as well.
	if (!bScan && DirectoriesDeleted.Num() > 0)
	{
		const FString CurrentRevisionId = LoreSourceControlCached::GetCurrentRevisionId(InRepositoryRoot);

		TSet<FString> DeletedFiles;
		if (!LoreSourceControlAPI::RunRevisionTreeWalk(InRepositoryRoot, CurrentRevisionId, DirectoriesDeleted.Array(), TArray<FString>{ TEXT("--local") }, OutMessages, OutWarnings, OutErrors, DeletedFiles))
		{
			return false;
		}

		// A scan of the files themselves reports each one with its staged and dirty flags, and is quick, as their directory is gone.
		if (DeletedFiles.Num() > 0)
		{
			TMap<FString, FLoreSourceControlState> DeletedStates;
			if (!RunFileStatus(InRepositoryRoot, TArray<FString>{ TEXT("--scan") }, DeletedFiles.Array(), OutMessages, OutWarnings, OutErrors, DeletedStates))
			{
				return false;
			}

			OutStates.Append(MoveTemp(DeletedStates));
		}
	}

	return true;
}

// Queries which of the given files are locked.
bool RunLockStatus(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	const TArray<FString>& InFiles,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TArray<FLoreSourceControlLock>& OutLocks)
{
	using namespace Helpers;

	TArray<FString> RepositoryFiles;
	Helpers::ToRepositoryFilenames(InRepositoryRoot, InFiles, RepositoryFiles);

	if (RepositoryFiles.Num() > 0)
	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__), InFiles.Num());

		const auto Handler = [&InRepositoryRoot, &InBranch, &OutLocks](FLoreEventView Event, uint64 UserContext)
			{
				if (FLoreLockFileStatusEventDataView StatusEvent = Event.AsLockFileStatus())
				{
					FString AbsolutePath = ToPath(InRepositoryRoot, StatusEvent.GetPath());
					FString Owner = StatusEvent.GetOwner().ToString();

					OutLocks.Add(FLoreSourceControlLock{ MoveTemp(AbsolutePath), InBranch, MoveTemp(Owner) });
				}
			};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreLockFileStatusArgs Args{};
		Args
			.SetPaths(RepositoryFiles)
			.SetBranch(InBranch);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreLockFileStatus(Globals, Args, Callback);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}
	}

	return true;
}

// Queries which of the given files are not at the head revision.
bool RunHeadStatus(
	const FString& InRepositoryRoot,
	const TArray<FString>& InFiles,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	using namespace Helpers;

	TArray<FString> RepositoryFiles;
	Helpers::ToRepositoryFilenames(InRepositoryRoot, InFiles, RepositoryFiles);

	if (RepositoryFiles.Num() > 0)
	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__), InFiles.Num());

		const FString& SourceRevisionId = LoreSourceControlCached::GetLocalRevisionId(InRepositoryRoot);
		const FString& TargetRevisionId = LoreSourceControlCached::GetLatestRevisionId(InRepositoryRoot);
		const bool bSourceRevisionEmpty = LoreSourceControlHelpers::IsEmptyOrZeros(SourceRevisionId);
		const bool bTargetRevisionEmpty = LoreSourceControlHelpers::IsEmptyOrZeros(TargetRevisionId);
		if (SourceRevisionId != TargetRevisionId && !bSourceRevisionEmpty && !bTargetRevisionEmpty)
		{
			FIncidentalCaches Caches;

			const auto Handler = [&InRepositoryRoot, &OutFiles, &Caches](FLoreEventView Event, uint64 UserContext)
			{
				Caches.Capture(Event);

				if (FLoreRevisionDiffFileEventDataView DiffEvent = Event.AsRevisionDiffFile())
				{
					const bool bIsFile = DiffEvent.IsOldFile() || DiffEvent.IsNewFile();
					if (bIsFile)
					{
						OutFiles.Emplace(ToPath(InRepositoryRoot, DiffEvent.GetPath()));
					}
				}
			};

			FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

			FLoreRevisionDiffArgs Args{};
			Args
				.SetRevisionSource(SourceRevisionId)
				.SetRevisionTarget(TargetRevisionId)
				.SetPaths(RepositoryFiles);

			FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

			FLoreResult Result = LoreCore::LoreRevisionDiff(Globals, Args, Callback);

			Caches.Apply(InRepositoryRoot);

			OutMessages.Append(MoveTemp(Result.Messages));
			OutWarnings.Append(MoveTemp(Result.Warnings));
			OutErrors.Append(MoveTemp(Result.Errors));

			if (!Result.IsSuccess())
			{
				return false;
			}
		}
	}

	return true;
}

// Queries the branch and the staged changes of the whole workspace in parallel, to refill the change caches.
bool RunChangeStatus(
	const FString& InRepositoryRoot,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	TArray<FString> BranchMessages, BranchWarnings, BranchErrors;
	TArray<FString> StagedMessages, StagedWarnings, StagedErrors;

	TArray<UE::Tasks::TTask<bool>> Tasks;

	UE::Tasks::TTask<bool> BranchTask = UE::Tasks::Launch(
		UE_SOURCE_LOCATION,
		[&InRepositoryRoot, &BranchMessages, &BranchWarnings, &BranchErrors]()
		{
			return LoreSourceControlAPI::RunBranchStatusLite(InRepositoryRoot, BranchMessages, BranchWarnings, BranchErrors);
		},
		LowLevelTasks::ETaskPriority::Normal
	);
	Tasks.Add(BranchTask);

	UE::Tasks::TTask<bool> StagedTask = UE::Tasks::Launch(
		UE_SOURCE_LOCATION,
		[&InRepositoryRoot, &StagedMessages, &StagedWarnings, &StagedErrors]()
		{
			return LoreSourceControlAPI::RunRepositoryStatusStaged(InRepositoryRoot, StagedMessages, StagedWarnings, StagedErrors);
		},
		LowLevelTasks::ETaskPriority::Normal
	);
	Tasks.Add(StagedTask);

	UE::Tasks::Wait(Tasks);

	const bool bHasBranchStatus = BranchTask.GetResult();

	OutMessages.Append(MoveTemp(BranchMessages));
	OutWarnings.Append(MoveTemp(BranchWarnings));
	OutErrors.Append(MoveTemp(BranchErrors));

	const bool bHasStagedStatus = StagedTask.GetResult();

	OutMessages.Append(MoveTemp(StagedMessages));
	OutWarnings.Append(MoveTemp(StagedWarnings));
	OutErrors.Append(MoveTemp(StagedErrors));

	return bHasBranchStatus && bHasStagedStatus;
}

} // namespace LoreSourceControlHelpers

namespace LoreSourceControlAPI
{

bool RunAuthLoginInteractive(
	const FString& InRepositoryRoot,
	const FString& InRepositoryUrl,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		FString UserId;
		FString UserName;
		const auto Handler = [&UserId, &UserName](FLoreEventView Event, uint64 UserContext)
		{
			if (FLoreAuthUserInfoEventDataView AuthEvent = Event.AsAuthUserInfo())
			{
				UserId = AuthEvent.GetId().ToString();
				UserName = AuthEvent.GetName().ToString();
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreAuthLoginInteractiveArgs Args{};
		Args
			.SetRemoteUrl(InRepositoryUrl)
			.SetReuseSession(true);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreAuthLoginInteractive(Globals, Args, Callback);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));

		if (!Result.IsSuccess())
		{
			if (Result.StatusCode == 9)
			{
				// Operation not supported: No authentication configured on server
				// Use fallback user information. Note that it's the user id that gets actually stored on the commit, hence both are set to the user name.
				UserId = FormatFallbackUserInfo(InRepositoryRoot);
				UserName = UserId;
			}
			else
			{
				OutErrors.Append(MoveTemp(Result.Errors));
				return false;
			}
		}

		UpdateGuidCache({ UserId }, { UserName });

		LoreSourceControlCached::Lock.Lock();
		{
			LoreSourceControlCached::UserId = UserId;
			LoreSourceControlCached::UserName = UserName;
			LoreSourceControlCached::RemoteAvailable.Emplace(InRepositoryRoot, true);
			LoreSourceControlCached::RemoteAuthorized.Emplace(InRepositoryRoot, true);	// Assumption.
		}
		LoreSourceControlCached::Lock.Unlock();
	}

	return true;
}

bool RunAuthLoginToken(
	const FString& InRepositoryRoot,
	const FString& InRepositoryUrl,
	const FString& InToken,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		FString UserId;
		FString UserName;
		const auto Handler = [&UserId, &UserName](FLoreEventView Event, uint64 UserContext)
		{
			if (FLoreAuthUserInfoEventDataView AuthEvent = Event.AsAuthUserInfo())
			{
				UserId = AuthEvent.GetId().ToString();
				UserName = AuthEvent.GetName().ToString();
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreAuthLoginWithTokenArgs Args{};
		Args
			.SetToken(InToken)
			.SetTokenType(TEXT("eg1"))
			.SetRemoteUrl(InRepositoryUrl);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreAuthLoginWithToken(Globals, Args, Callback);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}

		if (!ensureMsgf(UserId != FString(), TEXT("UserId should be set.")) ||
			!ensureMsgf(UserName != FString(), TEXT("UserName should be set.")))
		{
			return false;
		}

		UpdateGuidCache({ UserId }, { UserName });

		LoreSourceControlCached::Lock.Lock();
		{
			LoreSourceControlCached::UserId = UserId;
			LoreSourceControlCached::UserName = UserName;
			LoreSourceControlCached::RemoteAvailable.Emplace(InRepositoryRoot, true);
			LoreSourceControlCached::RemoteAuthorized.Emplace(InRepositoryRoot, true);	// Assumption.
		}
		LoreSourceControlCached::Lock.Unlock();
	}

	return true;
}

bool RunAuthUserInfo(
	const FString& InRepositoryRoot,
	const TArray<FString>& InUserIds,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TMap<FString, FString>& OutUserInfos)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__), InUserIds.Num());

		TMap<FString, FString> UserInfos;
		const auto Handler = [&UserInfos](FLoreEventView Event, uint64 UserContext)
		{
			if (FLoreAuthUserInfoEventDataView AuthEvent = Event.AsAuthUserInfo())
			{
				FString Id = AuthEvent.GetId().ToString();
				FString Name = AuthEvent.GetName().ToString();

				UserInfos.Add(MoveTemp(Id), MoveTemp(Name));
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreAuthUserInfoArgs Args{};
		Args
			.SetUserIds(InUserIds);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreAuthUserInfo(Globals, Args, Callback);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));

		if (!Result.IsSuccess())
		{
			if (Result.StatusCode == 9)
			{
				// Operation not supported: No authentication configured on server
				// Fall back to given ids as usernames.
				for (const FString& UserId : InUserIds)
				{
					UserInfos.Emplace(UserId, UserId);
				}
			}
			else
			{
				OutErrors.Append(MoveTemp(Result.Errors));
				return false;
			}
		}

		UpdateGuidCache(UserInfos);

		Swap(OutUserInfos, UserInfos);
	}

	return true;
}

bool RunBranchCreate(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	const FString& InCategory,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		FIncidentalCaches Caches;

		const auto Handler = [&Caches](FLoreEventView Event, uint64 UserContext)
		{
			Caches.Capture(Event);
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreBranchCreateArgs Args{};
		Args
			.SetBranch(InBranch)
			.SetCategory(InCategory);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreBranchCreate(Globals, Args, Callback);

		Caches.Apply(InRepositoryRoot);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}
	}

	FLoreSourceControlBranchPtr Description;
	RunBranchInfo(InRepositoryRoot, InBranch, OutMessages, OutWarnings, OutErrors, Description);
	RunBranchStatusLite(InRepositoryRoot, OutMessages, OutWarnings, OutErrors);
	RunRepositoryMinimalState(InRepositoryRoot, TArray<FString>(), OutMessages, OutWarnings, OutErrors);
	return true;
}

bool RunBranchArchive(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		FIncidentalCaches Caches;

		const auto Handler = [&Caches](FLoreEventView Event, uint64 UserContext)
		{
			Caches.Capture(Event);
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreBranchArchiveArgs Args{};
		Args
			.SetBranch(InBranch)
			.SetIncludeLinks(true)
			.SetIncludeLayers(true);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreBranchArchive(Globals, Args, Callback);

		Caches.Apply(InRepositoryRoot);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}
	}

	FLoreSourceControlBranchPtr Description;
	RunBranchInfo(InRepositoryRoot, InBranch, OutMessages, OutWarnings, OutErrors, Description);
	return true;
}

static bool RunBranchInfoImpl(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	bool bLocalView,
	bool bRemoteView,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	FLoreSourceControlBranchPtr& OutDescription)
{
	using namespace Helpers;

	FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

	FIncidentalCaches Caches;

	const auto Handler = [&OutDescription, &Caches](FLoreEventView Event, uint64 UserContext)
	{
		Caches.Capture(Event);

		if (FLoreBranchInfoEventDataView InfoEvent = Event.AsBranchInfo())
		{
			const FString HeadLocal = InfoEvent.GetLatest().ToString();
			const FString HeadRemote = InfoEvent.GetLatestRemote().ToString();
			const FString Parent = InfoEvent.GetParent().ToString();
			const FString BranchPoint = InfoEvent.GetBranchPoint().ToString();

			OutDescription = MakeShared<FLoreSourceControlBranch>();
			OutDescription->Id = InfoEvent.GetId().ToString();
			OutDescription->Name = InfoEvent.GetName().ToString();
			OutDescription->Category = InfoEvent.GetCategory().ToString();
			OutDescription->HeadLocal = LoreSourceControlHelpers::IsEmptyOrZeros(HeadLocal) ? FString() : HeadLocal;
			OutDescription->HeadRemote = LoreSourceControlHelpers::IsEmptyOrZeros(HeadRemote) ? FString() : HeadRemote;
			OutDescription->Parent = LoreSourceControlHelpers::IsEmptyOrZeros(Parent) ? FString() : Parent;
			OutDescription->BranchPoint = LoreSourceControlHelpers::IsEmptyOrZeros(BranchPoint) ? FString() : BranchPoint;
			OutDescription->CreatedById = InfoEvent.GetCreator().ToString();
			OutDescription->CreatedAt = ToDateTime(InfoEvent.GetCreated());
			OutDescription->Stack = ToBranchStack(InfoEvent.GetStack());

			// Mirror the raw event flag into both fields. The caller knows which view it asked
			// for and reads only the relevant flag; the default view (no --local/--remote) sets
			// both to the same "deleted everywhere" value.
			const bool bDeleted = InfoEvent.IsArchived();
			OutDescription->bDeletedLocal = bDeleted;
			OutDescription->bDeletedRemote = bDeleted;
		}
	};

	FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());
	Globals
		.SetLocal(bLocalView)
		.SetRemote(bRemoteView);

	FLoreBranchInfoArgs Args{};
	Args.SetBranch(InBranch);

	FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

	FLoreResult Result = LoreCore::LoreBranchInfo(Globals, Args, Callback);

	Caches.Apply(InRepositoryRoot);

	OutMessages.Append(MoveTemp(Result.Messages));
	OutWarnings.Append(MoveTemp(Result.Warnings));
	OutErrors.Append(MoveTemp(Result.Errors));

	if (!Result.IsSuccess())
	{
		return false;
	}

	check(OutDescription.IsValid());
	return true;
}

static bool RunBranchInfoRemote(const FString& InRepositoryRoot, const FString& InBranch)
{
	TArray<FString> DummyMessages;
	TArray<FString> DummyWarnings;
	TArray<FString> DummyErrors;

	FLoreSourceControlBranchPtr Description;
	if (!RunBranchInfoImpl(InRepositoryRoot, InBranch, /*bLocalView=*/false, /*bRemoteView=*/true, DummyMessages, DummyWarnings, DummyErrors, Description))
	{
		return false;
	}

	Helpers::UpdateBranchCacheRemote(InRepositoryRoot, Description.ToSharedRef());
	return true;
}

bool RunBranchInfo(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	FLoreSourceControlBranchPtr& OutDescription)
{
	using namespace Helpers;

	// Per-view output buffers so the parallel tasks don't race on shared TArrays.
	FLoreSourceControlBranchPtr DefaultDescription;
	FLoreSourceControlBranchPtr LocalDescription;
	FLoreSourceControlBranchPtr RemoteDescription;
	TArray<FString> DefaultMessages, DefaultWarnings, DefaultErrors;
	TArray<FString> LocalMessages,   LocalWarnings,   LocalErrors;
	TArray<FString> RemoteMessages,  RemoteWarnings,  RemoteErrors;

	UE::Tasks::TTask<bool> DefaultTask = UE::Tasks::Launch(
		UE_SOURCE_LOCATION,
		[&]()
		{
			return RunBranchInfoImpl(InRepositoryRoot, InBranch, /*bLocalView=*/false, /*bRemoteView=*/false, DefaultMessages, DefaultWarnings, DefaultErrors, DefaultDescription);
		},
		LowLevelTasks::ETaskPriority::Normal
	);

	UE::Tasks::TTask<bool> LocalTask = UE::Tasks::Launch(
		UE_SOURCE_LOCATION,
		[&]()
		{
			return RunBranchInfoImpl(InRepositoryRoot, InBranch, /*bLocalView=*/true, /*bRemoteView=*/false, LocalMessages, LocalWarnings, LocalErrors, LocalDescription);
		},
		LowLevelTasks::ETaskPriority::Normal
	);

	UE::Tasks::TTask<bool> RemoteTask = UE::Tasks::Launch(
		UE_SOURCE_LOCATION,
		[&]()
		{
			return RunBranchInfoImpl(InRepositoryRoot, InBranch, /*bLocalView=*/false, /*bRemoteView=*/true, RemoteMessages, RemoteWarnings, RemoteErrors, RemoteDescription);
		},
		LowLevelTasks::ETaskPriority::Normal
	);

	UE::Tasks::Wait(TArray<UE::Tasks::TTask<bool>>{ DefaultTask, LocalTask, RemoteTask });

	const bool bDefaultOk = DefaultTask.GetResult();
	const bool bLocalOk   = LocalTask.GetResult();
	const bool bRemoteOk  = RemoteTask.GetResult();

	// Combine messages/warnings in deterministic order from all three views.
	OutMessages.Append(MoveTemp(DefaultMessages));
	OutMessages.Append(MoveTemp(LocalMessages));
	OutMessages.Append(MoveTemp(RemoteMessages));
	OutWarnings.Append(MoveTemp(DefaultWarnings));
	OutWarnings.Append(MoveTemp(LocalWarnings));
	OutWarnings.Append(MoveTemp(RemoteWarnings));

	// Per-view errors are buffered separately. Each view can legitimately return "Not Found"
	// (local: branch never synced; remote: branch deleted server-side) without that being a real
	// error as long as another view succeeded. Surface them as hard errors only when all fail.
	if (!bDefaultOk && !bLocalOk && !bRemoteOk)
	{
		OutErrors.Append(MoveTemp(DefaultErrors));
		OutErrors.Append(MoveTemp(LocalErrors));
		OutErrors.Append(MoveTemp(RemoteErrors));
		return false;
	}

	// Prefer the default view as the base: its HeadLocal/HeadRemote and immutable metadata are
	// already correct without per-view filtering. Fall back to local then remote if needed.
	if (bDefaultOk)
	{
		OutDescription = DefaultDescription;
	}
	else if (bLocalOk)
	{
		OutDescription = LocalDescription;
	}
	else
	{
		OutDescription = RemoteDescription;
	}

	// View-specific calls are authoritative for their own deletion flag; otherwise fall back to
	// the default view's mirrored signal.
	OutDescription->bDeletedLocal  = bLocalOk  ? LocalDescription->bDeletedLocal   : (bDefaultOk && DefaultDescription->bDeletedLocal);
	OutDescription->bDeletedRemote = bRemoteOk ? RemoteDescription->bDeletedRemote : (bDefaultOk && DefaultDescription->bDeletedRemote);

	TArray<FLoreSourceControlBranchRef> Descriptions = { OutDescription.ToSharedRef() };
	Helpers::ResolveUserIds(InRepositoryRoot, Descriptions);

	UpdateGuidCache(OutDescription.ToSharedRef());
	UpdateBranchCache(InRepositoryRoot, OutDescription.ToSharedRef(), /*bSyncDeletedLocal=*/bLocalOk, /*bSyncDeletedRemote=*/bRemoteOk);

	return true;
}

bool RunBranchDiff(
	const FString& InRepositoryRoot,
	const FString& InSource,
	const FString& InTarget,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TArray<FString>& OutFiles,
	TArray<FString>& OutActions)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		FIncidentalCaches Caches;

		const auto Handler = [&InRepositoryRoot, &OutFiles, &OutActions, &Caches](FLoreEventView Event, uint64 UserContext)
		{
			Caches.Capture(Event);

			if (FLoreBranchDiffChangeEventDataView ChangeEvent = Event.AsBranchDiffChange())
			{
				const FLoreBranchDiffNodeView Change = ChangeEvent.GetChange();
				const FString AbsolutePath = ToPath(InRepositoryRoot, Change.GetPath());

				const bool bIsFile = !FPathViews::GetExtension(AbsolutePath).IsEmpty();
				if (bIsFile)
				{
					OutFiles.Emplace(AbsolutePath);
					OutActions.Emplace(ToString(Change.GetAction()));
				}
			}
			else if (FLoreBranchDiffConflictEventDataView ConflictEvent = Event.AsBranchDiffConflict())
			{
				const FLoreBranchDiffNodeView TargetChange = ConflictEvent.GetTargetChange();
				const FString AbsolutePath = ToPath(InRepositoryRoot, TargetChange.GetPath());

				const bool bIsFile = !FPathViews::GetExtension(AbsolutePath).IsEmpty();
				if (bIsFile)
				{
					OutFiles.Emplace(AbsolutePath);
					OutActions.Emplace(ToString(TargetChange.GetAction()));
				}
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreBranchDiffArgs Args{};
		Args
			.SetSource(InSource)
			.SetTarget(InTarget);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreBranchDiff(Globals, Args, Callback);

		Caches.Apply(InRepositoryRoot);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}
	}

	return true;
}

bool RunBranchHead(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	FString& OutRevisionLocal,
	FString& OutRevisionRemote)
{
	// Update the branch cache with the remote head revision.
	FLoreSourceControlBranchPtr Description;
	if (!LoreSourceControlAPI::RunBranchInfo(InRepositoryRoot, InBranch, OutMessages, OutWarnings, OutErrors, Description))
	{
		return false;
	}

	// Update the revision cache if it the revision number is not known yet.
	if (Description->HeadRemote != FString())
	{
		if (LoreSourceControlCached::GetRevisionNumber(Description->HeadRemote) == 0)
		{
			if (!LoreSourceControlAPI::RunRevisionInfo(InRepositoryRoot, Description->HeadRemote, TArray<FString>(), OutMessages, OutWarnings, OutErrors))
			{
				return false;
			}
		}
	}
	if (Description->HeadLocal != FString())
	{
		if (LoreSourceControlCached::GetRevisionNumber(Description->HeadLocal) == 0)
		{
			if (!LoreSourceControlAPI::RunRevisionInfo(InRepositoryRoot, Description->HeadLocal, TArray<FString>(), OutMessages, OutWarnings, OutErrors))
			{
				return false;
			}
		}
	}

	OutRevisionLocal = Description->HeadLocal;
	OutRevisionRemote = Description->HeadRemote;

	return OutRevisionLocal != FString() || OutRevisionRemote != FString();
}

bool RunBranchStatus(
	const FString& InRepositoryRoot,
	const TArray<FString>& InParameters,
	const TArray<FString>& InFiles,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TArray<FLoreSourceControlState>& OutStates,
	TSet<FString>& OutUnsaved)
{
	using namespace Helpers;

	const bool bSkipLockStatus = InParameters.Contains(TEXT("--skip-lock-status"));
	const bool bSkipHeadStatus = InParameters.Contains(TEXT("--skip-head-status"));
	const bool bConstrained = InParameters.Contains(TEXT("--constrained"));

	const FDateTime DateTimeNow = FDateTime::Now();

	TArray<FString> RepositoryFiles;
	Helpers::ToRepositoryFilenames(InRepositoryRoot, InFiles, RepositoryFiles);

	const FString CommonPath = ToCommonBasePath(InRepositoryRoot, MakeArrayView(RepositoryFiles));
	const FString& BranchId = LoreSourceControlCached::GetBranchId(InRepositoryRoot);
	const FString& BranchParentId = LoreSourceControlCached::GetBranchParentId(InRepositoryRoot, BranchId);
	const FString& BranchCategory = LoreSourceControlCached::GetBranchCategory(InRepositoryRoot);
	const TSet<FString> FilteredFiles = bConstrained ? TSet<FString>(RepositoryFiles) : TSet<FString>();

	const bool bDoBranchStatus = BranchId != FString() && BranchParentId != FString() && BranchCategory == ID_BranchCategory_Personal;
	const bool bDoFileStatus = true;
	const bool bDoLockStatus = InFiles.Num() > 0 && !bSkipLockStatus && bConstrained;
	const bool bDoHeadStatus = InFiles.Num() > 0 && !bSkipHeadStatus && bConstrained;

	TMap<FString, FLoreSourceControlState> SourceChanges;
	TArray<FLoreSourceControlState>        LocalChanges;
	TArray<FLoreSourceControlLock>         LockStates;
	TSet<FString>                          HeadStates;

	TArray<FString> BranchMessages, BranchWarnings, BranchErrors;
	TArray<FString> FileMessages, FileWarnings, FileErrors;
	TArray<FString> LockMessages, LockWarnings, LockErrors;
	TArray<FString> HeadMessages, HeadWarnings, HeadErrors;

	TArray<UE::Tasks::TTask<bool>> Tasks;

	// Calculate changes made on personal branch, compared to the parent branch.
	// This is done to find the icon (added / modified / deleted) that the file should have in the editor.
	UE::Tasks::TTask<bool> BranchTask;
	if (bDoBranchStatus)
	{
		const FString Function = ANSI_TO_TCHAR(__FUNCTION__);
		BranchTask = UE::Tasks::Launch(
			UE_SOURCE_LOCATION,
			[Function, &InRepositoryRoot, &InFiles, &DateTimeNow, &CommonPath, &BranchId, &BranchParentId, &FilteredFiles, &SourceChanges, &BranchMessages, &BranchWarnings, &BranchErrors]()
			{
				FScopedCall Call(*Function);

				TSet<FString> Files;

				FIncidentalCaches Caches;

				const auto Handler = [&InRepositoryRoot, &DateTimeNow, &FilteredFiles, &SourceChanges, &Files, &Caches](FLoreEventView Event, uint64 UserContext)
				{
					Caches.Capture(Event);

					if (FLoreBranchDiffChangeEventDataView ChangeEvent = Event.AsBranchDiffChange())
					{
						const FLoreBranchDiffNodeView Change = ChangeEvent.GetChange();
						const FString AbsolutePath = ToPath(InRepositoryRoot, Change.GetPath());

						const bool bIsFile = !FPathViews::GetExtension(AbsolutePath).IsEmpty();
						if (bIsFile)
						{
							Files.Emplace(AbsolutePath);

							if (FilteredFiles.Num() == 0 || FilteredFiles.Contains(AbsolutePath))
							{
								FLoreSourceControlState State = ToUnknownState(AbsolutePath, DateTimeNow);
								State.State = ToLoreState(Change.GetAction());

								SourceChanges.Emplace(AbsolutePath, MoveTemp(State));
							}
						}
					}
					else if (FLoreBranchDiffConflictEventDataView ConflictEvent = Event.AsBranchDiffConflict())
					{
						const FString AbsolutePath = ToPath(InRepositoryRoot, ConflictEvent.GetTargetChange().GetPath());

						const bool bIsFile = !FPathViews::GetExtension(AbsolutePath).IsEmpty();
						if (bIsFile)
						{
							Files.Emplace(AbsolutePath);

							if (FilteredFiles.Num() == 0 || FilteredFiles.Contains(AbsolutePath))
							{
								FLoreSourceControlState State = ToUnknownState(AbsolutePath, DateTimeNow);
								State.State = ToLoreState(ConflictEvent.GetSourceChange().GetAction());

								SourceChanges.Emplace(AbsolutePath, MoveTemp(State));
							}
						}
					}
				};

				FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

				FLoreBranchDiffArgs Args{};
				Args
					.SetSource(BranchId)
					.SetTarget(BranchParentId)
					.SetPath(CommonPath);

				FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

				FLoreResult Result = LoreCore::LoreBranchDiff(Globals, Args, Callback);

				Caches.Apply(InRepositoryRoot);

				BranchMessages.Append(MoveTemp(Result.Messages));
				BranchWarnings.Append(MoveTemp(Result.Warnings));
				BranchErrors.Append(MoveTemp(Result.Errors));

				if (!Result.IsSuccess())
				{
					return false;
				}

				UpdateBranchChangesCache(InRepositoryRoot, InFiles, Files);

				return true;
			},
			LowLevelTasks::ETaskPriority::Normal
		);
		Tasks.Add(BranchTask);
	}

	// Calculate repository status on the files.
	// This is done to find the files:
	// - that are currently in conflict.
	// - that are currently uncommitted.
	// Without constrained, the files that changed compared to the parent branch are only known after the branch diff.
	UE::Tasks::TTask<bool> FileTask;
	if (bDoFileStatus)
	{
		TArray<UE::Tasks::TTask<bool>> FilePrerequisites;
		if (bDoBranchStatus && !bConstrained)
		{
			FilePrerequisites.Add(BranchTask);
		}

		FileTask = UE::Tasks::Launch(
			UE_SOURCE_LOCATION,
			[&InRepositoryRoot, &InParameters, &InFiles, bConstrained, &SourceChanges, &FileMessages, &FileWarnings, &FileErrors, &LocalChanges]()
			{
				TArray<FString> Parameters;
				Parameters.Append(InParameters);
				Parameters.Add(TEXT("--skip-lock-status"));
				Parameters.Add(TEXT("--skip-head-status"));

				// Include the files that have changed compared to the parent branch in the local query.
				// This is necessary to avoid losing local state (such as the conflict flag).
				// With constrained, those are a subset of the requested files.
				TSet<FString> CombinedFiles;
				CombinedFiles.Append(InFiles);
				if (!bConstrained)
				{
					TArray<FString> SourceFiles;
					SourceChanges.GetKeys(SourceFiles);
					CombinedFiles.Append(SourceFiles);
				}

				return RunRepositoryStatus(InRepositoryRoot, Parameters, CombinedFiles.Array(), FileMessages, FileWarnings, FileErrors, LocalChanges);
			},
			FilePrerequisites,
			LowLevelTasks::ETaskPriority::Normal
		);
		Tasks.Add(FileTask);
	}

	UE::Tasks::TTask<bool> LockTask;
	if (bDoLockStatus)
	{
		const FString LocalBranchId = LoreSourceControlCached::GetLocalBranchId(InRepositoryRoot);
		LockTask = UE::Tasks::Launch(
			UE_SOURCE_LOCATION,
			[&InRepositoryRoot, LocalBranchId, &InFiles, &LockMessages, &LockWarnings, &LockErrors, &LockStates]()
			{
				return LoreSourceControlHelpers::RunLockStatus(InRepositoryRoot, LocalBranchId, InFiles, LockMessages, LockWarnings, LockErrors, LockStates);
			},
			LowLevelTasks::ETaskPriority::Normal
		);
		Tasks.Add(LockTask);
	}

	UE::Tasks::TTask<bool> HeadTask;
	if (bDoHeadStatus)
	{
		HeadTask = UE::Tasks::Launch(
			UE_SOURCE_LOCATION,
			[&InRepositoryRoot, &InFiles, &HeadMessages, &HeadWarnings, &HeadErrors, &HeadStates]()
			{
				return LoreSourceControlHelpers::RunHeadStatus(InRepositoryRoot, InFiles, HeadMessages, HeadWarnings, HeadErrors, HeadStates);
			},
			LowLevelTasks::ETaskPriority::Normal
		);
		Tasks.Add(HeadTask);
	}

	UE::Tasks::Wait(Tasks);

	bool bHasBranchStatus = true;
	if (bDoBranchStatus)
	{
		bHasBranchStatus = BranchTask.GetResult();

		OutMessages.Append(MoveTemp(BranchMessages));
		OutWarnings.Append(MoveTemp(BranchWarnings));
		OutErrors.Append(MoveTemp(BranchErrors));
	}

	bool bHasFileStatus = true;
	if (bDoFileStatus)
	{
		bHasFileStatus = FileTask.GetResult();

		OutMessages.Append(MoveTemp(FileMessages));
		OutWarnings.Append(MoveTemp(FileWarnings));
		OutErrors.Append(MoveTemp(FileErrors));
	}

	bool bHasLockStatus = false;
	if (bDoLockStatus)
	{
		bHasLockStatus = LockTask.GetResult();

		OutMessages.Append(MoveTemp(LockMessages));
		OutWarnings.Append(MoveTemp(LockWarnings));
		OutErrors.Append(MoveTemp(LockErrors));
	}

	bool bHasHeadStatus = false;
	if (bDoHeadStatus)
	{
		bHasHeadStatus = HeadTask.GetResult();

		OutMessages.Append(MoveTemp(HeadMessages));
		OutWarnings.Append(MoveTemp(HeadWarnings));
		OutErrors.Append(MoveTemp(HeadErrors));
	}

	if (!bHasBranchStatus || !bHasFileStatus)
	{
		return false;
	}

	Helpers::ToFilenames(LocalChanges, OutUnsaved);

	// Merge 'LocalChanges' into 'SourceChanges'.
	// LocalChanges contains information on:
	// - ConflictState
	// - ResolveState
	// - FileState
	for (FLoreSourceControlState& State : LocalChanges)
	{
		if (FLoreSourceControlState* BranchState = SourceChanges.Find(State.GetFilename()))
		{
			BranchState->ConflictState = State.ConflictState;
			BranchState->ResolveState = State.ResolveState;
			BranchState->bMerged = State.bMerged;

			ELoreState LocalLoreState = State.State;
			ELoreState BranchLoreState = BranchState->State;
			
			if (LocalLoreState == ELoreState::Unchanged)
			{
				BranchState->State = BranchLoreState;
			}

			if (LocalLoreState == ELoreState::Added)
			{
				if (BranchLoreState == ELoreState::Deleted)
				{
					// File was deleted earlier and added again on personal branch.
					// Relative to parent branch, it counts as modified or unchanged (if hash equal).
					BranchState->State = ELoreState::Modified;
				}
			}

			if (LocalLoreState == ELoreState::Modified)
			{
				if (BranchLoreState == ELoreState::Added)
				{
					// File was added earlier and modified again on personal branch.
					// Relative to parent branch, it still counts as added.
					BranchState->State = ELoreState::Added;
				}
			}
		}
		else
		{
			SourceChanges.Emplace(State.GetFilename(), State);
		}
	}

	OutStates.Empty();
	OutStates.Reserve(SourceChanges.Num());

	// Output States.
	if (bConstrained)
	{
		// Report back everything LoreLib provided which was also requested.
		for (const FString& AbsolutePath : InFiles)
		{
			if (FLoreSourceControlState* State = SourceChanges.Find(AbsolutePath))
			{
				OutStates.Emplace(*State);
			}
		}
	}
	else
	{
		// Report back everything LoreLib provided.
		SourceChanges.GenerateValueArray(OutStates);
	}

	// Report back default information for everything requested but for which LoreLib didn't provide details for.
	for (const FString& File : InFiles)
	{
		if (!SourceChanges.Contains(File))
		{
			const FFileStatData StatData = IFileManager::Get().GetStatData(*File);

			const bool bFileExists = StatData.bIsValid && !StatData.bIsDirectory;
			const bool bDirectoryExists = StatData.bIsValid && StatData.bIsDirectory;

			if (bFileExists)
			{
				if (FPathViews::IsParentPathOf(InRepositoryRoot, File))
				{
					// Report 'unchanged' for files that exist in repository folder.
					OutStates.Emplace(ToUnchangedState(File, DateTimeNow));
				}
				else
				{
					// Report 'unknown' for files outside repository folder.
					OutStates.Emplace(ToUnknownState(File, DateTimeNow));
				}
			}
			else if (bDirectoryExists)
			{
				// Nothing to report back for directories.
			}
			else
			{
				// Report 'unknown' for files that don't exist.
				// They're not deleted or LoreLib would have told us that.
				OutStates.Emplace(ToUnknownState(File, DateTimeNow));
			}
		}
	}

	if (!bConstrained)
	{
		// Without constrained, the reported files are only known after the file status.
		TArray<FString> Files;
		Helpers::ToFilenames(OutStates, Files);

		if (!bSkipLockStatus)
		{
			const FString LocalBranchId = LoreSourceControlCached::GetLocalBranchId(InRepositoryRoot);
			bHasLockStatus = LoreSourceControlHelpers::RunLockStatus(InRepositoryRoot, LocalBranchId, Files, OutMessages, OutWarnings, OutErrors, LockStates);
		}

		if (!bSkipHeadStatus)
		{
			bHasHeadStatus = LoreSourceControlHelpers::RunHeadStatus(InRepositoryRoot, Files, OutMessages, OutWarnings, OutErrors, HeadStates);
		}
	}

	if (bHasLockStatus)
	{
		LoreSourceControlHelpers::CacheLockState(InRepositoryRoot, LockStates, OutStates);
	}
	if (bHasHeadStatus)
	{
		for (FLoreSourceControlState& State : OutStates)
		{
			State.bAtHead = !HeadStates.Contains(State.GetFilename());
		}
	}

	for (FLoreSourceControlState& State : OutStates)
	{
		// Differentiate between states with and without lock / head status.
		State.bHasLockStatus = bHasLockStatus;
		State.bHasHeadStatus = bHasHeadStatus;
	}

	return true;
}

bool RunBranchStatus(
	const FString& InRepositoryRoot,
	const TArray<FString>& InParameters,
	const TArray<FString>& InFiles,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TArray<FLoreSourceControlState>& OutStates)
{
	TSet<FString> DummyUnsaved;
	return RunBranchStatus(InRepositoryRoot, InParameters, InFiles, OutMessages, OutWarnings, OutErrors, OutStates, DummyUnsaved);
}


bool RunBranchFileStatus(
	const FString& InRepositoryRoot,
	const TArray<FString>& InParameters,
	const TArray<FString>& InFiles,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TArray<FLoreSourceControlState>& OutStates)
{
	TArray<FString> Parameters = InParameters;
	Parameters.Add(TEXT("--constrained"));

	return RunBranchStatus(InRepositoryRoot, Parameters, InFiles, OutMessages, OutWarnings, OutErrors, OutStates);
}

bool RunBranchStatusLite(
	const FString& InRepositoryRoot,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	TSet<FString> DummyFiles;
	return RunBranchStatusLite(InRepositoryRoot, OutMessages, OutWarnings, OutErrors, DummyFiles);
}

bool RunBranchStatusLite(
	const FString& InRepositoryRoot,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	using namespace Helpers;

	const FString& BranchId = LoreSourceControlCached::GetBranchId(InRepositoryRoot);
	const FString& BranchParentId = LoreSourceControlCached::GetBranchParentId(InRepositoryRoot, BranchId);
	const FString& BranchCategory = LoreSourceControlCached::GetBranchCategory(InRepositoryRoot);

	if (BranchId != FString() && BranchParentId != FString() && BranchCategory == ID_BranchCategory_Personal)
	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		FIncidentalCaches Caches;

		const auto Handler = [&InRepositoryRoot, &OutFiles, &Caches](FLoreEventView Event, uint64 UserContext)
		{
			Caches.Capture(Event);

			if (FLoreBranchDiffChangeEventDataView ChangeEvent = Event.AsBranchDiffChange())
			{
				const FString AbsolutePath = ToPath(InRepositoryRoot, ChangeEvent.GetChange().GetPath());

				const bool bIsFile = !FPathViews::GetExtension(AbsolutePath).IsEmpty();
				if (bIsFile)
				{
					OutFiles.Emplace(AbsolutePath);
				}
			}
			else if (FLoreBranchDiffConflictEventDataView ConflictEvent = Event.AsBranchDiffConflict())
			{
				const FString AbsolutePath = ToPath(InRepositoryRoot, ConflictEvent.GetTargetChange().GetPath());

				const bool bIsFile = !FPathViews::GetExtension(AbsolutePath).IsEmpty();
				if (bIsFile)
				{
					OutFiles.Emplace(AbsolutePath);
				}
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreBranchDiffArgs Args{};
		Args
			.SetSource(BranchId)
			.SetTarget(BranchParentId);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreBranchDiff(Globals, Args, Callback);

		Caches.Apply(InRepositoryRoot);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}

		UpdateBranchChangesCache(InRepositoryRoot, TArray<FString>(), OutFiles);
	}
	else
	{
		UpdateBranchChangesCache(InRepositoryRoot, TArray<FString>(), TSet<FString>());
	}

	return true;
}

bool RunBranchMergeUnresolve(
	const FString& InRepositoryRoot,
	const TArray<FString>& InParameters,
	const TArray<FString>& InFiles,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__), InFiles.Num());

		FString StagedRevisionId;

		FIncidentalCaches Caches;

		const auto Handler = [&InRepositoryRoot, &OutFiles, &StagedRevisionId, &Caches](FLoreEventView Event, uint64 UserContext)
		{
			Caches.Capture(Event);

			if (FLoreBranchMergeUnresolveFileEventDataView FileEvent = Event.AsBranchMergeUnresolveFile())
			{
				const FString AbsolutePath = ToPath(InRepositoryRoot, FileEvent.GetPath());

				const bool bIsFile = !FPathViews::GetExtension(AbsolutePath).IsEmpty();
				if (bIsFile)
				{
					OutFiles.Emplace(AbsolutePath);
				}
			}
			else if (FLoreBranchMergeUnresolveRevisionEventDataView RevisionEvent = Event.AsBranchMergeUnresolveRevision())
			{
				StagedRevisionId = RevisionEvent.GetRevision().ToString();
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreBranchMergeUnresolveArgs Args{};
		Args.SetPaths(InFiles);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreBranchMergeUnresolve(Globals, Args, Callback);

		Caches.Apply(InRepositoryRoot);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}

		LoreSourceControlCached::Lock.Lock();
		{
			LoreSourceControlCached::StagedRevisionId.Emplace(InRepositoryRoot, StagedRevisionId);
		}
		LoreSourceControlCached::Lock.Unlock();
	}

	return true;
}

bool RunBranchMergeAbort(
	const FString& InRepositoryRoot,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	using namespace Helpers;

	// The abort doesn't report the files it puts back, so collect the staged files first.
	if (!RunRepositoryStatusStaged(InRepositoryRoot, OutMessages, OutWarnings, OutErrors, OutFiles))
	{
		return false;
	}

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		FBranchProgress Progress;

		FIncidentalCaches Caches;

		const auto Handler = [&Progress, &Caches](FLoreEventView Event, uint64 UserContext)
		{
			Caches.Capture(Event);
			Progress.Handle(Event);
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreBranchMergeAbortArgs Args{};

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreBranchMergeAbort(Globals, Args, Callback);

		Caches.Apply(InRepositoryRoot);

		Progress.Reset();

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}
	}

	return true;
}

bool RunBranchMergeInto(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	const FString& InMessage,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles,
	FString& OutCreatedRevisionId)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		uint64 CreatedRevisionNumber = 0;

		FBranchProgress Progress;

		FIncidentalCaches Caches;

		const auto Handler = [&InRepositoryRoot, &OutFiles, &OutCreatedRevisionId, &CreatedRevisionNumber, &Progress, &Caches](FLoreEventView Event, uint64 UserContext)
		{
			Caches.Capture(Event);
			Progress.Handle(Event);

			if (FLoreBranchMergeIntoFileEventDataView FileEvent = Event.AsBranchMergeIntoFile())
			{
				if (FileEvent.IsFile())
				{
					const FString AbsolutePath = ToPath(InRepositoryRoot, FileEvent.GetPath());

					OutFiles.Emplace(AbsolutePath);
				}
			}
			else if (FLoreBranchMergeIntoRevisionEventDataView RevisionEvent = Event.AsBranchMergeIntoRevision())
			{
				OutCreatedRevisionId = RevisionEvent.GetRevision().ToString();
				CreatedRevisionNumber = RevisionEvent.GetRevisionNumber();
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreBranchMergeIntoArgs Args{};
		Args
			.SetBranch(InBranch)
			.SetMessage(InMessage)
			.SetInheritMetadata(TArray<FString>{ ID_Metadata_CompatibilityVersion });

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreBranchMergeInto(Globals, Args, Callback);

		Caches.Apply(InRepositoryRoot);

		Progress.Reset();

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}

		UpdateGuidCache({ OutCreatedRevisionId }, { CreatedRevisionNumber });

		UpdateBranchCache(InRepositoryRoot, InBranch, FString(), OutCreatedRevisionId);
	}

	return true;
}

bool RunBranchMergeResolve(
	const FString& InRepositoryRoot,
	const TArray<FString>& InParameters,
	const TArray<FString>& InFiles,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__), InFiles.Num());

		FString StagedRevisionId;

		FIncidentalCaches Caches;

		const auto Handler = [&InRepositoryRoot, &OutFiles, &StagedRevisionId, &Caches](FLoreEventView Event, uint64 UserContext)
		{
			Caches.Capture(Event);

			if (FLoreBranchMergeResolveFileEventDataView FileEvent = Event.AsBranchMergeResolveFile())
			{
				const FString AbsolutePath = ToPath(InRepositoryRoot, FileEvent.GetPath());

				const bool bIsFile = !FPathViews::GetExtension(AbsolutePath).IsEmpty();
				if (bIsFile)
				{
					OutFiles.Emplace(AbsolutePath);
				}
			}
			else if (FLoreBranchMergeResolveRevisionEventDataView RevisionEvent = Event.AsBranchMergeResolveRevision())
			{
				StagedRevisionId = RevisionEvent.GetRevision().ToString();
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreBranchMergeResolveArgs Args{};
		Args.SetPaths(InFiles);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreBranchMergeResolve(Globals, Args, Callback);

		Caches.Apply(InRepositoryRoot);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}

		LoreSourceControlCached::Lock.Lock();
		{
			LoreSourceControlCached::StagedRevisionId.Emplace(InRepositoryRoot, StagedRevisionId);
		}
		LoreSourceControlCached::Lock.Unlock();
	}

	return true;
}

bool RunBranchMergeResolveMine(
	const FString& InRepositoryRoot,
	const TArray<FString>& InParameters,
	const TArray<FString>& InFiles,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__), InFiles.Num());

		FIncidentalCaches Caches;

		const auto Handler = [&InRepositoryRoot, &OutFiles, &Caches](FLoreEventView Event, uint64 UserContext)
		{
			Caches.Capture(Event);

			if (FLoreFileStageFileEventDataView FileEvent = Event.AsFileStageFile())
			{
				const FString AbsolutePath = ToPath(InRepositoryRoot, FileEvent.GetPath());
				OutFiles.Emplace(AbsolutePath);
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreBranchMergeResolveMineArgs Args{};
		Args.SetPaths(InFiles);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreBranchMergeResolveMine(Globals, Args, Callback);

		Caches.Apply(InRepositoryRoot);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}
	}

	return true;
}

bool RunBranchMergeResolveTheirs(
	const FString& InRepositoryRoot,
	const TArray<FString>& InParameters,
	const TArray<FString>& InFiles,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__), InFiles.Num());

		FIncidentalCaches Caches;

		const auto Handler = [&InRepositoryRoot, &OutFiles, &Caches](FLoreEventView Event, uint64 UserContext)
		{
			Caches.Capture(Event);

			if (FLoreFileStageFileEventDataView FileEvent = Event.AsFileStageFile())
			{
				const FString AbsolutePath = ToPath(InRepositoryRoot, FileEvent.GetPath());
				OutFiles.Emplace(AbsolutePath);
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreBranchMergeResolveTheirsArgs Args{};
		Args.SetPaths(InFiles);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreBranchMergeResolveTheirs(Globals, Args, Callback);

		Caches.Apply(InRepositoryRoot);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}
	}

	return true;
}

bool RunBranchMergeStartImpl(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	const FString& InRevision,
	const TArray<FString>& InParameters,
	bool bInPreview,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TArray<FString>& OutFiles,
	TArray<uint64>& OutSizes,
	FString& OutMergedRevisionId,
	FString& OutStagedRevisionId,
	TArray<FString>& OutConflictedFiles,
	TArray<FString>& OutConflictedLinks,
	TArray<FString>& OutInaccessibleLinks)
{
	using namespace Helpers;

	FString MergedRevisionId;
	uint64 MergedRevisionNumber = 0;

	FString StagedRevisionId;

	TArray<FString> ConflictedFiles;
	TArray<FString> ConflictedLinks;
	TArray<FString> InaccessibleLinks;

	FBranchProgress Progress;

	FIncidentalCaches Caches;

	const auto Handler = [&InRepositoryRoot, &OutFiles, &OutSizes, &MergedRevisionId, &MergedRevisionNumber, &StagedRevisionId, &ConflictedFiles, &ConflictedLinks, &InaccessibleLinks, &Progress, &Caches](FLoreEventView Event, uint64 UserContext)
	{
		Caches.Capture(Event);
		Progress.Handle(Event);

		if (FLoreRevisionSyncFileEventDataView FileEvent = Event.AsRevisionSyncFile())
		{
			const FString AbsolutePath = ToPath(InRepositoryRoot, FileEvent.GetPath());

			const bool bIsFileByType = FileEvent.IsFile();
			const bool bIsFileByExtension = !FPathViews::GetExtension(AbsolutePath).IsEmpty();
			if (bIsFileByType || bIsFileByExtension)
			{
				OutFiles.Emplace(AbsolutePath);
				OutSizes.Emplace(FileEvent.GetSize());
			}
		}
		else if (FLoreBranchMergeStartBeginEventDataView BeginEvent = Event.AsBranchMergeStartBegin())
		{
			MergedRevisionId = BeginEvent.GetRevision().ToString();
			MergedRevisionNumber = BeginEvent.GetRevisionNumber();
		}
		else if (FLoreBranchMergeStartEndEventDataView EndEvent = Event.AsBranchMergeStartEnd())
		{
			StagedRevisionId = EndEvent.GetSignature().ToString();
		}
		else if (FLoreBranchMergeConflictFileEventDataView ConflictEvent = Event.AsBranchMergeConflictFile())
		{
			ConflictedFiles.AddUnique(ToPath(InRepositoryRoot, ConflictEvent.GetPath()));
		}
		else if (FLoreBranchMergeLinkPinConflictEventDataView LinkConflictEvent = Event.AsBranchMergeLinkPinConflict())
		{
			ConflictedLinks.AddUnique(ToPath(InRepositoryRoot, LinkConflictEvent.GetLinkPath()));
		}
		else if (FLoreBranchMergeLinkSkippedEventDataView SkippedEvent = Event.AsBranchMergeLinkSkipped())
		{
			// Lore's reason for a link it can't reach, offline or not cloned; its other reasons leave nothing unmerged
			constexpr uint8 InaccessibleReason = 1;
			if (SkippedEvent.GetReason() == InaccessibleReason)
			{
				InaccessibleLinks.AddUnique(ToPath(InRepositoryRoot, SkippedEvent.GetLinkPath()));
			}
		}
	};

	const bool bForce = InParameters.Contains(TEXT("--force"));

	FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, FScopedCall::CorrelationId());
	Globals
		.SetForce(bForce)
		.SetDryRun(bInPreview);

	FLoreBranchMergeStartArgs Args{};
	Args
		.SetBranch(InBranch)
		.SetNoCommit(true);

	FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

	FLoreResult Result = LoreCore::LoreBranchMergeStart(Globals, Args, Callback);

	Caches.Apply(InRepositoryRoot);

	Progress.Reset();

	OutMessages.Append(MoveTemp(Result.Messages));
	OutWarnings.Append(MoveTemp(Result.Warnings));
	OutErrors.Append(MoveTemp(Result.Errors));

	if (!Result.IsSuccess())
	{
		return false;
	}

	UpdateGuidCache({ MergedRevisionId }, { MergedRevisionNumber });

	OutMergedRevisionId = MergedRevisionId;
	OutStagedRevisionId = StagedRevisionId;
	OutConflictedFiles = MoveTemp(ConflictedFiles);
	OutConflictedLinks = MoveTemp(ConflictedLinks);
	OutInaccessibleLinks = MoveTemp(InaccessibleLinks);
	return true;
}

bool RunBranchMergeStartPreview(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	const FString& InRevision,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TArray<FString>& OutFiles,
	TArray<uint64>& OutSizes)
{
	FString DummyMergedRevisionId;
	return RunBranchMergeStartPreview(InRepositoryRoot, InBranch, InRevision, InParameters, OutMessages, OutWarnings, OutErrors, OutFiles, OutSizes, DummyMergedRevisionId);
}

bool RunBranchMergeStartPreview(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	const FString& InRevision,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TArray<FString>& OutFiles,
	TArray<uint64>& OutSizes,
	FString& OutMergedRevisionId)
{
	using namespace Helpers;

	FString DummyStagedRevisionId;
	TArray<FString> DummyConflictedFiles;
	TArray<FString> DummyConflictedLinks;
	TArray<FString> DummyInaccessibleLinks;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		const bool bPreview = true;
		if (!RunBranchMergeStartImpl(InRepositoryRoot, InBranch, InRevision, InParameters, bPreview, OutMessages, OutWarnings, OutErrors, OutFiles, OutSizes, OutMergedRevisionId, DummyStagedRevisionId, DummyConflictedFiles, DummyConflictedLinks, DummyInaccessibleLinks))
		{
			return false;
		}
	}

	return true;
}

bool RunBranchMergeStart(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	const FString& InRevision,
	const FString& InMessage,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	FString DummyMergedRevisionId;
	FString DummyStagedRevisionId;
	FString DummyCreatedRevisionId;
	return RunBranchMergeStart(InRepositoryRoot, InBranch, InRevision, InMessage, InParameters, OutMessages, OutWarnings, OutErrors, OutFiles, DummyMergedRevisionId, DummyStagedRevisionId, DummyCreatedRevisionId);
}

bool RunBranchMergeStart(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	const FString& InRevision,
	const FString& InMessage,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles,
	FString& OutMergedRevisionId,
	FString& OutStagedRevisionId,
	FString& OutCreatedRevisionId)
{
	using namespace Helpers;

	ensureMsgf(OutMergedRevisionId.IsEmpty(), TEXT("OutMergedRevisionId should be empty."));
	ensureMsgf(OutStagedRevisionId.IsEmpty(), TEXT("OutStagedRevisionId should be empty."));
	ensureMsgf(OutCreatedRevisionId.IsEmpty(), TEXT("OutCreatedRevisionId should be empty."));

	TArray<FString> Files;
	TArray<uint64> Sizes;

	TArray<FString> ConflictedFiles;
	TArray<FString> ConflictedLinks;
	TArray<FString> InaccessibleLinks;

	// Do the merge.
	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		const bool bPreview = false;
		if (!RunBranchMergeStartImpl(InRepositoryRoot, InBranch, InRevision, InParameters, bPreview, OutMessages, OutWarnings, OutErrors, Files, Sizes, OutMergedRevisionId, OutStagedRevisionId, ConflictedFiles, ConflictedLinks, InaccessibleLinks))
		{
			return false;
		}
	}

	// If links merged too, their merge events don't name their repository, so take the repository's own staged and merged revisions from its status.
	if (RunRepositoryStatusStaged(InRepositoryRoot, OutMessages, OutWarnings, OutErrors))
	{
		LoreSourceControlCached::Lock.Lock();
		{
			OutStagedRevisionId = LoreSourceControlCached::StagedRevisionId.FindRef(InRepositoryRoot);
			OutMergedRevisionId = LoreSourceControlCached::MergedRevisionId.FindRef(InRepositoryRoot);
		}
		LoreSourceControlCached::Lock.Unlock();
	}
	
	// If the pin of a linked repository conflicts, abort the merge, as the editor can't resolve it.
	if (ConflictedLinks.Num() > 0)
	{
		if (RunBranchMergeAbort(InRepositoryRoot, InParameters, OutMessages, OutWarnings, OutErrors, OutFiles))
		{
			OutStagedRevisionId.Empty();
			OutMergedRevisionId.Empty();
		}

		OutErrors.Emplace(LOCTEXT("MergeLinkPinConflict", "Could not merge because the branches pin a linked repository to different revisions, which the editor cannot resolve.").ToString());
		return false;
	}

	// If a linked repository could not be reached, the merge left it as it was.
	if (!InaccessibleLinks.IsEmpty())
	{
		for (const FString& InaccessibleLink : InaccessibleLinks)
		{
			OutWarnings.Emplace(FText::Format(LOCTEXT("MergeLinkInaccessible", "Did not merge the linked repository at '{0}', because it could not be reached."), FText::FromString(InaccessibleLink)).ToString());
		}
	}

	// If there are no conflicts and the user provided a message, do an automatic commit.
	if (InMessage.Len() > 0 && ConflictedFiles.Num() == 0)
	{
		// Retry a few times as this been observed to fail due to OS access denied errors.
		for (int32 Index = 0; Index < 3; ++Index)
		{
			if (RunRevisionCommit(InRepositoryRoot, InMessage, InParameters, OutMessages, OutWarnings, OutErrors, OutFiles, OutCreatedRevisionId))
			{
				break;
			}
		}
	}

	// If there are no conflicts and the user provided a message and the automatic commit failed, abort the merge.
	if (InMessage.Len() > 0 && ConflictedFiles.Num() == 0 && OutCreatedRevisionId.IsEmpty())
	{
		if (RunBranchMergeAbort(InRepositoryRoot, InParameters, OutMessages, OutWarnings, OutErrors, OutFiles))
		{
			OutStagedRevisionId.Empty();
			OutMergedRevisionId.Empty();
		}
	}

	// Update the cache - lots of things changed.
	if (OutCreatedRevisionId.IsEmpty())
	{
		LoreSourceControlCached::Lock.Lock();
		{
			LoreSourceControlCached::StagedRevisionId.Emplace(InRepositoryRoot, OutStagedRevisionId);
			LoreSourceControlCached::MergedRevisionId.Emplace(InRepositoryRoot, OutMergedRevisionId);
		}
		LoreSourceControlCached::Lock.Unlock();

		RunRevisionInfo(InRepositoryRoot, OutMergedRevisionId, InParameters, OutMessages, OutWarnings, OutErrors);
	}
	else
	{
		LoreSourceControlCached::Lock.Lock();
		{
			LoreSourceControlCached::CurrentRevisionId.Emplace(InRepositoryRoot, OutCreatedRevisionId);
			LoreSourceControlCached::StagedRevisionId.Emplace(InRepositoryRoot, FString());
			LoreSourceControlCached::MergedRevisionId.Emplace(InRepositoryRoot, FString());
		}
		LoreSourceControlCached::Lock.Unlock();
	}

	LoreSourceControlHelpers::RunChangeStatus(InRepositoryRoot, OutMessages, OutWarnings, OutErrors);

	OutFiles.Append(Files);
	
	return ConflictedFiles.Num() > 0 || (OutCreatedRevisionId.Len() > 0) || (OutCreatedRevisionId.Len() == 0 && InMessage.Len() == 0);
}

bool RunBranchList(
	const FString& InRepositoryRoot,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	TArray<FLoreSourceControlBranchRef> Dummy;
	return RunBranchList(InRepositoryRoot, InParameters, OutMessages, OutWarnings, OutErrors, Dummy);
}

bool RunBranchList(
	const FString& InRepositoryRoot,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TArray<FLoreSourceControlBranchRef>& OutBranches)
{
	using namespace Helpers;

	// Lore lists one location per call, so each requested location gets its own listing.
	const bool bRemote = InParameters.Contains(TEXT("--remote"));
	const bool bLocal = InParameters.Contains(TEXT("--local")) || !bRemote;
	const bool bUpdateCache = InParameters.Contains(TEXT("--update-cache"));

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		TMap<FString, FLoreSourceControlBranchRef> Branches;

		FIncidentalCaches Caches;

		const auto Handler = [&Branches, &Caches](FLoreEventView Event, uint64 UserContext)
		{
			Caches.Capture(Event);

			if (FLoreBranchListEntryEventDataView EntryEvent = Event.AsBranchListEntry())
			{
				const FString Id = EntryEvent.GetId().ToString();
				const FString Head = EntryEvent.GetLatest().ToString();

				FLoreSourceControlBranchRef* ExistingBranch = Branches.Find(Id);

				const bool bIsLocal = (EntryEvent.GetLocation() == LORE_BRANCH_LOCATION_LOCAL);
				const bool bIsRemote = (EntryEvent.GetLocation() == LORE_BRANCH_LOCATION_REMOTE);
				const bool bIsZero = LoreSourceControlHelpers::IsEmptyOrZeros(Head);

				if (ExistingBranch != nullptr)
				{
					if (bIsLocal)
					{
						(*ExistingBranch)->bDeletedLocal = EntryEvent.IsArchived();
						if (!bIsZero)
						{
							(*ExistingBranch)->HeadLocal = Head;
						}
					}
					if (bIsRemote)
					{
						(*ExistingBranch)->bDeletedRemote = EntryEvent.IsArchived();
						if (!bIsZero)
						{
							(*ExistingBranch)->HeadRemote = Head;
						}
					}
				}
				else
				{
					const FLoreBranchPointArrayView Stack = EntryEvent.GetStack();

					FLoreSourceControlBranchPtr Branch = MakeShared<FLoreSourceControlBranch>();
					Branch->Id = Id;
					Branch->Name = EntryEvent.GetName().ToString();
					Branch->Category = EntryEvent.GetCategory().ToString();
					Branch->HeadLocal = bIsLocal && !bIsZero ? Head : FString();
					Branch->HeadRemote = bIsRemote && !bIsZero ? Head : FString();
					if (Stack.Num() > 0)
					{
						const FString ParentBranch = Stack[0].GetBranch().ToString();
						const FString ParentRevision = Stack[0].GetRevision().ToString();
						Branch->Parent = LoreSourceControlHelpers::IsEmptyOrZeros(ParentBranch) ? FString() : ParentBranch;
						Branch->BranchPoint = LoreSourceControlHelpers::IsEmptyOrZeros(ParentRevision) ? FString() : ParentRevision;
					}
					Branch->CreatedById = EntryEvent.GetCreator().ToString();
					Branch->CreatedAt = ToDateTime(EntryEvent.GetCreated());
					Branch->bDeletedLocal = bIsLocal && EntryEvent.IsArchived();
					Branch->bDeletedRemote = bIsRemote && EntryEvent.IsArchived();
					Branch->Stack = ToBranchStack(Stack);
					Branches.Add(Id, Branch.ToSharedRef());
				}
			}
		};

		FLoreBranchListArgs Args{};

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		bool bSuccess = true;

		if (bLocal)
		{
			FLoreGlobalArgs LocalGlobals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

			FLoreResult LocalResult = LoreCore::LoreBranchList(LocalGlobals, Args, Callback);
			bSuccess = LocalResult.IsSuccess();
			OutMessages.Append(MoveTemp(LocalResult.Messages));
			OutWarnings.Append(MoveTemp(LocalResult.Warnings));
			OutErrors.Append(MoveTemp(LocalResult.Errors));
		}

		if (bRemote && bSuccess)
		{
			FLoreGlobalArgs RemoteGlobals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());
			RemoteGlobals.SetRemote(true);

			FLoreResult RemoteResult = LoreCore::LoreBranchList(RemoteGlobals, Args, Callback);
			OutMessages.Append(MoveTemp(RemoteResult.Messages));
			OutWarnings.Append(MoveTemp(RemoteResult.Warnings));
			if (bLocal)
			{
				// Not fatal: an unreachable remote still leaves the local branches to list
				OutWarnings.Append(MoveTemp(RemoteResult.Errors));
			}
			else
			{
				bSuccess = RemoteResult.IsSuccess();
				OutErrors.Append(MoveTemp(RemoteResult.Errors));
			}
		}

		Caches.Apply(InRepositoryRoot);

		if (!bSuccess)
		{
			return false;
		}

		Branches.GenerateValueArray(OutBranches);
	}

	Helpers::ResolveUserIds(InRepositoryRoot, OutBranches);

	UpdateGuidCache(OutBranches);

	if (bUpdateCache)
	{
		UpdateBranchCache(InRepositoryRoot, OutBranches);
		UpdateBranchCacheMissing(InRepositoryRoot, OutMessages, OutWarnings, OutErrors);
	}

	return true;
}

bool RunBranchPush(
	const FString& InRepositoryRoot,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	const FString DummyBranch;
	return RunBranchPush(InRepositoryRoot, DummyBranch, InParameters, OutMessages, OutWarnings, OutErrors);
}

bool RunBranchPush(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		FString RepositoryId;
		FString BranchId;

		TArray<FString> RemoteHeadRevisionIds;
		TArray<uint64>  RemoteHeadRevisionNumbers;

		FBranchProgress Progress;

		FIncidentalCaches Caches;

		const auto Handler = [&RepositoryId, &BranchId, &RemoteHeadRevisionIds, &RemoteHeadRevisionNumbers, &Progress, &Caches](FLoreEventView Event, uint64 UserContext)
		{
			Caches.Capture(Event);
			Progress.Handle(Event);

			if (FLoreBranchPushEventDataView PushEvent = Event.AsBranchPush())
			{
				if (!PushEvent.IsLink() && !PushEvent.IsLayer())
				{
					RepositoryId = PushEvent.GetRepository().ToString();
					BranchId = PushEvent.GetBranch().ToString();
				}
			}
			else if (FLoreBranchPushRevisionPushEndEventDataView EndEvent = Event.AsBranchPushRevisionPushEnd())
			{
				if (EndEvent.GetRepository().ToString() == RepositoryId && EndEvent.GetBranch().ToString() == BranchId)
				{
					RemoteHeadRevisionIds.Emplace(EndEvent.GetNewRemoteRevision().ToString());
					RemoteHeadRevisionNumbers.Emplace(EndEvent.GetNewRemoteRevisionNumber());
				}
			}
		};

		const bool bForce = InParameters.Contains(TEXT("--force"));

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());
		Globals.SetForce(bForce);

		FLoreBranchPushArgs Args{};
		Args.SetBranch(InBranch);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreBranchPush(Globals, Args, Callback);

		Caches.Apply(InRepositoryRoot);

		Progress.Reset();

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}

		if (RemoteHeadRevisionIds.Num() > 0 && RemoteHeadRevisionNumbers.Num() > 0)
		{
			UpdateGuidCache(RemoteHeadRevisionIds, RemoteHeadRevisionNumbers);
			UpdateBranchCache(InRepositoryRoot, BranchId, RemoteHeadRevisionIds.Last(), RemoteHeadRevisionIds.Last());
		}
	}

	RunRepositoryMinimalState(InRepositoryRoot, TArray<FString>(), OutMessages, OutWarnings, OutErrors); // Updating local ahead / remote ahead.
	return true;
}

bool RunBranchReset(
	const FString& InRepositoryRoot,
	const FString& InRevision,
	const FString& InBranch,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		FString BranchId;
		FString Revision;

		FIncidentalCaches Caches;

		const auto Handler = [&BranchId, &Revision, &Caches](FLoreEventView Event, uint64 UserContext)
		{
			Caches.Capture(Event);

			if (FLoreBranchResetEventDataView ResetEvent = Event.AsBranchReset())
			{
				BranchId = ResetEvent.GetId().ToString();
				Revision = ResetEvent.GetRevision().ToString();
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreBranchResetArgs Args{};
		Args
			.SetRevision(InRevision)
			.SetBranch(InBranch);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreBranchReset(Globals, Args, Callback);

		Caches.Apply(InRepositoryRoot);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}

		UpdateBranchCache(InRepositoryRoot, BranchId, Revision, FString());
	}

	RunRepositoryMinimalState(InRepositoryRoot, TArray<FString>(), OutMessages, OutWarnings, OutErrors); // Updating local ahead / remote ahead.
	return true;
}

bool RunBranchSwitchImpl(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	const FString& InRevision,
	bool bInForce,
	bool bInReset,
	bool bInLocal,
	bool bInPreview,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles,
	FString& OutBranchId,
	FString& OutCurrentRevisionId,
	FString& OutLocalHeadRevisionId,
	FString& OutRemoteHeadRevisionId)
{
	using namespace Helpers;

	FString BranchId;
	FString CurrentRevisionId;
	FString LocalHeadRevisionId;
	FString RemoteHeadRevisionId;

	FBranchProgress Progress;

	FIncidentalCaches Caches;

	const auto Handler = [&InRepositoryRoot, &OutFiles, &BranchId, &CurrentRevisionId, &LocalHeadRevisionId, &RemoteHeadRevisionId, &Progress, &Caches](FLoreEventView Event, uint64 UserContext)
	{
		Caches.Capture(Event);
		Progress.Handle(Event);

		if (FLoreRevisionSyncFileEventDataView FileEvent = Event.AsRevisionSyncFile())
		{
			const FString AbsolutePath = ToPath(InRepositoryRoot, FileEvent.GetPath());

			const bool bIsFileByType = FileEvent.IsFile();
			const bool bIsFileByExtension = !FPathViews::GetExtension(AbsolutePath).IsEmpty();
			if (bIsFileByType || bIsFileByExtension)
			{
				OutFiles.Emplace(AbsolutePath);
			}
		}
		else if (FLoreBranchSwitchEndEventDataView EndEvent = Event.AsBranchSwitchEnd())
		{
			const FLoreBranchSwitchDataView Branch = EndEvent.GetBranch();

			BranchId = Branch.GetId().ToString();

			CurrentRevisionId = Branch.GetRevision().ToString();
			LocalHeadRevisionId = Branch.GetLatestLocal().ToString();
			RemoteHeadRevisionId = Branch.GetLatestRemote().ToString();
		}
	};

	FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, FScopedCall::CorrelationId());
	Globals
		.SetForce(bInForce)
		.SetLocal(bInLocal)
		.SetDryRun(bInPreview);

	FLoreBranchSwitchArgs Args{};
	Args
		.SetBranch(InBranch)
		.SetRevision(InRevision)
		.SetReset(bInReset);

	FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

	FLoreResult Result = LoreCore::LoreBranchSwitch(Globals, Args, Callback);

	Caches.Apply(InRepositoryRoot);

	Progress.Reset();

	OutMessages.Append(MoveTemp(Result.Messages));
	OutWarnings.Append(MoveTemp(Result.Warnings));
	OutErrors.Append(MoveTemp(Result.Errors));

	if (!Result.IsSuccess())
	{
		return false;
	}

	OutBranchId = BranchId;
	OutCurrentRevisionId = CurrentRevisionId;
	OutLocalHeadRevisionId = LocalHeadRevisionId;
	OutRemoteHeadRevisionId = RemoteHeadRevisionId;
	return true;
}

bool RunBranchSwitch(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	const FString& InRevision,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	using namespace Helpers;

	FString BranchId;
	FString CurrentRevisionId;
	FString LocalHeadRevisionId;
	FString RemoteHeadRevisionId;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		const bool bForce = InParameters.Contains(TEXT("--force"));
		const bool bReset = InParameters.Contains(TEXT("--reset"));
		const bool bLocal = InParameters.Contains(TEXT("--local"));
		const bool bPreview = false;

		if (!RunBranchSwitchImpl(InRepositoryRoot, InBranch, InRevision, bForce, bReset, bLocal, bPreview, OutMessages, OutWarnings, OutErrors, OutFiles, BranchId, CurrentRevisionId, LocalHeadRevisionId, RemoteHeadRevisionId))
		{
			return false;
		}
	}

	LoreSourceControlCached::Lock.Lock();
	{
		LoreSourceControlCached::LocalBranchId.Emplace(InRepositoryRoot, BranchId);
		LoreSourceControlCached::CurrentRevisionId.Emplace(InRepositoryRoot, CurrentRevisionId);
		LoreSourceControlCached::StagedRevisionId.Emplace(InRepositoryRoot, FString());
		LoreSourceControlCached::MergedRevisionId.Emplace(InRepositoryRoot, FString());
		LoreSourceControlCached::MergedParentRevisionId.Emplace(InRepositoryRoot, FString());
		LoreSourceControlCached::LocalAhead.Emplace(InRepositoryRoot, false);
		LoreSourceControlCached::RemoteAhead.Emplace(InRepositoryRoot, false);
	}
	LoreSourceControlCached::Lock.Unlock();

	UpdateBranchCache(InRepositoryRoot, BranchId, LocalHeadRevisionId, RemoteHeadRevisionId);
	UpdateBranchCacheMissing(InRepositoryRoot, OutMessages, OutWarnings, OutErrors);
	UpdateBranchChangesCache(InRepositoryRoot, TArray<FString>(), TSet<FString>()); // Reset branch changes.
	UpdateUnsavedChangesCache(InRepositoryRoot, TArray<FString>(), TSet<FString>()); // Reset unsaved changes.
	UpdateDirectoryChangesCache(InRepositoryRoot, TArray<FString>(), TSet<FString>()); // Reset directory changes.

	RunRepositoryMinimalState(InRepositoryRoot, TArray<FString>(), OutMessages, OutWarnings, OutErrors); // Updating local ahead / remote ahead.
	return true;
}

bool RunBranchSwitchPreview(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	const FString& InRevision,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		const bool bForce = InParameters.Contains(TEXT("--force"));
		const bool bReset = InParameters.Contains(TEXT("--reset"));
		const bool bLocal = InParameters.Contains(TEXT("--local"));
		const bool bPreview = true;

		FString BranchId;
		FString CurrentRevisionId;
		FString LocalHeadRevisionId;
		FString RemoteHeadRevisionId;
		if (!RunBranchSwitchImpl(InRepositoryRoot, InBranch, InRevision, bForce, bReset, bLocal, bPreview, OutMessages, OutWarnings, OutErrors, OutFiles, BranchId, CurrentRevisionId, LocalHeadRevisionId, RemoteHeadRevisionId))
		{
			return false;
		}
	}

	return true;
}

bool RunFileInfo(
	const FString& InRepositoryRoot,
	const FString& InRevision,
	const FString& InFile,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		const TArray<FString> Files = { InFile };

		TSet<FString> FilesOnDisk;
		TSet<FString> FilesInRevision;

		FIncidentalCaches Caches;

		const auto Handler = [&InRepositoryRoot, &FilesOnDisk, &FilesInRevision, &Caches](FLoreEventView Event, uint64 UserContext)
		{
			Caches.Capture(Event);

			if (FLoreFileInfoEventDataView InfoEvent = Event.AsFileInfo())
			{
				const bool bIsFile = InfoEvent.IsFile();
				const bool bIsInRevision = !InfoEvent.GetHash().IsZero() || !InfoEvent.GetContext().IsZero();

				if (bIsFile)
				{
					const FString AbsolutePath = ToPath(InRepositoryRoot, InfoEvent.GetPath());

					if (bIsInRevision)
					{
						FilesInRevision.Emplace(AbsolutePath);
					}
					else
					{
						FilesOnDisk.Emplace(AbsolutePath);
					}
				}
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreFileInfoArgs Args{};
		Args
			.SetPaths(Files)
			.SetRevision(InRevision);

		// If the file exists in the given revision (or current revision if not given),
		//		an event describing the file is returned and a zero exit code is given.
		// If the file exists on disk,
		//		an event describing the file is returned and a zero exit code is given.
		// If the file does not exist in the given revision (or current if not given) and does not exist on disk,
		//		no event is returned and a zero exit code is given.

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreFileInfo(Globals, Args, Callback);

		Caches.Apply(InRepositoryRoot);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}
		if (InRevision != FString())
		{
			if (FilesInRevision.IsEmpty())
			{
				return false;
			}
		}
	}

	return true;
}

bool RunFileHistory(
	const FString& InRepositoryRoot,
	const FString& InRevision,
	const FString& InFile,
	uint32 InLength,
	uint32 InDepth,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TArray<TSharedRef<FLoreSourceControlRevision, ESPMode::ThreadSafe>>& OutRevisions)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		TArray<TSharedRef<FLoreSourceControlRevision, ESPMode::ThreadSafe>> Revisions;

		FIncidentalCaches Caches;

		const auto Handler = [&InFile, &Revisions, &Caches](FLoreEventView Event, uint64 UserContext)
		{
			Caches.Capture(Event);

			if (FLoreFileHistoryEventDataView HistoryEvent = Event.AsFileHistory())
			{
				const FString ParentIdSelf = HistoryEvent.GetParent().ToString();
				const FString ParentIdMerge = HistoryEvent.GetParentOther().ToString();

				TSharedRef<FLoreSourceControlRevision, ESPMode::ThreadSafe> Revision = MakeShareable(new FLoreSourceControlRevision());
				Revision->FileName = InFile;
				Revision->FileAction = ToString(HistoryEvent.GetAction());
				Revision->FileSize = HistoryEvent.GetSize();
				Revision->RepositoryId = HistoryEvent.GetRepository().ToString();
				Revision->RevisionId = HistoryEvent.GetRevision().ToString();
				Revision->RevisionNumber = HistoryEvent.GetRevisionNumber();
				Revision->RevisionMessage = FString();
				Revision->RevisionCreatedBy = FString();
				Revision->RevisionCreatedAt = FDateTime::MinValue();
				Revision->RevisionCommittedBy = FString();
				Revision->RevisionMergedBy = FString();
				Revision->ParentIdSelf = LoreSourceControlHelpers::IsEmptyOrZeros(ParentIdSelf) ? FString() : ParentIdSelf;
				Revision->ParentIdMerge = LoreSourceControlHelpers::IsEmptyOrZeros(ParentIdMerge) ? FString() : ParentIdMerge;
				Revisions.Emplace(Revision);
			}
			else if (FLoreMetadataEventDataView MetadataEvent = Event.AsMetadata())
			{
				const FString Key = MetadataEvent.GetKey().ToString();
				const FLoreMetadataView Value = MetadataEvent.GetValue();
				if (Key == ID_Metadata_Message)
				{
					Revisions.Last()->RevisionMessage = Value.GetString().ToString();
				}
				else if (Key == ID_Metadata_CreatedAt)
				{
					Revisions.Last()->RevisionCreatedAt = ToDateTime(Value.GetNumeric());
				}
				else if (Key == ID_Metadata_CreatedBy)
				{
					Revisions.Last()->RevisionCreatedBy = Value.GetString().ToString();
				}
				else if (Key == ID_Metadata_CommittedBy)
				{
					Revisions.Last()->RevisionCommittedBy = Value.GetString().ToString();
				}
				else if (Key == ID_Metadata_MergedBy)
				{
					Revisions.Last()->RevisionMergedBy = Value.GetString().ToString();
				}
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreFileHistoryArgs Args{};
		Args
			.SetPath(InFile)
			.SetRevision(InRevision)
			.SetLength(InLength)
			.SetDepth(InDepth);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreFileHistory(Globals, Args, Callback);

		Caches.Apply(InRepositoryRoot);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}

		Swap(Revisions, OutRevisions);
	}

	Helpers::ResolveUserIds(InRepositoryRoot, OutRevisions);

	return true;
}

bool RunFileHeadStatus(
	const FString& InRepositoryRoot,
	TSet<FString>& OutNotCurrent)
{
	TArray<FString> DummyMessages;
	TArray<FString> DummyWarnings;
	TArray<FString> DummyErrors;
	return LoreSourceControlHelpers::RunHeadQuery(InRepositoryRoot, DummyMessages, DummyWarnings, DummyErrors, OutNotCurrent);
}

bool RunFileMetadataGet(
	const FString& InRepositoryRoot,
	const FString& InRevision,
	const FString& InFile,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	FString& OutAssetName,
	FString& OutAssetClass,
	FString& OutMetaJsonAddress,
	FString& OutThumbnailAddress)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		FString AssetName;
		FString AssetClass;
		FString MetaJsonAddress;
		FString ThumbnailAddress;

		FIncidentalCaches Caches;

		const auto Handler = [&AssetName, &AssetClass, &MetaJsonAddress, &ThumbnailAddress, &Caches](FLoreEventView Event, uint64 UserContext)
		{
			Caches.Capture(Event);

			if (FLoreMetadataEventDataView MetadataEvent = Event.AsMetadata())
			{
				const FString Key = MetadataEvent.GetKey().ToString();
				const FLoreMetadataView Value = MetadataEvent.GetValue();
				if (Key == ID_Metadata_AssetName)
				{
					AssetName = Value.GetString().ToString();
				}
				else if (Key == ID_Metadata_AssetClass)
				{
					AssetClass = Value.GetString().ToString();
				}
				else if (Key == ID_Metadata_MetaJson)
				{
					MetaJsonAddress = ToString(Value);
				}
				else if (Key == ID_Metadata_Thumbnail)
				{
					ThumbnailAddress = ToString(Value);
				}
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreFileMetadataListArgs Args{};
		Args
			.SetPath(InFile)
			.SetRevision(InRevision);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreFileMetadataList(Globals, Args, Callback);

		Caches.Apply(InRepositoryRoot);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}

		Swap(OutAssetName, AssetName);
		Swap(OutAssetClass, AssetClass);
		Swap(OutMetaJsonAddress, MetaJsonAddress);
		Swap(OutThumbnailAddress, ThumbnailAddress);
	}

	return true;
}

bool RunFileMetadataSet(
	const FString& InRepositoryRoot,
	const TArray<FString>& InParameters,
	const TArray<FString>& InFiles,
	const TArray<FString>& InAssetNames,
	const TArray<FString>& InAssetClasses,
	const TArray<FString>& InMetaJsonPaths,
	const TArray<FString>& InThumbnailPaths,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__), InFiles.Num());

		TArray<FString> KeysArray;
		TArray<FString> ValuesArray;
		TArray<lore_metadata_type_t> FormatsArray;
		TArray<uint32> EntriesArray;

		KeysArray.Reserve(InFiles.Num() * 4);
		ValuesArray.Reserve(InFiles.Num() * 4);
		FormatsArray.Reserve(InFiles.Num() * 4);
		EntriesArray.Reserve(InFiles.Num());

		const auto AddEntry = [&KeysArray, &ValuesArray, &FormatsArray](const FString& InKey, const FString& InValue, lore_metadata_type_t InFormat)
		{
			KeysArray.Emplace(InKey);
			ValuesArray.Emplace(InValue);
			FormatsArray.Emplace(InFormat);
		};

		for (int32 Index = 0; Index < InFiles.Num(); ++Index)
		{
			uint32 NumEntries = 0;

			const FString& AssetName = InAssetNames[Index];
			if (AssetName.Len() > 0)
			{
				AddEntry(ID_Metadata_AssetName, AssetName, LORE_METADATA_TYPE_STRING);
				++NumEntries;
			}

			const FString& AssetClass = InAssetClasses[Index];
			if (AssetClass.Len() > 0)
			{
				AddEntry(ID_Metadata_AssetClass, AssetClass, LORE_METADATA_TYPE_STRING);
				++NumEntries;
			}

			const FString& MetaJsonPath = InMetaJsonPaths[Index];
			if (MetaJsonPath.Len() > 0)
			{
				AddEntry(ID_Metadata_MetaJson, MetaJsonPath, LORE_METADATA_TYPE_BINARY);
				++NumEntries;
			}

			const FString& ThumbnailPath = InThumbnailPaths[Index];
			if (ThumbnailPath.Len() > 0)
			{
				AddEntry(ID_Metadata_Thumbnail, ThumbnailPath, LORE_METADATA_TYPE_BINARY);
				++NumEntries;
			}

			EntriesArray.Emplace(NumEntries);
		}

		FIncidentalCaches Caches;

		const auto Handler = [&Caches](FLoreEventView Event, uint64 UserContext)
		{
			Caches.Capture(Event);
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreFileMetadataSetArgs Args{};
		Args
			.SetPaths(InFiles)
			.SetKeys(KeysArray)
			.SetValues(ValuesArray)
			.SetFormats(FormatsArray)
			.SetEntries(EntriesArray);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreFileMetadataSet(Globals, Args, Callback);

		Caches.Apply(InRepositoryRoot);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}
	}

	return true;
}

bool RunFileReset(
	const FString& InRepositoryRoot,
	const TArray<FString>& InParameters,
	const TArray<FString>& InFiles,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__), InFiles.Num());

		using namespace LoreSourceControlProgress;

		// Read on the calling thread, the handler may not be invoked on it.
		const bool bProgress = bProgressThread;

		TUniquePtr<FScopedProgress> Progress;

		FIncidentalCaches Caches;

		const auto Handler = [&InRepositoryRoot, &OutFiles, &Progress, &Caches, bProgress](FLoreEventView Event, uint64 UserContext)
		{
			Caches.Capture(Event);

			if (FLoreFileResetBeginEventDataView BeginEvent = Event.AsFileResetBegin())
			{
				ensureMsgf(!Progress.IsValid(), TEXT("This should not happen."));

				const int64 Total = BeginEvent.GetPathCount();
				Progress = bProgress ? MakeUnique<FScopedProgress>(Total) : nullptr;
			}
			else if (FLoreFileResetProgressEventDataView ProgressEvent = Event.AsFileResetProgress())
			{
				if (Progress.IsValid())
				{
					const FLoreFileResetCountDataView Count = ProgressEvent.GetCount();
					const int64 Current = Count.GetFileResetCount() + Count.GetFileDeleteCount();
					Progress->EnterProgress(Current);
				}
			}
			else if (Event.AsFileResetEnd())
			{
				Progress.Reset();
			}
			else if (FLoreFileResetFileEventDataView FileEvent = Event.AsFileResetFile())
			{
				const FString AbsolutePath = ToPath(InRepositoryRoot, FileEvent.GetPath());

				const bool bIsFile = !FPathViews::GetExtension(AbsolutePath).IsEmpty();
				if (bIsFile)
				{
					OutFiles.Emplace(AbsolutePath);
				}
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreFileResetArgs Args{};
		Args
			.SetPaths(InFiles)
			.SetPurge(true);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreFileReset(Globals, Args, Callback);

		Caches.Apply(InRepositoryRoot);

		Progress.Reset();

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}
	}

	return true;
}

bool RunFileResetToLastMerged(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	const TArray<FString>& InParameters,
	const TArray<FString>& InFiles,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__), InFiles.Num());

		using namespace LoreSourceControlProgress;

		// Read on the calling thread, the handler may not be invoked on it.
		const bool bProgress = bProgressThread;

		TUniquePtr<FScopedProgress> Progress;

		FIncidentalCaches Caches;

		const auto Handler = [&InRepositoryRoot, &OutFiles, &Progress, &Caches, bProgress](FLoreEventView Event, uint64 UserContext)
		{
			Caches.Capture(Event);

			if (FLoreFileResetBeginEventDataView BeginEvent = Event.AsFileResetBegin())
			{
				ensureMsgf(!Progress.IsValid(), TEXT("This should not happen."));

				const int64 Total = BeginEvent.GetPathCount();
				Progress = bProgress ? MakeUnique<FScopedProgress>(Total) : nullptr;
			}
			else if (FLoreFileResetProgressEventDataView ProgressEvent = Event.AsFileResetProgress())
			{
				if (Progress.IsValid())
				{
					const FLoreFileResetCountDataView Count = ProgressEvent.GetCount();
					const int64 Current = Count.GetFileResetCount() + Count.GetFileDeleteCount();
					Progress->EnterProgress(Current);
				}
			}
			else if (Event.AsFileResetEnd())
			{
				Progress.Reset();
			}
			else if (FLoreFileResetFileEventDataView FileEvent = Event.AsFileResetFile())
			{
				const FString AbsolutePath = ToPath(InRepositoryRoot, FileEvent.GetPath());

				const bool bIsFile = !FPathViews::GetExtension(AbsolutePath).IsEmpty();
				if (bIsFile)
				{
					OutFiles.Emplace(AbsolutePath);
				}
			}
		};

		const bool bMine = InParameters.Contains(TEXT("--mine"));
		const bool bTheirs = InParameters.Contains(TEXT("--theirs"));

		int32 MergeSide = 0;
		if (bMine && !bTheirs)
		{
			MergeSide = 1;
		}
		if (!bMine && bTheirs)
		{
			MergeSide = 2;
		}

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreFileResetToLastMergedArgs Args{};
		Args
			.SetBranch(InBranch)
			.SetPaths(InFiles)
			.SetPurge(true)
			.SetMergeSide(MergeSide);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreFileResetToLastMerged(Globals, Args, Callback);

		Caches.Apply(InRepositoryRoot);

		Progress.Reset();

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}
	}

	return true;
}

bool RunFileStage(
	const FString& InRepositoryRoot,
	const TArray<FString>& InParameters,
	const TArray<FString>& InFiles,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__), InFiles.Num());

		using namespace LoreSourceControlProgress;

		// Read on the calling thread, the handler may not be invoked on it.
		const bool bProgress = bProgressThread;

		TUniquePtr<FScopedProgress> Progress;

		FIncidentalCaches Caches;

		const auto Handler = [&InRepositoryRoot, &OutFiles, &Progress, &Caches, bProgress](FLoreEventView Event, uint64 UserContext)
		{
			Caches.Capture(Event);

			if (FLoreFileStageBeginEventDataView BeginEvent = Event.AsFileStageBegin())
			{
				ensureMsgf(!Progress.IsValid(), TEXT("This should not happen."));

				const int64 Total = BeginEvent.GetPathCount();
				Progress = bProgress ? MakeUnique<FScopedProgress>(Total) : nullptr;
			}
			else if (FLoreFileStageProgressEventDataView ProgressEvent = Event.AsFileStageProgress())
			{
				if (Progress.IsValid())
				{
					const FLoreFileStageCountDataView Count = ProgressEvent.GetCount();
					const int64 Current = Count.GetFileAddCount() + Count.GetFileDeleteCount() + Count.GetFileModifyCount() + Count.GetFileMoveCount();
					Progress->EnterProgress(Current);
				}
			}
			else if (Event.AsFileStageEnd())
			{
				Progress.Reset();
			}
			else if (FLoreFileStageFileEventDataView FileEvent = Event.AsFileStageFile())
			{
				const FString AbsolutePath = ToPath(InRepositoryRoot, FileEvent.GetPath());
				OutFiles.Emplace(AbsolutePath);
			}
		};

		const bool bKeep = InParameters.Contains(TEXT("--keep"));
		const bool bRename = InParameters.Contains(TEXT("--rename"));
		const bool bForce = InParameters.Contains(TEXT("--force"));
		const bool bScan = InParameters.Contains(TEXT("--scan"));

		const uint32 CASE_ERROR = 0;
		const uint32 CASE_KEEP = 1;   // Update filesystem.
		const uint32 CASE_RENAME = 2; // Update repository.

		uint32 CaseChange = CASE_ERROR;
		if (bKeep)
		{
			CaseChange = CASE_KEEP;
		}
		if (bRename)
		{
			CaseChange = CASE_RENAME;
		}

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());
		Globals.SetForce(bForce);

		FLoreFileStageArgs Args{};
		Args
			.SetPaths(InFiles)
			.SetCaseChange(CaseChange)
			.SetScan(bScan);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreFileStage(Globals, Args, Callback);

		Caches.Apply(InRepositoryRoot);

		Progress.Reset();

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}
	}

	RunRepositoryStatusStaged(InRepositoryRoot, OutMessages, OutWarnings, OutErrors);
	return true;
}

bool RunFileUnstage(
	const FString& InRepositoryRoot,
	const TArray<FString>& InParameters,
	const TArray<FString>& InFiles,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__), InFiles.Num());

		using namespace LoreSourceControlProgress;

		// Read on the calling thread, the handler may not be invoked on it.
		const bool bProgress = bProgressThread;

		TUniquePtr<FScopedProgress> Progress;

		FIncidentalCaches Caches;

		const auto Handler = [&InRepositoryRoot, &OutFiles, &Progress, &Caches, bProgress](FLoreEventView Event, uint64 UserContext)
		{
			Caches.Capture(Event);

			if (FLoreFileUnstageBeginEventDataView BeginEvent = Event.AsFileUnstageBegin())
			{
				ensureMsgf(!Progress.IsValid(), TEXT("This should not happen."));

				const int64 Total = BeginEvent.GetPathCount();
				Progress = bProgress ? MakeUnique<FScopedProgress>(Total) : nullptr;
			}
			else if (FLoreFileUnstageProgressEventDataView ProgressEvent = Event.AsFileUnstageProgress())
			{
				if (Progress.IsValid())
				{
					const FLoreFileUnstageCountDataView Count = ProgressEvent.GetCount();
					const int64 Current = Count.GetFileDiscardedCount() + Count.GetFileUnstagedCount();
					Progress->EnterProgress(Current);
				}
			}
			else if (Event.AsFileUnstageEnd())
			{
				Progress.Reset();
			}
			else if (FLoreFileUnstageFileEventDataView FileEvent = Event.AsFileUnstageFile())
			{
				const FString AbsolutePath = ToPath(InRepositoryRoot, FileEvent.GetPath());

				const bool bIsFile = !FPathViews::GetExtension(AbsolutePath).IsEmpty();
				if (bIsFile)
				{
					OutFiles.Emplace(AbsolutePath);
				}
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreFileUnstageArgs Args{};
		Args.SetPaths(InFiles);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreFileUnstage(Globals, Args, Callback);

		Caches.Apply(InRepositoryRoot);

		Progress.Reset();

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}
	}

	RunRepositoryStatusStaged(InRepositoryRoot, OutMessages, OutWarnings, OutErrors);
	return true;
}

bool RunFileWriteByPath(
	const FString& InRepositoryRoot,
	const FString& InRevision,
	const FString& InFile,
	const FString& InOutputFile,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		const bool bForce = true;

		FIncidentalCaches Caches;

		const auto Handler = [&Caches](FLoreEventView Event, uint64 UserContext)
		{
			Caches.Capture(Event);
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());
		Globals.SetForce(bForce);

		FLoreFileWriteArgs Args{};
		Args
			.SetPath(InFile)
			.SetRevision(InRevision)
			.SetOutput(InOutputFile);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreFileWrite(Globals, Args, Callback);

		Caches.Apply(InRepositoryRoot);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}
	}

	return true;
}

bool RunFileWriteByAddress(
	const FString& InRepositoryRoot,
	const FString& InAddress,
	const FString& InOutputFile,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		FIncidentalCaches Caches;

		const auto Handler = [&Caches](FLoreEventView Event, uint64 UserContext)
		{
			Caches.Capture(Event);
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreFileWriteArgs Args{};
		Args
			.SetAddress(InAddress)
			.SetOutput(InOutputFile);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreFileWrite(Globals, Args, Callback);

		Caches.Apply(InRepositoryRoot);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}
	}

	return true;
}

bool RunRepositoryCloneImpl(
	const FString& InRepositoryRoot,
	const FString& InRepositoryUrl,
	const FString& InRevision,
	const FString& InView,
	bool bInBare,
	bool bInPreview,
	bool bInSharedStore,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TArray<FString>& OutFiles,
	TArray<uint64>& OutSizes)
{
	using namespace Helpers;

	const FString DataDirectoryUrc = FPaths::Combine(InRepositoryRoot, TEXT(".urc"));
	const FString DataDirectoryLore = FPaths::Combine(InRepositoryRoot, TEXT(".lore"));
	const bool bDataDirectoryExists = FPaths::DirectoryExists(DataDirectoryUrc) || FPaths::DirectoryExists(DataDirectoryLore);

	using namespace LoreSourceControlProgress;

	// Read on the calling thread, the handler may not be invoked on it.
	const bool bProgress = bProgressThread;

	TUniquePtr<FScopedProgress> Progress;

	const auto Handler = [&Progress, bProgress](FLoreEventView Event, uint64 UserContext)
	{
		// Clone downloads (bytes transferred) and then syncs the working files (bytes updated), each with its own progress.
		const auto Update = [&Progress, bProgress](uint64 Total, uint64 Current)
		{
			if (!Progress.IsValid() && bProgress)
			{
				Progress = MakeUnique<FScopedProgress>(Total);
			}
			if (Progress.IsValid())
			{
				Progress->EnterProgress(Current);
			}
		};

		if (Event.AsRepositoryCloneBegin())
		{
			ensureMsgf(!Progress.IsValid(), TEXT("This should not happen."));
		}
		else if (FLoreRepositoryCloneProgressEventDataView CloneEvent = Event.AsRepositoryCloneProgress())
		{
			const FLoreRepositoryCloneCountDataView Count = CloneEvent.GetCount();
			if (Count.IsDiscoveryComplete())
			{
				Update(Count.GetBytesTotal(), Count.GetBytesTransferred());
			}
			else
			{
				ensure(!Progress.IsValid());
			}
		}
		else if (Event.AsRepositoryCloneEnd())
		{
			Progress.Reset();
		}
		else if (FLoreRevisionSyncProgressEventDataView SyncEvent = Event.AsRevisionSyncProgress())
		{
			if (SyncEvent.IsDiscoveryComplete())
			{
				Update(SyncEvent.GetBytesUpdateTotal(), SyncEvent.GetBytesUpdate());
			}
			else
			{
				ensure(!Progress.IsValid());
			}
		}
		else if (Event.AsRevisionSyncRevision())
		{
			Progress.Reset();
		}
	};

	FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, FScopedCall::CorrelationId());
	Globals.SetDryRun(bInPreview);

	FLoreRepositoryCloneArgs Args{};
	Args
		.SetRepositoryUrl(InRepositoryUrl)
		.SetRevision(InRevision)
		.SetView(InView)
		.SetBare(bInBare)
		.SetUseSharedStore(bInSharedStore ? LORE_SHARED_STORE_MODE_ENABLED : LORE_SHARED_STORE_MODE_DISABLED)
		.SetSharedStorePath(LoreSourceControlUtils::GetSharedStoreDir());

	FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

	FLoreResult Result = LoreCore::LoreRepositoryClone(Globals, Args, Callback);

	OutMessages.Append(MoveTemp(Result.Messages));
	OutWarnings.Append(MoveTemp(Result.Warnings));
	OutErrors.Append(MoveTemp(Result.Errors));

	if (!Result.IsSuccess())
	{
		if (!bDataDirectoryExists)
		{
			IFileManager::Get().DeleteDirectory(*DataDirectoryUrc, false /*RequireExists*/, true /*Tree*/);
			IFileManager::Get().DeleteDirectory(*DataDirectoryLore, false /*RequireExists*/, true /*Tree*/);
		}

		return false;
	}

	return true;
}

bool RunRepositoryCloneWithRetry(
	const FString& InRepositoryRoot,
	const FString& InRepositoryUrl,
	const FString& InRevision,
	const FString& InView,
	bool bInBare,
	bool bInPreview,
	bool bInSharedStore,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TArray<FString>& OutFiles,
	TArray<uint64>& OutSizes)
{
	// Initial attempt using the given endpoint.
	if (RunRepositoryCloneImpl(InRepositoryRoot, InRepositoryUrl, InRevision, InView, bInBare, bInPreview, bInSharedStore, OutMessages, OutWarnings, OutErrors, OutFiles, OutSizes))
	{
		return true;
	}

	// If the default endpoint fails, fall back on using the grpcs endpoint.
	FString RepositoryUrlGrpc = TEXT("grpcs://") + InRepositoryUrl;
	RepositoryUrlGrpc.ReplaceInline(TEXT("urc://"), TEXT(""));
	RepositoryUrlGrpc.ReplaceInline(TEXT("urcs://"), TEXT(""));
	RepositoryUrlGrpc.ReplaceInline(TEXT("lore://"), TEXT(""));
	RepositoryUrlGrpc.ReplaceInline(TEXT("lores://"), TEXT(""));

	// Reset output containers.
	OutFiles.Empty();
	OutSizes.Empty();

	// Retry.
	if (RunRepositoryCloneImpl(InRepositoryRoot, RepositoryUrlGrpc, InRevision, InView, bInBare, bInPreview, bInSharedStore, OutMessages, OutWarnings, OutErrors, OutFiles, OutSizes))
	{
		return true;
	}

	return false;
}

bool RunRepositoryClone(
	const FString& InRepositoryRoot,
	const FString& InRepositoryUrl,
	const FString& InRevision,
	const FString& InView,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		TArray<FString> Files;
		TArray<uint64> Sizes;

		const bool bBare = InParameters.Contains(TEXT("--bare"));
		const bool bPreview = false;
		const bool bSharedStore = InParameters.Contains(TEXT("--shared-store"));
		if (!RunRepositoryCloneWithRetry(InRepositoryRoot, InRepositoryUrl, InRevision, InView, bBare, bPreview, bSharedStore, OutMessages, OutWarnings, OutErrors, Files, Sizes))
		{
			return false;
		}

		OutFiles.Append(Files);
	}

	return true;
}

bool RunRepositoryClonePreview(
	const FString& InRepositoryRoot,
	const FString& InRepositoryUrl,
	const FString& InRevision,
	const FString& InView,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TArray<FString>& OutFiles,
	TArray<uint64>& OutSizes)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		const bool bBare = InParameters.Contains(TEXT("--bare"));
		const bool bPreview = true;
		const bool bSharedStore = InParameters.Contains(TEXT("--shared-store"));
		if (!RunRepositoryCloneWithRetry(InRepositoryRoot, InRepositoryUrl, InRevision, InView, bBare, bPreview, bSharedStore, OutMessages, OutWarnings, OutErrors, OutFiles, OutSizes))
		{
			return false;
		}
	}

	return true;
}

bool RunRepositoryCreate(
	const FString& InRepositoryRoot,
	const FString& InRepositoryUrl,
	const FString& InRepositoryId,
	const FString& InRepositoryDescription,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		const FString DataDirectoryUrc = FPaths::Combine(InRepositoryRoot, TEXT(".urc"));
		const FString DataDirectoryLore = FPaths::Combine(InRepositoryRoot, TEXT(".lore"));
		const bool bDataDirectoryExists = FPaths::DirectoryExists(DataDirectoryUrc) || FPaths::DirectoryExists(DataDirectoryLore);

		FLoreRepositoryId Id;
		const auto Handler = [&Id](FLoreEventView Event, uint64 UserContext)
		{
			if (FLoreRepositoryCreateEventDataView RepositoryEvent = Event.AsRepositoryCreate())
			{
				Id = RepositoryEvent.GetId();
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreRepositoryCreateArgs Args{};
		Args
			.SetRepositoryUrl(InRepositoryUrl)
			.SetId(Helpers::FormatGuid(InRepositoryId))
			.SetDescription(InRepositoryDescription)
			.SetUseSharedStore(InParameters.Contains(TEXT("--shared-store")) ? LORE_SHARED_STORE_MODE_ENABLED : LORE_SHARED_STORE_MODE_DISABLED)
			.SetSharedStorePath(LoreSourceControlUtils::GetSharedStoreDir());

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreRepositoryCreate(Globals, Args, Callback);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			if (!bDataDirectoryExists)
			{
				IFileManager::Get().DeleteDirectory(*DataDirectoryUrc, false /*RequireExists*/, true /*Tree*/);
				IFileManager::Get().DeleteDirectory(*DataDirectoryLore, false /*RequireExists*/, true /*Tree*/);
			}

			return false;
		}
	}

	return true;
}

bool RunLockFileAcquire(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	const TArray<FString>& InFiles,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	using namespace Helpers;

	if (InFiles.Num() > 0)
	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__), InFiles.Num());

		const auto Handler = [&InRepositoryRoot, &OutFiles](FLoreEventView Event, uint64 UserContext)
			{
				if (FLoreLockFileAcquireEventDataView AcquireEvent = Event.AsLockFileAcquire())
				{
					FString AbsolutePath = ToPath(InRepositoryRoot, AcquireEvent.GetPath());
					OutFiles.Add(MoveTemp(AbsolutePath));
				}
			};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreLockFileAcquireArgs Args{};
		Args
			.SetPaths(InFiles)
			.SetBranch(InBranch);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreLockFileAcquire(Globals, Args, Callback);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		return Result.IsSuccess();
	}

	return true;
}

bool RunLockFileQuery(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	const FString& InOwner,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TArray<FLoreSourceControlLock>& OutLocks)
{
	return LoreSourceControlHelpers::RunLockQuery(InRepositoryRoot, InBranch, InOwner, OutMessages, OutWarnings, OutErrors, OutLocks);
}

bool RunLockFileStatus(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	const TArray<FString>& InFiles,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutLockedByYou,
	TSet<FString>& OutLockedByOther)
{
	if (InFiles.IsEmpty())
	{
		return LoreSourceControlHelpers::RunLockQuery(InRepositoryRoot, InBranch, OutMessages, OutWarnings,
														  OutErrors, OutLockedByYou, OutLockedByOther);
	}
	else
	{
		return LoreSourceControlHelpers::RunLockStatus(InRepositoryRoot, InBranch, InFiles, OutMessages, OutWarnings, OutErrors,
														   OutLockedByYou, OutLockedByOther);
	}
}

bool RunLockFileStatus(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	TSet<FString>& OutLockedByYou,
	TSet<FString>& OutLockedByOther)
{
	TArray<FString> DummyFiles;
	TArray<FString> DummyMessages;
	TArray<FString> DummyWarnings;
	TArray<FString> DummyErrors;
	return RunLockFileStatus(InRepositoryRoot, InBranch, DummyFiles, DummyMessages, DummyWarnings, DummyErrors, OutLockedByYou, OutLockedByOther);
}

bool RunLockFileStatusOwn(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	const TArray<FString>& InFiles,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutLockedByYou)
{
	if (InFiles.IsEmpty())
	{
		TArray<FLoreSourceControlLock> Locks;
		if (LoreSourceControlHelpers::RunLockQuery(InRepositoryRoot, InBranch, LoreSourceControlCached::GetUserId(), OutMessages, OutWarnings, OutErrors, Locks))
		{
			OutLockedByYou.Reserve(Locks.Num());
			for (FLoreSourceControlLock& Lock : Locks)
			{
				OutLockedByYou.Add(MoveTemp(Lock.AbsolutePath));
			}

			return true;
		}
	}
	else
	{
		TSet<FString> LockedByOther;
		return LoreSourceControlHelpers::RunLockStatus(InRepositoryRoot, InBranch, InFiles, OutMessages, OutWarnings, OutErrors, OutLockedByYou, LockedByOther);
	}

	return false;
}

bool RunLockFileStatus(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	const TArray<FString>& InFiles,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TMap<FString, FString>& OutLockedBy)
{
	using namespace Helpers;

	if (InFiles.Num() > 0)
	{
		for (const FString& File : InFiles)
		{
			OutLockedBy.Add(File, FString());
		}
	}

	TArray<FString> RepositoryFiles;
	Helpers::ToRepositoryFilenames(InRepositoryRoot, InFiles, RepositoryFiles);

	if (RepositoryFiles.Num() > 0)
	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__), InFiles.Num());

		const auto Handler = [&InRepositoryRoot, &OutLockedBy](FLoreEventView Event, uint64 UserContext)
			{
				if (FLoreLockFileStatusEventDataView StatusEvent = Event.AsLockFileStatus())
				{
					FString AbsolutePath = ToPath(InRepositoryRoot, StatusEvent.GetPath());
					FString Owner = StatusEvent.GetOwner().ToString();

					OutLockedBy.Add(MoveTemp(AbsolutePath), MoveTemp(Owner));
				}
			};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreLockFileStatusArgs Args;
		Args
			.SetPaths(RepositoryFiles)
			.SetBranch(InBranch);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreLockFileStatus(Globals, Args, Callback);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		return Result.IsSuccess();
	}

	return true;
}

bool RunLockFileRelease(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	const TArray<FString>& InFiles,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	using namespace Helpers;

	TArray<FString> RepositoryFiles;
	Helpers::ToRepositoryFilenames(InRepositoryRoot, InFiles, RepositoryFiles);

	if (RepositoryFiles.Num() > 0)
	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__), InFiles.Num());

		const auto Handler = [&InRepositoryRoot, &OutFiles](FLoreEventView Event, uint64 UserContext)
			{
				if (FLoreLockFileReleaseEventDataView ReleaseEvent = Event.AsLockFileRelease())
				{
					FString AbsolutePath = ToPath(InRepositoryRoot, ReleaseEvent.GetPath());
					OutFiles.Add(MoveTemp(AbsolutePath));
				}
			};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());
		Globals.SetForce(true);

		FLoreLockFileReleaseArgs Args{};
		Args
			.SetPaths(RepositoryFiles)
			.SetBranch(InBranch);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreLockFileRelease(Globals, Args, Callback);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		return Result.IsSuccess();
	}

	return true;
}

bool RunLockFileReleaseOwn(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	const TArray<FString>& InFiles,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	TSet<FString> LockedByYou;
	TSet<FString> LockedByOther;
	if (LoreSourceControlHelpers::RunLockStatus(InRepositoryRoot, InBranch, InFiles, OutMessages, OutWarnings, OutErrors, LockedByYou, LockedByOther))
	{
		return RunLockFileRelease(InRepositoryRoot, InBranch, LockedByYou.Array(), OutMessages, OutWarnings, OutErrors, OutFiles);
	}

	return false;
}

bool RunLockFileReleaseAll(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	const FString& InOwnerId,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		const auto Handler = [&InRepositoryRoot, &OutFiles](FLoreEventView Event, uint64 UserContext)
			{
				if (FLoreLockFileReleaseEventDataView ReleaseEvent = Event.AsLockFileRelease())
				{
					FString AbsolutePath = ToPath(InRepositoryRoot, ReleaseEvent.GetPath());
					OutFiles.Add(MoveTemp(AbsolutePath));
				}
			};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());
		Globals.SetForce(true);

		FLoreLockFileReleaseArgs Args{};
		Args
			.SetBranch(InBranch)
			.SetOwnerId(InOwnerId);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreLockFileRelease(Globals, Args, Callback);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		return Result.IsSuccess();
	}
}

bool RunRepositoryFlush(
	const FString& InRepositoryRoot,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		const auto Handler = [](FLoreEventView Event, uint64 UserContext)
		{
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());
		Globals
			.SetForce(false)
			.SetLocal(InParameters.Contains(TEXT("--local")));

		FLoreRepositoryFlushArgs Args{};

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreRepositoryFlush(Globals, Args, Callback);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}
	}

	if (IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("Lore.Library.StoreKeepAliveSeconds")); ensure(CVar))
	{
		const float Seconds = CVar->GetFloat();
		if (Seconds > 0.f)
		{
			FPlatformProcess::Sleep(Seconds + 0.5f);
		}
	}

	return true;
}

bool RunRepositoryMinimalState(
	const FString& InRepositoryRoot,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	using namespace Helpers;

	TArray<FString> DummyMessages;
	TArray<FString> DummyWarnings;
	TArray<FString> DummyErrors;

	bool bSyncPoint = false;

	// We want to request the sync point only when on a personal branch.
	// Be careful here though to overly rely on cached values as the user could have used the CLI or Desktop Client to perform operations.

	FLoreSourceControlBranchPtr Branch;
	if (RunBranchInfoImpl(InRepositoryRoot, FString(), /*bLocalView=*/true, /*bRemoteView=*/false, DummyMessages, DummyWarnings, DummyErrors, Branch) ||
		RunBranchInfoImpl(InRepositoryRoot, FString(), /*bLocalView=*/false, /*bRemoteView=*/true, DummyMessages, DummyWarnings, DummyErrors, Branch))
	{
		bSyncPoint = (Branch->Category == ID_BranchCategory_Personal);
	}

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		FRepositoryStatusRevisionCache RevisionCache;

		const auto Handler = [&RevisionCache](FLoreEventView Event, uint64 UserContext)
		{
			if (FLoreRepositoryStatusRevisionEventDataView RepositoryEvent = Event.AsRepositoryStatusRevision())
			{
				RevisionCache.Capture(RepositoryEvent);
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());
		Globals
			.SetForce(false)
			.SetLocal(InParameters.Contains(TEXT("--local")));

		FLoreRepositoryStatusArgs Args{};
		Args
			.SetStaged(false)
			.SetScan(false)
			.SetRevisionOnly(true)
			.SetSyncPoint(bSyncPoint);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreRepositoryStatus(Globals, Args, Callback);

		RevisionCache.Apply(InRepositoryRoot);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}
	}

	return true;
}

bool RunRepositoryInfo(
	const FString& InRepositoryRoot,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		FString RepositoryId;
		FString DefaultBranchId;
		FString DefaultBranchName;

		const auto Handler = [&RepositoryId, &DefaultBranchId, &DefaultBranchName](FLoreEventView Event, uint64 UserContext)
		{
			if (FLoreRepositoryDataEventDataView RepositoryEvent = Event.AsRepositoryData())
			{
				RepositoryId = RepositoryEvent.GetId().ToString();
				DefaultBranchId = RepositoryEvent.GetDefaultBranch().ToString();
				DefaultBranchName = RepositoryEvent.GetDefaultBranchName().ToString();
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());
		Globals
			.SetForce(false)
			.SetLocal(InParameters.Contains(TEXT("--local")));

		FLoreRepositoryInfoArgs Args{};

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreRepositoryInfo(Globals, Args, Callback);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}

		LoreSourceControlCached::Lock.Lock();
		{
			LoreSourceControlCached::LocalRepositoryId.Emplace(InRepositoryRoot, RepositoryId);
			LoreSourceControlCached::DefaultBranchId.Emplace(InRepositoryRoot, DefaultBranchId);
			LoreSourceControlCached::DefaultBranchName.Emplace(InRepositoryRoot, DefaultBranchName);
		}
		LoreSourceControlCached::Lock.Unlock();
	}

	return true;
}

bool RunRepositoryStatus(
	const FString& InRepositoryRoot,
	const TArray<FString>& InParameters,
	const TArray<FString>& InFiles,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TArray<FLoreSourceControlState>& OutStates)
{
	using namespace Helpers;

	const bool bSkipLockStatus = InParameters.Contains(TEXT("--skip-lock-status"));
	const bool bSkipHeadStatus = InParameters.Contains(TEXT("--skip-head-status"));
	const bool bConstrained = InParameters.Contains(TEXT("--constrained"));

	const bool bDoFileStatus = InFiles.Num() > 0;
	const bool bDoLockStatus = InFiles.Num() > 0 && !bSkipLockStatus && bConstrained;
	const bool bDoHeadStatus = InFiles.Num() > 0 && !bSkipHeadStatus && bConstrained;

	const FDateTime DateTimeNow = FDateTime::Now();

	TMap<FString, FLoreSourceControlState> FileStates;
	TArray<FLoreSourceControlLock>         LockStates;
	TSet<FString>                          HeadStates;

	TArray<FString> FileMessages, FileWarnings, FileErrors;
	TArray<FString> LockMessages, LockWarnings, LockErrors;
	TArray<FString> HeadMessages, HeadWarnings, HeadErrors;

	TArray<UE::Tasks::TTask<bool>> Tasks;

	UE::Tasks::TTask<bool> FileTask;
	if (bDoFileStatus)
	{
		FileTask = UE::Tasks::Launch(
			UE_SOURCE_LOCATION,
			[&InRepositoryRoot, &InParameters, &InFiles, &FileMessages, &FileWarnings, &FileErrors, &FileStates]()
			{
				return LoreSourceControlHelpers::RunFileStatus(InRepositoryRoot, InParameters, InFiles, FileMessages, FileWarnings, FileErrors, FileStates);
			},
			LowLevelTasks::ETaskPriority::Normal
		);
		Tasks.Add(FileTask);
	}

	UE::Tasks::TTask<bool> LockTask;
	if (bDoLockStatus)
	{
		const FString LocalBranchId = LoreSourceControlCached::GetLocalBranchId(InRepositoryRoot);
		LockTask = UE::Tasks::Launch(
			UE_SOURCE_LOCATION,
			[&InRepositoryRoot, LocalBranchId, &InFiles, &LockMessages, &LockWarnings, &LockErrors, &LockStates]()
			{
				return LoreSourceControlHelpers::RunLockStatus(InRepositoryRoot, LocalBranchId, InFiles, LockMessages, LockWarnings, LockErrors, LockStates);
			},
			LowLevelTasks::ETaskPriority::Normal
		);
		Tasks.Add(LockTask);
	}

	UE::Tasks::TTask<bool> HeadTask;
	if (bDoHeadStatus)
	{
		HeadTask = UE::Tasks::Launch(
			UE_SOURCE_LOCATION,
			[&InRepositoryRoot, &InFiles, &HeadMessages, &HeadWarnings, &HeadErrors, &HeadStates]()
			{
				return LoreSourceControlHelpers::RunHeadStatus(InRepositoryRoot, InFiles, HeadMessages, HeadWarnings, HeadErrors, HeadStates);
			},
			LowLevelTasks::ETaskPriority::Normal
		);
		Tasks.Add(HeadTask);
	}

	UE::Tasks::Wait(Tasks);

	bool bHasFileStatus = false;
	if (bDoFileStatus)
	{
		bHasFileStatus = FileTask.GetResult();

		OutMessages.Append(MoveTemp(FileMessages));
		OutWarnings.Append(MoveTemp(FileWarnings));
		OutErrors.Append(MoveTemp(FileErrors));
	}

	bool bHasLockStatus = false;
	if (bDoLockStatus)
	{
		bHasLockStatus = LockTask.GetResult();

		OutMessages.Append(MoveTemp(LockMessages));
		OutWarnings.Append(MoveTemp(LockWarnings));
		OutErrors.Append(MoveTemp(LockErrors));
	}

	bool bHasHeadStatus = false;
	if (bDoHeadStatus)
	{
		bHasHeadStatus = HeadTask.GetResult();

		OutMessages.Append(MoveTemp(HeadMessages));
		OutWarnings.Append(MoveTemp(HeadWarnings));
		OutErrors.Append(MoveTemp(HeadErrors));
	}

	if (bDoFileStatus && !bHasFileStatus)
	{
		return false;
	}

	OutStates.Empty();
	OutStates.Reserve(FMath::Max(FileStates.Num(), InFiles.Num()));

	if (bConstrained)
	{
		// Report back everything LoreLib provided which was also requested.
		for (const FString& AbsolutePath : InFiles)
		{
			if (FLoreSourceControlState* State = FileStates.Find(AbsolutePath))
			{
				OutStates.Emplace(*State);
			}
		}
	}
	else
	{
		// Report back everything LoreLib provided.
		FileStates.GenerateValueArray(OutStates);
	}

	// Report back default information for everything requested but for which LoreLib didn't provide details for.
	for (const FString& File : InFiles)
	{
		if (!FileStates.Contains(File))
		{
			const FFileStatData StatData = IFileManager::Get().GetStatData(*File);

			const bool bFileExists = StatData.bIsValid && !StatData.bIsDirectory;
			const bool bDirectoryExists = StatData.bIsValid && StatData.bIsDirectory;

			if (bFileExists)
			{
				if (FPathViews::IsParentPathOf(InRepositoryRoot, File))
				{
					// Report 'unchanged' for files that exist in repository folder.
					OutStates.Emplace(ToUnchangedState(File, DateTimeNow));
				}
				else
				{
					// Report 'unknown' for files outside repository folder.
					OutStates.Emplace(ToUnknownState(File, DateTimeNow));
				}
			}
			else if (bDirectoryExists)
			{
				// Nothing to report back for directories.
			}
			else
			{
				// Report 'unknown' for files that don't exist.
				// They're not deleted or LoreLib would have told us that.
				OutStates.Emplace(ToUnknownState(File, DateTimeNow));
			}
		}
	}

	if (!bConstrained)
	{
		// Without constrained, the reported files are only known after the file status.
		TArray<FString> Files;
		Helpers::ToFilenames(OutStates, Files);

		if (!bSkipLockStatus)
		{
			const FString LocalBranchId = LoreSourceControlCached::GetLocalBranchId(InRepositoryRoot);
			bHasLockStatus = LoreSourceControlHelpers::RunLockStatus(InRepositoryRoot, LocalBranchId, Files, OutMessages, OutWarnings, OutErrors, LockStates);
		}

		if (!bSkipHeadStatus)
		{
			bHasHeadStatus = LoreSourceControlHelpers::RunHeadStatus(InRepositoryRoot, Files, OutMessages, OutWarnings, OutErrors, HeadStates);
		}
	}

	if (bHasLockStatus)
	{
		LoreSourceControlHelpers::CacheLockState(InRepositoryRoot, LockStates, OutStates);
	}
	if (bHasHeadStatus)
	{
		for (FLoreSourceControlState& State : OutStates)
		{
			State.bAtHead = !HeadStates.Contains(State.GetFilename());
		}
	}

	for (FLoreSourceControlState& State : OutStates)
	{
		// Differentiate between states with and without lock / head status.
		State.bHasLockStatus = bHasLockStatus;
		State.bHasHeadStatus = bHasHeadStatus;

		// Differentiate between Merge / AutoMerge by seeing if the conflict files still exist on disk.
		if (State.ConflictState == ELoreConflictState::Resolved && State.ResolveState == ELoreResolveState::Merge)
		{
			const FString& Filename = State.GetFilename();
			const FString BaseFileLore = Filename + TEXT("~base");
			const FString MineFileLore = Filename + TEXT("~mine");
			const FString TheirsFileLore = Filename + TEXT("~theirs");

			// TODO: When flag_conflict_automerged returns correct information for repository_status, remove the I/O done here.
			if (!FPaths::FileExists(BaseFileLore) && !FPaths::FileExists(MineFileLore) && !FPaths::FileExists(TheirsFileLore))
			{
				State.ResolveState = ELoreResolveState::AutoMerge;
			}
		}
	}

	return true;
}

bool RunRepositoryFileStatus(
	const FString& InRepositoryRoot,
	const TArray<FString>& InParameters,
	const TArray<FString>& InFiles,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TArray<FLoreSourceControlState>& OutStates)
{
	TArray<FString> Parameters = InParameters;
	Parameters.Add(TEXT("--constrained"));

	return RunRepositoryStatus(InRepositoryRoot, Parameters, InFiles, OutMessages, OutWarnings, OutErrors, OutStates);
}

bool RunRepositoryStatusLite(
	const FString& InRepositoryRoot,
	const TArray<FString>& InFiles,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles,
	TSet<FString>& OutDirectories)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__), InFiles.Num());

		FRepositoryStatusRevisionCache RevisionCache;

		const auto Handler = [&InRepositoryRoot, &OutFiles, &OutDirectories, &RevisionCache](FLoreEventView Event, uint64 UserContext)
		{
			if (FLoreRepositoryStatusRevisionEventDataView RevisionEvent = Event.AsRepositoryStatusRevision())
			{
				RevisionCache.Capture(RevisionEvent);
			}
			else if (FLoreRepositoryStatusFileEventDataView RepositoryEvent = Event.AsRepositoryStatusFile())
			{
				FString AbsolutePath = ToPath(InRepositoryRoot, RepositoryEvent.GetPath());

				const bool bIsFile = (RepositoryEvent.GetType() == LORE_NODE_TYPE_FILE);
				if (bIsFile)
				{
					OutFiles.Emplace(AbsolutePath);
				}

				const bool bIsDirectory = (RepositoryEvent.GetType() == LORE_NODE_TYPE_DIRECTORY);
				if (bIsDirectory)
				{
					OutDirectories.Emplace(AbsolutePath);
				}
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreRepositoryStatusArgs Args{};
		Args
			.SetStaged(true)
			.SetScan(true)
			.SetSyncPoint(LoreSourceControlCached::GetBranchCategory(InRepositoryRoot) == ID_BranchCategory_Personal)
			.SetPaths(InFiles);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreRepositoryStatus(Globals, Args, Callback);

		RevisionCache.Apply(InRepositoryRoot);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}

		{
			UpdateUnsavedChangesCache(InRepositoryRoot, InFiles, OutFiles);
		}
		if (OutDirectories.Num() > 0)
		{
			UpdateDirectoryChangesCache(InRepositoryRoot, OutDirectories, OutDirectories);
		}
	}

	return true;
}

bool RunRepositoryStatusLite(
	const FString& InRepositoryRoot,
	const TArray<FString>& InFiles,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	TSet<FString> DummyDirectories;
	return RunRepositoryStatusLite(InRepositoryRoot, InFiles, OutMessages, OutWarnings, OutErrors, OutFiles, DummyDirectories);
}

bool RunRepositoryStatusLite(
	const FString& InRepositoryRoot,
	const TArray<FString>& InFiles,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	TSet<FString> DummyFiles;
	return RunRepositoryStatusLite(InRepositoryRoot, InFiles, OutMessages, OutWarnings, OutErrors, DummyFiles);
}

bool RunRepositoryStatusRemote(
	const FString& InRepositoryRoot,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	bool& bOutRemoteAvailable,
	bool& bOutRemoteAuthorized)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		FRepositoryStatusRevisionCache RevisionCache;

		const auto Handler = [&bOutRemoteAvailable, &bOutRemoteAuthorized, &RevisionCache](FLoreEventView Event, uint64 UserContext)
		{
			if (FLoreRepositoryStatusRevisionEventDataView RepositoryEvent = Event.AsRepositoryStatusRevision())
			{
				bOutRemoteAvailable = RepositoryEvent.IsRemoteAvailable();
				bOutRemoteAuthorized = RepositoryEvent.IsRemoteAuthorized();

				RevisionCache.Capture(RepositoryEvent);
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());
		Globals.SetRemote(true);

		FLoreRepositoryStatusArgs Args{};
		Args
			.SetStaged(false)
			.SetScan(false)
			.SetRevisionOnly(true)
			.SetSyncPoint(LoreSourceControlCached::GetBranchCategory(InRepositoryRoot) == ID_BranchCategory_Personal);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreRepositoryStatus(Globals, Args, Callback);

		RevisionCache.Apply(InRepositoryRoot);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}
	}

	return true;
}

bool RunRepositoryStatusStaged(
	const FString& InRepositoryRoot,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	TSet<FString> DummyFiles;
	return RunRepositoryStatusStaged(InRepositoryRoot, OutMessages, OutWarnings, OutErrors, DummyFiles);
}

bool RunRepositoryStatusStaged(
	const FString& InRepositoryRoot,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	TSet<FString> DummyDirectories;
	return RunRepositoryStatusStaged(InRepositoryRoot, OutMessages, OutWarnings, OutErrors, OutFiles, DummyDirectories);
}

bool RunRepositoryStatusStaged(
	const FString& InRepositoryRoot,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles,
	TSet<FString>& OutDirectories)
{
	using namespace Helpers;

	TSet<FString> DirectoriesDeleted;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		FRepositoryStatusRevisionCache RevisionCache;

		const auto Handler = [&InRepositoryRoot, &OutFiles, &OutDirectories, &DirectoriesDeleted, &RevisionCache](FLoreEventView Event, uint64 UserContext)
		{
			if (FLoreRepositoryStatusRevisionEventDataView RevisionEvent = Event.AsRepositoryStatusRevision())
			{
				RevisionCache.Capture(RevisionEvent);
			}
			else if (FLoreRepositoryStatusFileEventDataView RepositoryEvent = Event.AsRepositoryStatusFile())
			{
				const bool bIsStaged = RepositoryEvent.IsStaged() || RepositoryEvent.IsMerged() || RepositoryEvent.IsConflict();
				if (bIsStaged)
				{
					const FString AbsolutePath = ToPath(InRepositoryRoot, RepositoryEvent.GetPath());

					const bool bIsFile = (RepositoryEvent.GetType() == LORE_NODE_TYPE_FILE);
					if (bIsFile)
					{
						OutFiles.Emplace(AbsolutePath);
					}

					const bool bIsDirectory = (RepositoryEvent.GetType() == LORE_NODE_TYPE_DIRECTORY);
					const bool bIsDelete = (RepositoryEvent.GetAction() == LORE_FILE_ACTION_DELETE);
					if (bIsDirectory)
					{
						OutDirectories.Emplace(AbsolutePath);
					}
					if (bIsDirectory && bIsDelete)
					{
						DirectoriesDeleted.Emplace(AbsolutePath);
					}
				}
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreRepositoryStatusArgs Args{};
		Args
			.SetStaged(true)
			.SetScan(false)
			.SetSyncPoint(LoreSourceControlCached::GetBranchCategory(InRepositoryRoot) == ID_BranchCategory_Personal);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreRepositoryStatus(Globals, Args, Callback);

		RevisionCache.Apply(InRepositoryRoot);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}

		if (OutDirectories.Num() > 0)
		{
			UpdateDirectoryChangesCache(InRepositoryRoot, OutDirectories, OutDirectories);
		}
	}

	// Lore reports a staged deleted directory as one entry; report the files it held as well.
	if (DirectoriesDeleted.Num() > 0)
	{
		const FString CurrentRevisionId = LoreSourceControlCached::GetCurrentRevisionId(InRepositoryRoot);

		if (!RunRevisionTreeWalk(InRepositoryRoot, CurrentRevisionId, DirectoriesDeleted.Array(), TArray<FString>{ TEXT("--local") }, OutMessages, OutWarnings, OutErrors, OutFiles))
		{
			return false;
		}
	}

	if (OutFiles.Num() > 0)
	{
		UpdateUnsavedChangesCache(InRepositoryRoot, OutFiles, OutFiles);
	}

	return true;
}

bool RunRevisionCommit(
	const FString& InRepositoryRoot,
	const FString& InMessage,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	FString DummyCreatedRevisionId;
	return RunRevisionCommit(InRepositoryRoot, InMessage, InParameters, OutMessages, OutWarnings, OutErrors, OutFiles, DummyCreatedRevisionId);
}

bool RunRevisionCommit(
	const FString& InRepositoryRoot,
	const FString& InMessage,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles,
	FString& OutCreatedRevisionId)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		// Commit the staged files.
		FString RepositoryId = LoreSourceControlCached::GetLocalRepositoryId(InRepositoryRoot);
		FString BranchId;
		uint64 CreatedRevisionNumber = 0;

		FBranchProgress Progress;

		const auto Handler = [&RepositoryId, &BranchId, &OutCreatedRevisionId, &CreatedRevisionNumber, &Progress](FLoreEventView Event, uint64 UserContext)
		{
			Progress.Handle(Event);

			if (FLoreRevisionCommitRevisionEventDataView CommitEvent = Event.AsRevisionCommitRevision())
			{
				// Links and layers commit too, and a layer's revision comes after the repository's, under the same branch id
				if (RepositoryId.IsEmpty() || CommitEvent.GetRepository().ToString() == RepositoryId)
				{
					BranchId = CommitEvent.GetBranch().ToString();

					OutCreatedRevisionId = CommitEvent.GetRevision().ToString();
					CreatedRevisionNumber = CommitEvent.GetRevisionNumber();
				}
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());
		Globals
			.SetForce(InParameters.Contains(TEXT("--force")))
			.SetLocal(InParameters.Contains(TEXT("--local")));

		FLoreRevisionCommitArgs Args{};
		Args.SetMessage(InMessage);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreRevisionCommit(Globals, Args, Callback);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}

		// A commit of only layers creates no revision of the repository itself
		if (!OutCreatedRevisionId.IsEmpty())
		{
			LoreSourceControlCached::Lock.Lock();
			{
				LoreSourceControlCached::CurrentRevisionId.Emplace(InRepositoryRoot, OutCreatedRevisionId);
				LoreSourceControlCached::StagedRevisionId.Emplace(InRepositoryRoot, FString());
				LoreSourceControlCached::MergedRevisionId.Emplace(InRepositoryRoot, FString());
			}
			LoreSourceControlCached::Lock.Unlock();

			UpdateGuidCache({ OutCreatedRevisionId }, { CreatedRevisionNumber });
			UpdateBranchCache(InRepositoryRoot, BranchId, OutCreatedRevisionId, FString());
		}
	}

	RunRepositoryMinimalState(InRepositoryRoot, TArray<FString>(), OutMessages, OutWarnings, OutErrors); // Updating local ahead / remote ahead.
	return true;
}

bool RunRevisionInfo(
	const FString& InRepositoryRoot,
	const FString& InRevision,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	FLoreSourceControlSnapshotPtr& OutRevision)
{
	using namespace Helpers;

	const bool bLocal = InParameters.Contains(TEXT("--local"));
	const bool bRemote = InParameters.Contains(TEXT("--remote"));

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		FLoreSourceControlSnapshot Revision;

		const auto Handler = [&Revision](FLoreEventView Event, uint64 UserContext)
		{
			if (FLoreRevisionInfoEventDataView InfoEvent = Event.AsRevisionInfo())
			{
				InitSnapshot(Revision, InfoEvent.GetRevision(), InfoEvent.GetRevisionNumber(), InfoEvent.GetParentFirst(), InfoEvent.GetParentOther());
			}
			else if (FLoreMetadataEventDataView MetadataEvent = Event.AsMetadata())
			{
				ApplyMetadata(Revision, MetadataEvent);
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());
		Globals
			.SetLocal(bLocal)
			.SetRemote(bRemote);

		FLoreRevisionInfoArgs Args{};
		Args
			.SetRevision(InRevision)
			.SetDelta(false)
			.SetMetadata(false);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreRevisionInfo(Globals, Args, Callback);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}

		OutRevision = MakeShared<FLoreSourceControlSnapshot>(MoveTemp(Revision));
	}

	Helpers::ResolveUserIds(InRepositoryRoot, OutRevision);

	UpdateGuidCache({ OutRevision.ToSharedRef() });
	UpdateRevisionCache(InRepositoryRoot, { OutRevision.ToSharedRef() });

	return true;
}

bool RunRevisionInfo(
	const FString& InRepositoryRoot,
	const FString& InRevision,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	FLoreSourceControlSnapshotPtr DummyRevision;
	return RunRevisionInfo(InRepositoryRoot, InRevision, InParameters, OutMessages, OutWarnings, OutErrors, DummyRevision);
}

bool RunRevisionInfoDelta(
	const FString& InRepositoryRoot,
	const FString& InRevision,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TArray<FLoreSourceControlAssetRef>& OutAssets)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		TArray<FLoreSourceControlAssetRef> Assets;
		bool bInFile = false;

		const auto Handler = [&Assets, &bInFile](FLoreEventView Event, uint64 UserContext)
		{
			if (FLoreRevisionInfoDeltaEventDataView DeltaEvent = Event.AsRevisionInfoDelta())
			{
				bInFile = DeltaEvent.IsFile();

				if (bInFile)
				{
					Assets.Emplace(ToAsset(DeltaEvent));
				}
			}
			else if (FLoreMetadataEventDataView MetadataEvent = Event.AsMetadata())
			{
				if (bInFile)
				{
					const FString Key = MetadataEvent.GetKey().ToString();
					if (Key == ID_Metadata_AssetName)
					{
						Assets.Last()->AssetName = MetadataEvent.GetValue().GetString().ToString();
					}
					else if (Key == ID_Metadata_AssetClass)
					{
						Assets.Last()->AssetClass = MetadataEvent.GetValue().GetString().ToString();
					}
				}
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreRevisionInfoArgs Args{};
		Args
			.SetRevision(InRevision)
			.SetDelta(true)
			.SetMetadata(InParameters.Contains(TEXT("--metadata")));

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreRevisionInfo(Globals, Args, Callback);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}

		Swap(OutAssets, Assets);
	}

	return true;
}

bool RunRevisionDiff(
	const FString& InRepositoryRoot,
	const FString& InSourceRevision,
	const FString& InTargetRevision,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TArray<FString>& OutFiles,
	TArray<FString>& OutActions)
{
	TArray<FString> DummyFilesFrom;
	return RunRevisionDiff(InRepositoryRoot, InSourceRevision, InTargetRevision, InParameters, TArray<FString>(), OutMessages, OutWarnings, OutErrors, OutFiles, DummyFilesFrom, OutActions);
}

bool RunRevisionDiff(
	const FString& InRepositoryRoot,
	const FString& InSourceRevision,
	const FString& InTargetRevision,
	const TArray<FString>& InParameters,
	const TArray<FString>& InFiles,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TArray<FString>& OutFiles,
	TArray<FString>& OutFilesFrom,
	TArray<FString>& OutActions)
{
	using namespace Helpers;

	TArray<FString> RepositoryFiles;
	ToRepositoryFilenames(InRepositoryRoot, InFiles, RepositoryFiles);

	if (RepositoryFiles.Num() > 0 || InFiles.Num() == 0)
	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		const bool bRaw = InParameters.Contains(TEXT("--raw"));

		const auto Handler = [&InRepositoryRoot, &OutFiles, &OutFilesFrom, &OutActions, bRaw](FLoreEventView Event, uint64 UserContext)
		{
			if (FLoreRevisionDiffFileEventDataView DiffEvent = Event.AsRevisionDiffFile())
			{
				// LoreLib will report identical files with different file-id's as modified.
				// Filter these out when doing a raw file hash based compare.
				const bool bIgnore = bRaw && DiffEvent.GetOldAddress().GetHash() == DiffEvent.GetNewAddress().GetHash();
				if (bIgnore)
				{
					return;
				}

				const FString RelativePath = DiffEvent.GetPath().ToString();
				const FString AbsolutePath = FPaths::Combine(InRepositoryRoot, RelativePath);
				const FString RelativePathFrom = DiffEvent.GetFromPath().ToString();
				const FString AbsolutePathFrom = RelativePathFrom.IsEmpty() ? FString() : FPaths::Combine(InRepositoryRoot, RelativePathFrom);

				// A deleted entry has no target side, so its kind comes from the source side.
				const bool bIsFile = DiffEvent.GetAction() == LORE_FILE_ACTION_DELETE ? DiffEvent.IsOldFile() : DiffEvent.IsNewFile();
				if (bIsFile)
				{
					OutFiles.Emplace(AbsolutePath);
					OutFilesFrom.Emplace(AbsolutePathFrom);
					OutActions.Emplace(ToString(DiffEvent.GetAction()));
				}
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreRevisionDiffArgs Args{};
		Args
			.SetRevisionSource(InSourceRevision)
			.SetRevisionTarget(InTargetRevision)
			.SetPaths(RepositoryFiles);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreRevisionDiff(Globals, Args, Callback);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}
	}

	return true;
}

bool RunRevisionHistory(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	const uint32 InLength,
	const uint64 InDate,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	TArray<FLoreSourceControlSnapshotRef> DummyRevisions;
	return RunRevisionHistory(InRepositoryRoot, InBranch, FString(), InLength, InDate, InParameters, OutMessages, OutWarnings, OutErrors, DummyRevisions);
}

bool RunRevisionHistory(
	const FString& InRepositoryRoot,
	const FString& InBranch,
	const FString& InRevision,
	const uint32 InLength,
	const uint64 InDate,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TArray<FLoreSourceControlSnapshotRef>& OutRevisions)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		const auto Handler = [&OutRevisions](FLoreEventView Event, uint64 UserContext)
		{
			if (FLoreRevisionHistoryEntryEventDataView EntryEvent = Event.AsRevisionHistoryEntry())
			{
				FLoreSourceControlSnapshotPtr Revision = MakeShared<FLoreSourceControlSnapshot>();
				InitSnapshot(*Revision, EntryEvent.GetRevision(), EntryEvent.GetRevisionNumber(), EntryEvent.GetParentFirst(), EntryEvent.GetParentOther());

				OutRevisions.Emplace(Revision.ToSharedRef());
			}
			else if (FLoreMetadataEventDataView MetadataEvent = Event.AsMetadata())
			{
				ApplyMetadata(*OutRevisions.Last(), MetadataEvent);
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());
		Globals
			.SetLocal(InParameters.Contains(TEXT("--local")))
			.SetRemote(InParameters.Contains(TEXT("--remote")));

		FLoreRevisionHistoryArgs Args{};
		Args
			.SetBranch(InBranch)
			.SetRevision(InRevision)
			.SetLength(InLength)
			.SetDate(InDate);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreRevisionHistory(Globals, Args, Callback);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}
	}

	Helpers::ResolveUserIds(InRepositoryRoot, OutRevisions);

	UpdateGuidCache(OutRevisions);
	UpdateRevisionCache(InRepositoryRoot, OutRevisions);

	return true;
}

bool RunRevisionMetadataGet(
	const FString& InRepositoryRoot,
	const FString& InRevision,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TArray<FString>& OutKeys,
	TArray<FString>& OutValues)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		TArray<FString> Keys;
		TArray<FString> Values;

		const auto Handler = [&Keys, &Values](FLoreEventView Event, uint64 UserContext)
		{
			if (FLoreMetadataEventDataView MetadataEvent = Event.AsMetadata())
			{
				Keys.Emplace(MetadataEvent.GetKey().ToString());
				Values.Emplace(ToString(MetadataEvent.GetValue()));
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreRevisionMetadataListArgs Args{};
		Args.SetRevision(InRevision);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreRevisionMetadataList(Globals, Args, Callback);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}

		Swap(OutKeys, Keys);
		Swap(OutValues, Values);
	}

	return true;
}

bool RunRevisionMetadataGet(
	const FString& InRepositoryRoot,
	const FString& InRevision,
	const FString& InKey,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	FString& OutValue)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		FString FoundKey;
		FString FoundValue;

		const auto Handler = [&FoundKey, &FoundValue](FLoreEventView Event, uint64 UserContext)
		{
			if (FLoreMetadataEventDataView MetadataEvent = Event.AsMetadata())
			{
				FoundKey = MetadataEvent.GetKey().ToString();
				FoundValue = ToString(MetadataEvent.GetValue());
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreRevisionMetadataGetArgs Args{};
		Args
			.SetRevision(InRevision)
			.SetKey(InKey);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreRevisionMetadataGet(Globals, Args, Callback);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}
		if (FoundKey.IsEmpty())
		{
			return false; // Not found.
		}

		Swap(OutValue, FoundValue);
	}

	return true;
}

bool RunRevisionMetadataSet(
	const FString& InRepositoryRoot,
	const TArray<FString>& InParameters,
	const TArray<FString>& InKeys,
	const TArray<FString>& InValues,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		check(InKeys.Num() == InValues.Num());

		TArray<lore_metadata_type_t> Formats;
		Formats.Init(LORE_METADATA_TYPE_STRING, InKeys.Num());

		const auto Handler = [](FLoreEventView Event, uint64 UserContext)
		{
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreRevisionMetadataSetArgs Args{};
		Args
			.SetKeys(InKeys)
			.SetValues(InValues)
			.SetFormats(Formats);

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreRevisionMetadataSet(Globals, Args, Callback);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}
	}

 	return true;
}

bool RunRevisionRestoreImpl(
	const FString& InRepositoryRoot,
	const FString& InMessage,
	const bool bInForce,
	const bool bInPreview,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	using namespace Helpers;

	FBranchProgress Progress;

	const auto Handler = [&InRepositoryRoot, &OutFiles, &Progress](FLoreEventView Event, uint64 UserContext)
	{
		Progress.Handle(Event);

		if (FLoreRevisionRestoreFileEventDataView RestoreEvent = Event.AsRevisionRestoreFile())
		{
			if (RestoreEvent.IsFile())
			{
				const FString AbsolutePath = ToPath(InRepositoryRoot, RestoreEvent.GetPath());

				OutFiles.Emplace(AbsolutePath);
			}
		}
	};

	FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, FScopedCall::CorrelationId());
	Globals
		.SetForce(bInForce)
		.SetDryRun(bInPreview);

	FLoreRevisionRestoreArgs Args{};
	Args.SetMessage(InMessage);

	FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

	FLoreResult Result = LoreCore::LoreRevisionRestore(Globals, Args, Callback);

	OutMessages.Append(MoveTemp(Result.Messages));
	OutWarnings.Append(MoveTemp(Result.Warnings));
	OutErrors.Append(MoveTemp(Result.Errors));

	if (!Result.IsSuccess())
	{
		return false;
	}

	return true;
}

bool RunRevisionRestore(
	const FString& InRepositoryRoot,
	const FString& InMessage,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		const bool bForce = InParameters.Contains(TEXT("--force"));
		const bool bPreview = false;
		if (!RunRevisionRestoreImpl(InRepositoryRoot, InMessage, bForce, bPreview, OutMessages, OutWarnings, OutErrors, OutFiles))
		{
			return false;
		}
	}

	LoreSourceControlHelpers::RunChangeStatus(InRepositoryRoot, OutMessages, OutWarnings, OutErrors);
	return true;
}

bool RunRevisionRestorePreview(
	const FString& InRepositoryRoot,
	const FString& InMessage,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		const bool bForce = InParameters.Contains(TEXT("--force"));
		const bool bPreview = true;
		if (!RunRevisionRestoreImpl(InRepositoryRoot, InMessage, bForce, bPreview, OutMessages, OutWarnings, OutErrors, OutFiles))
		{
			return false;
		}
	}

	return true;
}

bool RunRevisionSynchronize(
	const FString& InRepositoryRoot,
	const FString& InRevision,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	FString DummySyncedRevisionId;
	return RunRevisionSynchronize(InRepositoryRoot, InRevision, InParameters, OutMessages, OutWarnings, OutErrors, OutFiles, DummySyncedRevisionId);
}

bool RunRevisionSynchronize(
	const FString& InRepositoryRoot,
	const FString& InRevision,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles,
	FString& OutSyncedRevisionId)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		FString RevisionId;
		uint64 RevisionNumber = 0;

		FBranchProgress Progress;

		const auto Handler = [&InRepositoryRoot, &OutFiles, &RevisionId, &RevisionNumber, &Progress](FLoreEventView Event, uint64 UserContext)
		{
			Progress.Handle(Event);

			if (FLoreRevisionSyncFileEventDataView FileEvent = Event.AsRevisionSyncFile())
			{
				const FString AbsolutePath = ToPath(InRepositoryRoot, FileEvent.GetPath());

				const bool bIsFileByType = FileEvent.IsFile();
				const bool bIsFileByExtension = !FPathViews::GetExtension(AbsolutePath).IsEmpty();
				if (bIsFileByType || bIsFileByExtension)
				{
					OutFiles.Emplace(AbsolutePath);
				}
			}
			else if (FLoreRevisionSyncRevisionEventDataView RevisionEvent = Event.AsRevisionSyncRevision())
			{
				RevisionId = RevisionEvent.GetRevision().ToString();
				RevisionNumber = RevisionEvent.GetRevisionNumber();
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());
		Globals.SetForce(InParameters.Contains(TEXT("--force")));

		FLoreRevisionSyncArgs Args{};
		Args
			.SetRevision(InRevision)
			.SetReset(InParameters.Contains(TEXT("--reset")));

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreRevisionSync(Globals, Args, Callback);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}

		UpdateGuidCache({ RevisionId }, { RevisionNumber });
		UpdateBranchChangesCache(InRepositoryRoot, TArray<FString>(), TSet<FString>()); // Reset branch changes.
		UpdateUnsavedChangesCache(InRepositoryRoot, TArray<FString>(), TSet<FString>()); // Reset unsaved changes.
		UpdateDirectoryChangesCache(InRepositoryRoot, TArray<FString>(), TSet<FString>()); // Reset directory changes.

		OutSyncedRevisionId = RevisionId;
	}

	LoreSourceControlHelpers::RunChangeStatus(InRepositoryRoot, OutMessages, OutWarnings, OutErrors);
	return true;
}

bool RunRevisionSynchronizePreview(
	const FString& InRepositoryRoot,
	const FString& InRevision,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TArray<FString>& OutFiles,
	TArray<uint64>& OutSizes)
{
	FString DummySyncedRevisionId;
	return RunRevisionSynchronizePreview(InRepositoryRoot, InRevision, InParameters, OutMessages, OutWarnings, OutErrors, OutFiles, OutSizes, DummySyncedRevisionId);
}

bool RunRevisionSynchronizePreview(
	const FString& InRepositoryRoot,
	const FString& InRevision,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TArray<FString>& OutFiles,
	TArray<uint64>& OutSizes,
	FString& OutSyncedRevisionId)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		FString RevisionId;
		uint64 RevisionNumber = 0;
		TArray<FString> Files;
		TArray<uint64> Sizes;

		FBranchProgress Progress;

		const auto Handler = [&InRepositoryRoot, &Files, &Sizes, &RevisionId, &RevisionNumber, &Progress](FLoreEventView Event, uint64 UserContext)
		{
			Progress.Handle(Event);

			if (FLoreRevisionSyncFileEventDataView FileEvent = Event.AsRevisionSyncFile())
			{
				const FString AbsolutePath = ToPath(InRepositoryRoot, FileEvent.GetPath());

				const bool bIsFileByType = FileEvent.IsFile();
				const bool bIsFileByExtension = !FPathViews::GetExtension(AbsolutePath).IsEmpty();
				if (bIsFileByType || bIsFileByExtension)
				{
					Files.Emplace(AbsolutePath);
					Sizes.Emplace(FileEvent.GetSize());
				}
			}
			else if (FLoreRevisionSyncRevisionEventDataView RevisionEvent = Event.AsRevisionSyncRevision())
			{
				RevisionId = RevisionEvent.GetRevision().ToString();
				RevisionNumber = RevisionEvent.GetRevisionNumber();
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());
		Globals
			.SetForce(InParameters.Contains(TEXT("--force")))
			.SetDryRun(true);

		FLoreRevisionSyncArgs Args{};
		Args
			.SetRevision(InRevision)
			.SetReset(InParameters.Contains(TEXT("--reset")));

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreRevisionSync(Globals, Args, Callback);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}

		UpdateGuidCache({ RevisionId }, { RevisionNumber });

		Swap(OutFiles, Files);
		Swap(OutSizes, Sizes);

		OutSyncedRevisionId = RevisionId;
	}

	return true;
}

bool RunRevisionTreeWalk(
	const FString& InRepositoryRoot,
	const FString& InRevision,
	const TArray<FString>& InDirectories,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutAffectedFiles)
{
	using namespace Helpers;

	static constexpr lore_node_id_t InvalidNodeId = 0xFFFFFFFF;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__), InDirectories.Num());

		const FLoreRepositoryId Repository(LoreSourceControlCached::GetLocalRepositoryId(InRepositoryRoot));
		const FLoreHash Revision(InRevision);
		if (Repository.IsZero() || Revision.IsZero())
		{
			OutErrors.Add(FText::Format(LOCTEXT("RevisionTreeWalkUnknown", "Cannot list the files of revision '{0}', the repository or the revision is unknown."), FText::FromString(InRevision)).ToString());
			return false;
		}

		const auto AppendResult = [&OutMessages, &OutWarnings, &OutErrors](FLoreResult& InResult) -> bool
		{
			OutMessages.Append(MoveTemp(InResult.Messages));
			OutWarnings.Append(MoveTemp(InResult.Warnings));
			OutErrors.Append(MoveTemp(InResult.Errors));

			return InResult.IsSuccess();
		};

		// The workspace's own store holds the trees of the revisions it was at; the remote also those below paths its view filter excludes.
		FLoreStore Store;
		{
			const auto Handler = [&Store](FLoreEventView Event, uint64 UserContext)
			{
				if (FLoreStorageOpenedEventDataView OpenedEvent = Event.AsStorageOpened())
				{
					Store = FLoreStore(OpenedEvent.GetHandleId());
				}
			};

			const bool bLocal = InParameters.Contains(TEXT("--local"));
			const bool bRemote = InParameters.Contains(TEXT("--remote"));

			FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());
			Globals
				.SetLocal(bLocal)
				.SetRemote(bRemote);

			// Lore's tree verbs don't honour globals.local yet, so a local walk opens no remote at all.
			FLoreStorageOpenArgs Args{};
			Args
				.SetRepositoryPath(InRepositoryRoot)
				.SetRemoteUrl(bLocal ? FString() : FormatRemoteUrl(InRepositoryRoot, FString()));

			FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

			FLoreResult Result = LoreCore::LoreStorageOpen(Globals, Args, Callback);
			if (!AppendResult(Result) || !Store.IsValid())
			{
				return false;
			}
		}

		ON_SCOPE_EXIT
		{
			const auto Handler = [](FLoreEventView Event, uint64 UserContext)
			{
			};

			const FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

			FLoreStorageCloseArgs Args{};
			Args.SetHandle(Store);

			FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

			FLoreResult Result = LoreCore::LoreStorageClose(Globals, Args, Callback);
			AppendResult(Result);
		};

		// The trees of the repository and of the linked repositories the walk enters.
		struct FTree
		{
			FLoreRepositoryId Repository;
			FLoreHash Revision;
			FLoreRevisionTree Tree;
		};

		TArray<FTree> Trees;

		// Release the trees before the store closes.
		ON_SCOPE_EXIT
		{
			for (const FTree& Loaded : Trees)
			{
				const auto Handler = [](FLoreEventView Event, uint64 UserContext)
				{
				};

				const FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

				FLoreRevisionTreeCloseArgs Args{};
				Args.SetHandle(Loaded.Tree);

				FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

				FLoreResult Result = LoreCore::LoreRevisionTreeClose(Globals, Args, Callback);
				AppendResult(Result);
			}
		};

		const auto GetTree = [&InRepositoryRoot, &Call, &Store, &Trees](const FLoreRepositoryId& InRepository, const FLoreHash& InRevision, FLoreResult& OutResult) -> FLoreRevisionTree
		{
			if (const FTree* Existing = Trees.FindByPredicate([&InRepository, &InRevision](const FTree& Other) { return Other.Repository == InRepository && Other.Revision == InRevision; }))
			{
				return Existing->Tree;
			}

			FLoreRevisionTree Loaded;

			const auto Handler = [&Loaded](FLoreEventView Event, uint64 UserContext)
			{
				if (FLoreRevisionTreeLoadedEventDataView LoadedEvent = Event.AsRevisionTreeLoaded())
				{
					Loaded = FLoreRevisionTree(LoadedEvent.GetHandleId());
				}
			};

			const FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

			FLoreRevisionTreeLoadArgs Args{};
			Args
				.SetStore(Store)
				.SetRepository(InRepository)
				.SetRevisionHash(InRevision);

			FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

			OutResult = LoreCore::LoreRevisionTreeLoad(Globals, Args, Callback);
			if (!OutResult.IsSuccess() || !Loaded.IsValid())
			{
				return FLoreRevisionTree();
			}

			Trees.Add({ InRepository, InRevision, Loaded });
			return Loaded;
		};

		FLoreRevisionTree Tree;
		{
			FLoreResult Result;
			Tree = GetTree(Repository, Revision, Result);
			if (!AppendResult(Result) || !Tree.IsValid())
			{
				return false;
			}
		}

		// Paths in the tree are relative to the repository root.
		FString RootDirectory = InRepositoryRoot;
		if (!RootDirectory.EndsWith(TEXT("/")))
		{
			RootDirectory += TEXT("/");
		}

		// Directory and link nodes left to list, with the tree that holds them and their paths in the repository.
		struct FPending
		{
			FLoreRevisionTree Tree;
			lore_node_id_t NodeId = InvalidNodeId;
			uint32 Kind = LORE_NODE_TYPE_DIRECTORY;
			FString Path;
		};

		TArray<FPending> PendingDirectories;

		for (const FString& Directory : InDirectories)
		{
			// Lore also reports the directories below a deleted one; those are walked with it.
			bool bBelowOther = false;
			for (const FString& Other : InDirectories)
			{
				if (!FPathViews::Equals(Other, Directory) && FPathViews::IsParentPathOf(Other, Directory))
				{
					bBelowOther = true;
					break;
				}
			}

			if (bBelowOther)
			{
				continue;
			}

			FString RelativePath = Directory;
			if (!FPaths::IsUnderDirectory(Directory, InRepositoryRoot) || !FPaths::MakePathRelativeTo(RelativePath, *RootDirectory))
			{
				continue;
			}

			lore_error_code_t ErrorCode = LORE_ERROR_CODE_INTERNAL;
			lore_node_id_t NodeId = InvalidNodeId;
			FLoreRepositoryId NodeRepository;
			FLoreHash NodeRevision;

			const auto Handler = [&ErrorCode, &NodeId, &NodeRepository, &NodeRevision](FLoreEventView Event, uint64 UserContext)
			{
				if (FLoreRevisionTreeResolvePathCompleteEventDataView ResolveEvent = Event.AsRevisionTreeResolvePathComplete())
				{
					ErrorCode = ResolveEvent.GetErrorCode();
					NodeId = ResolveEvent.GetNodeId();
					NodeRepository = ResolveEvent.GetRepository();
					NodeRevision = ResolveEvent.GetRevision();
				}
			};

			const FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

			FLoreRevisionTreeResolvePathArgs Args{};
			Args
				.SetHandle(Tree)
				.SetPath(RelativePath);

			FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

			FLoreResult Result = LoreCore::LoreRevisionTreeResolvePath(Globals, Args, Callback);

			// A path the revision doesn't hold fails the call with invalid arguments; it holds no files then.
			if (ErrorCode == LORE_ERROR_CODE_INVALID_ARGUMENTS) //-V547 Handler sets ErrorCode during LoreRevisionTreeResolvePath.
			{
				continue;
			}

			if (!AppendResult(Result) || ErrorCode != LORE_ERROR_CODE_NONE)
			{
				return false;
			}

			// A path inside a link resolves to a node of the linked repository's tree.
			FLoreResult TreeResult;
			const FLoreRevisionTree NodeTree = GetTree(NodeRepository, NodeRevision, TreeResult);
			if (!NodeTree.IsValid())
			{
				AppendResult(TreeResult);
				return false;
			}

			PendingDirectories.Add({ NodeTree, NodeId, LORE_NODE_TYPE_DIRECTORY, MoveTemp(RelativePath) });
		}

		struct FChild
		{
			lore_node_id_t NodeId = InvalidNodeId;
			uint32 Kind = LORE_NODE_TYPE_DIRECTORY;
			FString Name;
		};

		TArray<FChild> Children;

		while (PendingDirectories.Num() > 0)
		{
			const FPending Pending = PendingDirectories.Pop(EAllowShrinking::No);

			Children.Reset();

			lore_error_code_t ErrorCode = LORE_ERROR_CODE_INTERNAL;
			FLoreRepositoryId ListedRepository;
			FLoreHash ListedRevision;

			const auto Handler = [&Children, &ErrorCode, &ListedRepository, &ListedRevision](FLoreEventView Event, uint64 UserContext)
			{
				if (FLoreRevisionTreeListChildrenBeginEventDataView BeginEvent = Event.AsRevisionTreeListChildrenBegin())
				{
					ErrorCode = BeginEvent.GetErrorCode();
					ListedRepository = BeginEvent.GetRepository();
					ListedRevision = BeginEvent.GetRevision();
				}
				else if (FLoreRevisionTreeChildEventDataView ChildEvent = Event.AsRevisionTreeChild())
				{
					Children.Add({ ChildEvent.GetNodeId(), ChildEvent.GetKind(), ChildEvent.GetName().ToString() });
				}
			};

			const FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

			FLoreRevisionTreeListChildrenArgs Args{};
			Args
				.SetHandle(Pending.Tree)
				.SetParentNodeId(Pending.NodeId);

			FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

			FLoreResult Result = LoreCore::LoreRevisionTreeListChildren(Globals, Args, Callback);
			const bool bListed = Result.IsSuccess() && ErrorCode == LORE_ERROR_CODE_NONE;

			// A link, including one a start path ends at, lists its target, whose nodes only the linked repository's tree holds.
			FLoreResult TreeResult;
			const FLoreRevisionTree ChildTree = bListed ? GetTree(ListedRepository, ListedRevision, TreeResult) : FLoreRevisionTree();

			// A link the walk reaches that the user can't read is left out without an error.
			if (Pending.Kind == LORE_NODE_TYPE_LINK && !ChildTree.IsValid())
			{
				UE_LOGF(LogSourceControl, Verbose, "[%ls] Left out the link '%ls', which can't be read.", *Call.CorrelationId(), *Pending.Path);
				continue;
			}

			if (!AppendResult(Result) || !bListed)
			{
				return false;
			}

			if (!ChildTree.IsValid())
			{
				AppendResult(TreeResult);
				return false;
			}

			for (FChild& Child : Children)
			{
				FString ChildPath = Pending.Path.IsEmpty() ? MoveTemp(Child.Name) : Pending.Path / Child.Name;

				if (Child.Kind == LORE_NODE_TYPE_FILE)
				{
					OutAffectedFiles.Emplace(ToPath(InRepositoryRoot, ChildPath));
				}
				else if (Child.Kind == LORE_NODE_TYPE_DIRECTORY || Child.Kind == LORE_NODE_TYPE_LINK)
				{
					PendingDirectories.Add({ ChildTree, Child.NodeId, Child.Kind, MoveTemp(ChildPath) });
				}
			}
		}
	}

	return true;
}

// Finds the files matching path patterns ('*' and '?' within components) at a revision, including those the view filter excludes.
bool RunRevisionTreeFind(
	const FString& InRepositoryRoot,
	const FString& InRevision,
	const TArray<FString>& InPatterns,
	const TArray<FString>& InParameters,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors,
	TSet<FString>& OutFiles)
{
	using namespace Helpers;

	static constexpr lore_node_id_t RootNodeId = 0;
	static constexpr lore_node_id_t InvalidNodeId = 0xFFFFFFFF;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__), InPatterns.Num());

		const FLoreRepositoryId Repository(LoreSourceControlCached::GetLocalRepositoryId(InRepositoryRoot));
		const FLoreHash Revision(InRevision);
		if (Repository.IsZero() || Revision.IsZero())
		{
			OutErrors.Add(FText::Format(LOCTEXT("RevisionTreeFindUnknown", "Cannot find the files of revision '{0}', the repository or the revision is unknown."), FText::FromString(InRevision)).ToString());
			return false;
		}

		const auto AppendResult = [&OutMessages, &OutWarnings, &OutErrors](FLoreResult& InResult) -> bool
		{
			OutMessages.Append(MoveTemp(InResult.Messages));
			OutWarnings.Append(MoveTemp(InResult.Warnings));
			OutErrors.Append(MoveTemp(InResult.Errors));

			return InResult.IsSuccess();
		};

		// The workspace's own store holds the trees of the revisions it was at; the remote also those below paths its view filter excludes.
		FLoreStore Store;
		{
			const auto Handler = [&Store](FLoreEventView Event, uint64 UserContext)
			{
				if (FLoreStorageOpenedEventDataView OpenedEvent = Event.AsStorageOpened())
				{
					Store = FLoreStore(OpenedEvent.GetHandleId());
				}
			};

			const bool bLocal = InParameters.Contains(TEXT("--local"));
			const bool bRemote = InParameters.Contains(TEXT("--remote"));

			FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());
			Globals
				.SetLocal(bLocal)
				.SetRemote(bRemote);

			// Lore's tree verbs don't honour globals.local yet, so a local find opens no remote at all.
			FLoreStorageOpenArgs Args{};
			Args
				.SetRepositoryPath(InRepositoryRoot)
				.SetRemoteUrl(bLocal ? FString() : FormatRemoteUrl(InRepositoryRoot, FString()));

			FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

			FLoreResult Result = LoreCore::LoreStorageOpen(Globals, Args, Callback);
			if (!AppendResult(Result) || !Store.IsValid())
			{
				return false;
			}
		}

		ON_SCOPE_EXIT
		{
			const auto Handler = [](FLoreEventView Event, uint64 UserContext)
			{
			};

			const FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

			FLoreStorageCloseArgs Args{};
			Args.SetHandle(Store);

			FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

			FLoreResult Result = LoreCore::LoreStorageClose(Globals, Args, Callback);
			AppendResult(Result);
		};

		// The trees of the repository and of the linked repositories the find enters.
		struct FTree
		{
			FLoreRepositoryId Repository;
			FLoreHash Revision;
			FLoreRevisionTree Tree;
		};

		TArray<FTree> Trees;

		// Release the trees before the store closes.
		ON_SCOPE_EXIT
		{
			for (const FTree& Loaded : Trees)
			{
				const auto Handler = [](FLoreEventView Event, uint64 UserContext)
				{
				};

				const FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

				FLoreRevisionTreeCloseArgs Args{};
				Args.SetHandle(Loaded.Tree);

				FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

				FLoreResult Result = LoreCore::LoreRevisionTreeClose(Globals, Args, Callback);
				AppendResult(Result);
			}
		};

		const auto GetTree = [&InRepositoryRoot, &Call, &Store, &Trees](const FLoreRepositoryId& InRepository, const FLoreHash& InRevision, FLoreResult& OutResult) -> FLoreRevisionTree
		{
			if (const FTree* Existing = Trees.FindByPredicate([&InRepository, &InRevision](const FTree& Other) { return Other.Repository == InRepository && Other.Revision == InRevision; }))
			{
				return Existing->Tree;
			}

			FLoreRevisionTree Loaded;

			const auto Handler = [&Loaded](FLoreEventView Event, uint64 UserContext)
			{
				if (FLoreRevisionTreeLoadedEventDataView LoadedEvent = Event.AsRevisionTreeLoaded())
				{
					Loaded = FLoreRevisionTree(LoadedEvent.GetHandleId());
				}
			};

			const FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

			FLoreRevisionTreeLoadArgs Args{};
			Args
				.SetStore(Store)
				.SetRepository(InRepository)
				.SetRevisionHash(InRevision);

			FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

			OutResult = LoreCore::LoreRevisionTreeLoad(Globals, Args, Callback);
			if (!OutResult.IsSuccess() || !Loaded.IsValid())
			{
				return FLoreRevisionTree();
			}

			Trees.Add({ InRepository, InRevision, Loaded });
			return Loaded;
		};

		FLoreRevisionTree Tree;
		{
			FLoreResult Result;
			Tree = GetTree(Repository, Revision, Result);
			if (!AppendResult(Result) || !Tree.IsValid())
			{
				return false;
			}
		}

		// Paths in the tree are relative to the repository root.
		FString RootDirectory = InRepositoryRoot;
		if (!RootDirectory.EndsWith(TEXT("/")))
		{
			RootDirectory += TEXT("/");
		}

		struct FChild
		{
			lore_node_id_t NodeId = InvalidNodeId;
			uint32 Kind = LORE_NODE_TYPE_DIRECTORY;
			FString Name;
		};

		// A directory or link node, with the tree that holds it and its path in the repository.
		struct FMatch
		{
			FLoreRevisionTree Tree;
			lore_node_id_t NodeId = InvalidNodeId;
			uint32 Kind = LORE_NODE_TYPE_DIRECTORY;
			FString Path;
		};

		// The children of a node, with the tree that holds them.
		struct FListing
		{
			FLoreRevisionTree Tree;
			TArray<FChild> Children;
		};

		// Listings by tree and node, as patterns share most of their directories.
		TMap<TPair<uint64, lore_node_id_t>, FListing> Listings;

		const auto ListChildren = [&InRepositoryRoot, &Call, &AppendResult, &GetTree, &Listings](const FMatch& InMatch) -> const FListing*
		{
			const TPair<uint64, lore_node_id_t> Key(InMatch.Tree.GetHandleId(), InMatch.NodeId);
			if (const FListing* Listing = Listings.Find(Key))
			{
				return Listing;
			}

			FListing Listing{ InMatch.Tree };
			lore_error_code_t ErrorCode = LORE_ERROR_CODE_INTERNAL;
			FLoreRepositoryId ListedRepository;
			FLoreHash ListedRevision;

			const auto Handler = [&Listing, &ErrorCode, &ListedRepository, &ListedRevision](FLoreEventView Event, uint64 UserContext)
			{
				if (FLoreRevisionTreeListChildrenBeginEventDataView BeginEvent = Event.AsRevisionTreeListChildrenBegin())
				{
					ErrorCode = BeginEvent.GetErrorCode();
					ListedRepository = BeginEvent.GetRepository();
					ListedRevision = BeginEvent.GetRevision();
				}
				else if (FLoreRevisionTreeChildEventDataView ChildEvent = Event.AsRevisionTreeChild())
				{
					Listing.Children.Add({ ChildEvent.GetNodeId(), ChildEvent.GetKind(), ChildEvent.GetName().ToString() });
				}
			};

			const FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

			FLoreRevisionTreeListChildrenArgs Args{};
			Args
				.SetHandle(InMatch.Tree)
				.SetParentNodeId(InMatch.NodeId);

			FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

			FLoreResult Result = LoreCore::LoreRevisionTreeListChildren(Globals, Args, Callback);
			const bool bListed = Result.IsSuccess() && ErrorCode == LORE_ERROR_CODE_NONE;

			// A link, including one a pattern's resolved folders end at, lists its target, whose nodes only the linked repository's tree holds.
			FLoreResult TreeResult;
			Listing.Tree = bListed ? GetTree(ListedRepository, ListedRevision, TreeResult) : FLoreRevisionTree();

			// A link the find reaches that the user can't read lists nothing, without an error.
			if (InMatch.Kind == LORE_NODE_TYPE_LINK && !Listing.Tree.IsValid())
			{
				UE_LOGF(LogSourceControl, Verbose, "[%ls] Left out the link '%ls', which can't be read.", *Call.CorrelationId(), *InMatch.Path);
				Listing.Children.Reset();
			}
			else if (!AppendResult(Result) || !bListed)
			{
				return nullptr;
			}
			else if (!Listing.Tree.IsValid())
			{
				AppendResult(TreeResult);
				return nullptr;
			}

			return &Listings.Add(Key, MoveTemp(Listing));
		};

		for (const FString& Pattern : InPatterns)
		{
			FString RelativePattern = Pattern;
			if (!FPaths::IsUnderDirectory(Pattern, InRepositoryRoot) || !FPaths::MakePathRelativeTo(RelativePattern, *RootDirectory))
			{
				continue;
			}

			TArray<FString> Components;
			RelativePattern.ParseIntoArray(Components, TEXT("/"));
			if (Components.IsEmpty())
			{
				continue;
			}

			// The directories above the first wildcard resolve at once; the rest match against listings, which tell files from directories.
			int32 NumResolved = Components.IndexOfByPredicate([](const FString& Component) { return Component.Contains(TEXT("*")) || Component.Contains(TEXT("?")); });
			if (NumResolved == INDEX_NONE)
			{
				NumResolved = Components.Num() - 1;
			}

			FString ResolvedPath = FString::Join(MakeArrayView(Components.GetData(), NumResolved), TEXT("/"));
			lore_node_id_t ResolvedNodeId = RootNodeId;
			FLoreRevisionTree ResolvedTree = Tree;
			if (!ResolvedPath.IsEmpty())
			{
				lore_error_code_t ErrorCode = LORE_ERROR_CODE_INTERNAL;
				FLoreRepositoryId ResolvedRepository;
				FLoreHash ResolvedRevision;

				const auto Handler = [&ErrorCode, &ResolvedNodeId, &ResolvedRepository, &ResolvedRevision](FLoreEventView Event, uint64 UserContext)
				{
					if (FLoreRevisionTreeResolvePathCompleteEventDataView ResolveEvent = Event.AsRevisionTreeResolvePathComplete())
					{
						ErrorCode = ResolveEvent.GetErrorCode();
						ResolvedNodeId = ResolveEvent.GetNodeId();
						ResolvedRepository = ResolveEvent.GetRepository();
						ResolvedRevision = ResolveEvent.GetRevision();
					}
				};

				const FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

				FLoreRevisionTreeResolvePathArgs Args{};
				Args
					.SetHandle(Tree)
					.SetPath(ResolvedPath);

				FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

				FLoreResult Result = LoreCore::LoreRevisionTreeResolvePath(Globals, Args, Callback);

				// A path the revision doesn't hold fails the call with invalid arguments; nothing matches below it then.
				if (ErrorCode == LORE_ERROR_CODE_INVALID_ARGUMENTS) //-V547 Handler sets ErrorCode during LoreRevisionTreeResolvePath.
				{
					continue;
				}

				if (!AppendResult(Result) || ErrorCode != LORE_ERROR_CODE_NONE)
				{
					return false;
				}

				// A path inside a link resolves to a node of the linked repository's tree.
				FLoreResult TreeResult;
				ResolvedTree = GetTree(ResolvedRepository, ResolvedRevision, TreeResult);
				if (!ResolvedTree.IsValid())
				{
					AppendResult(TreeResult);
					return false;
				}
			}

			TArray<FMatch> Matches;
			Matches.Add({ ResolvedTree, ResolvedNodeId, LORE_NODE_TYPE_DIRECTORY, MoveTemp(ResolvedPath) });

			TArray<FMatch> NextMatches;
			for (int32 Index = NumResolved; Index < Components.Num() && Matches.Num() > 0; ++Index)
			{
				const bool bIsLast = (Index == Components.Num() - 1);

				NextMatches.Reset();
				for (const FMatch& Match : Matches)
				{
					const FListing* Listing = ListChildren(Match);
					if (Listing == nullptr)
					{
						return false;
					}

					for (const FChild& Child : Listing->Children)
					{
						const bool bKindMatches = bIsLast ? Child.Kind == LORE_NODE_TYPE_FILE : (Child.Kind == LORE_NODE_TYPE_DIRECTORY || Child.Kind == LORE_NODE_TYPE_LINK);
						if (!bKindMatches || !Child.Name.MatchesWildcard(Components[Index], ESearchCase::IgnoreCase))
						{
							continue;
						}

						FString ChildPath = Match.Path.IsEmpty() ? Child.Name : Match.Path / Child.Name;
						if (bIsLast)
						{
							OutFiles.Emplace(ToPath(InRepositoryRoot, ChildPath));
						}
						else
						{
							NextMatches.Add({ Listing->Tree, Child.NodeId, Child.Kind, MoveTemp(ChildPath) });
						}
					}
				}

				Swap(Matches, NextMatches);
			}
		}
	}

	return true;
}

bool RunInvoke(
	const FString& InRepositoryRoot,
	const FString& InCorrelationId,
	const FString& InMethod,
	const FString& InArgs,
	const FOnEvent& InHandler,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	using namespace Helpers;

	TSharedPtr<FJsonObject> JsonObject = Json::FromJsonString(InArgs);
	if (!JsonObject.IsValid())
	{
		JsonObject = MakeShared<FJsonObject>();
	}

	const auto GetString = [&JsonObject](const TCHAR* InField)
	{
		return JsonObject->HasField(InField) ? JsonObject->GetStringField(InField) : FString();
	};

	const auto GetNumber = [&JsonObject](const TCHAR* InField)
	{
		return JsonObject->HasField(InField) ? JsonObject->GetNumberField(InField) : 0.0;
	};

	// Clamped, as casting a negative, NaN or out of range double to uint64 is undefined.
	const auto GetUnsigned = [&GetNumber](const TCHAR* InField) -> uint64
	{
		const double Value = GetNumber(InField);
		if (!(Value > 0.0))
		{
			return 0;
		}
		if (Value >= 18446744073709551616.0)
		{
			return MAX_uint64;
		}
		return StaticCast<uint64>(Value);
	};

	const auto GetFlag = [&GetNumber](const TCHAR* InField)
	{
		return GetNumber(InField) != 0.0;
	};

	// Runs one library call, forwarding its events to the given handler.
	// The cached events are applied whether the call succeeded or not.
	const auto InvokeResult = [&](const FOnEvent& InEventHandler, const FLoreGlobalArgs& InGlobals, const auto& InCallArgs, auto InFunction)
	{
		FIncidentalCaches Caches;

		const FString& CorrelationId = FScopedCall::CorrelationId();
		const auto Handler = [&](FLoreEventView Event, uint64 UserContext)
		{
			ForwardInvokeEvent(Event, InEventHandler, CorrelationId, Caches);
		};

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = InFunction(InGlobals, InCallArgs, Callback);

		Caches.Apply(InRepositoryRoot);

		return Result;
	};

	// Runs one library call and folds its result into the outputs.
	const auto Invoke = [&](const FLoreGlobalArgs& InGlobals, const auto& InCallArgs, auto InFunction)
	{
		FLoreResult Result = InvokeResult(InHandler, InGlobals, InCallArgs, InFunction);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		return Result.IsSuccess();
	};

	// Runs one library call whose output never changes, replaying its events once cached.
	// Only clean results are cached, as a warning can stand for a degraded one (e.g. unreadable revision metadata).
	const auto InvokeCached = [&InHandler, &InvokeResult, &OutMessages, &OutWarnings, &OutErrors](const FString& InCacheKey, const FLoreGlobalArgs& InGlobals, const auto& InCallArgs, auto InFunction)
	{
		FCompressedBuffer CachedEvents;

		// Check if there are cached events for this call.
		LoreSourceControlCached::Lock.Lock();
		{
			if (const FCompressedBuffer* Events = LoreSourceControlCached::InvokeEvents.Find(InCacheKey))
			{
				CachedEvents = *Events;
			}
		}
		LoreSourceControlCached::Lock.Unlock();

		if (CachedEvents)
		{
			// If decompression fails, the call is repeated below.
			const FSharedBuffer Events = CachedEvents.Decompress();
			if (ensure(Events))
			{
				const TCHAR* const End = StaticCast<const TCHAR*>(Events.GetData()) + Events.GetSize() / sizeof(TCHAR);
				for (const TCHAR* Event = StaticCast<const TCHAR*>(Events.GetData()); Event < End; Event += FCString::Strlen(Event) + 1)
				{
					InHandler.ExecuteIfBound(FScopedCall::CorrelationId(), TEXT("lore:event"), FString(Event));
				}
				return true;
			}
		}

		{
			// Route the request to the Lore library.
			TArray<TCHAR> RecordedEvents;

			const FOnEvent RecordingHandler = FOnEvent::CreateLambda(
				[&InHandler, &RecordedEvents](const FString& InEventCorrelationId, const FString& InEventType, const FString& InEventData)
				{
					RecordedEvents.Append(*InEventData, InEventData.Len() + 1);

					InHandler.ExecuteIfBound(InEventCorrelationId, InEventType, InEventData);
				}
			);

			FLoreResult Result = InvokeResult(RecordingHandler, InGlobals, InCallArgs, InFunction);

			if (Result.IsSuccess() && Result.Messages.IsEmpty() && Result.Warnings.IsEmpty() && Result.Errors.IsEmpty())
			{
				const FCompressedBuffer Compressed = FCompressedBuffer::Compress(MakeSharedBufferFromArray(MoveTemp(RecordedEvents)), ECompressedBufferCompressor::Kraken, ECompressedBufferCompressionLevel::Fast);
				if (Compressed)
				{
					// Compress returns a view into a worst case sized allocation, which the cache would otherwise keep alive.
					FCompressedBuffer Fitted = FCompressedBuffer::FromCompressed(FSharedBuffer::Clone(Compressed.GetCompressed().ToShared()));

					LoreSourceControlCached::Lock.Lock();
					{
						LoreSourceControlCached::InvokeEvents.Add(InCacheKey, MoveTemp(Fitted));
					}
					LoreSourceControlCached::Lock.Unlock();
				}
			}

			OutMessages.Append(MoveTemp(Result.Messages));
			OutWarnings.Append(MoveTemp(Result.Warnings));
			OutErrors.Append(MoveTemp(Result.Errors));

			return Result.IsSuccess();
		}
	};

#if 1
	if (InMethod == TEXT("lore_revision_history"))
	{
		const bool bNoLimitOnLength = (GetUnsigned(TEXT("length")) == 0 || GetUnsigned(TEXT("length")) == MAX_uint32);
		const bool bNoLimitOnDate = (GetUnsigned(TEXT("date")) == 0);
		if (bNoLimitOnLength && bNoLimitOnDate)
		{
			const FString GivenBranch = GetString(TEXT("branch"));
			const FString GivenRevision = GetString(TEXT("revision"));

			const FString BranchId = GivenBranch.IsEmpty()
				? LoreSourceControlCached::GetBranchIdFromRevision(InRepositoryRoot, GivenRevision, /*bUpdateCache*/true)
				: LoreSourceControlCached::GetBranchId(InRepositoryRoot, GivenBranch);
			const FString BranchName = BranchId.IsEmpty() ? FString() : LoreSourceControlCached::GetBranchName(InRepositoryRoot, BranchId);
			const FString BranchCategory = BranchId.IsEmpty() ? FString() : LoreSourceControlCached::GetBranchCategory(InRepositoryRoot, BranchId);

			if (BranchName != "" && BranchCategory != ID_BranchCategory_Personal)
			{
				ensureAlwaysMsgf(false, TEXT("Unbounded revision history requested by Lore Branch Explorer - Branch: '%s', Revision: '%s', Call: '%s'."), *BranchName, *GivenRevision, *InCorrelationId);
			}
		}
	}
#endif

	if (InMethod == TEXT("lore_repository_info"))
	{
		FScopedCall Call(TEXT("LoreSourceControlAPI::RunInvoke(lore_repository_info)"), *InCorrelationId);

		const FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		const FLoreRepositoryInfoArgs Args{};

		return Invoke(Globals, Args, &LoreCore::LoreRepositoryInfo);
	}
	if (InMethod == TEXT("lore_branch_info"))
	{
		FScopedCall Call(TEXT("LoreSourceControlAPI::RunInvoke(lore_branch_info)"), *InCorrelationId);

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());
		Globals
			.SetLocal(GetFlag(TEXT("local")))
			.SetRemote(GetFlag(TEXT("remote")));

		FLoreBranchInfoArgs Args{};
		Args.SetBranch(GetString(TEXT("branch")));

		return Invoke(Globals, Args, &LoreCore::LoreBranchInfo);
	}
	if (InMethod == TEXT("lore_branch_list"))
	{
		FScopedCall Call(TEXT("LoreSourceControlAPI::RunInvoke(lore_branch_list)"), *InCorrelationId);

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());
		Globals.SetRemote(GetFlag(TEXT("remote")));

		const FLoreBranchListArgs Args{};

		return Invoke(Globals, Args, &LoreCore::LoreBranchList);
	}
	if (InMethod == TEXT("lore_revision_info"))
	{
		FScopedCall Call(TEXT("LoreSourceControlAPI::RunInvoke(lore_revision_info)"), *InCorrelationId);

		const FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		const FString Revision = GetString(TEXT("revision"));

		FLoreRevisionInfoArgs Args{};
		Args.SetRevision(Revision);

		if (Revision.Len() == 0)
		{
			// Cannot be cached.
			return Invoke(Globals, Args, &LoreCore::LoreRevisionInfo);		
		}
		else
		{
			ensureMsgf(Revision.Len() == 64, TEXT("Revision '%s' is not a hash signature."), *Revision);
			ensureMsgf(Revision.Find(TEXT("@")) == INDEX_NONE, TEXT("Revision '%s' is not a hash signature."), *Revision);
		
			const FString CacheKey = FString::Printf(TEXT("%s|lore_revision_info|%s"), *InRepositoryRoot, *Revision);

			return InvokeCached(CacheKey, Globals, Args, &LoreCore::LoreRevisionInfo);
		}
	}
	if (InMethod == TEXT("lore_revision_history"))
	{
		FScopedCall Call(TEXT("LoreSourceControlAPI::RunInvoke(lore_revision_history)"), *InCorrelationId);

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());
		Globals
			.SetLocal(GetFlag(TEXT("local")))
			.SetRemote(GetFlag(TEXT("remote")));

		const FString Revision = GetString(TEXT("revision"));
		const FString Branch = GetString(TEXT("branch"));
		const uint64 Date = GetUnsigned(TEXT("date"));
		const uint32 Length = StaticCast<uint32>(FMath::Min<uint64>(GetUnsigned(TEXT("length")), MAX_uint32));
		const bool bOnlyBranch = GetFlag(TEXT("only_branch"));

		FLoreRevisionHistoryArgs Args{};
		Args
			.SetRevision(Revision)
			.SetBranch(Branch)
			.SetDate(Date)
			.SetLength(Length)
			.SetOnlyBranch(bOnlyBranch);

		if (Revision.Len() == 0 || Branch.Len() > 0)
		{
			// Cannot be cached.
			return Invoke(Globals, Args, &LoreCore::LoreRevisionHistory);
		}
		else
		{
			ensureMsgf(Revision.Len() == 64, TEXT("Revision '%s' is not a hash signature."), *Revision);
			ensureMsgf(Revision.Find(TEXT("@")) == INDEX_NONE, TEXT("Revision '%s' is not a hash signature."), *Revision);		
		
			const FString CacheKey = FString::Printf(TEXT("%s|lore_revision_history|%s|%llu|%u|%d"), *InRepositoryRoot, *Revision, Date, Length, bOnlyBranch ? 1 : 0);

			return InvokeCached(CacheKey, Globals, Args, &LoreCore::LoreRevisionHistory);		
		}
	}
	if (InMethod == TEXT("lore_auth_user_info") || InMethod == TEXT("lore_auth_local_user_info"))
	{
		FScopedCall Call(TEXT("LoreSourceControlAPI::RunInvoke(lore_auth_*_user_info)"), *InCorrelationId);

		TArray<FString> IdsList;
		if (JsonObject->HasField(TEXT("user_ids")))
		{
			TArray<TSharedPtr<FJsonValue>> JsonIds = JsonObject->GetArrayField(TEXT("user_ids"));
			IdsList.Reserve(JsonIds.Num());
			for (const auto& JsonUserId : JsonIds)
			{
				IdsList.Add(JsonUserId->AsString());
			}
		}
		else if (JsonObject->HasField(TEXT("ids"))) // Legacy
		{
			TArray<TSharedPtr<FJsonValue>> JsonIds = JsonObject->GetArrayField(TEXT("ids"));
			IdsList.Reserve(JsonIds.Num());
			for (const auto& JsonUserId : JsonIds)
			{
				IdsList.Add(JsonUserId->AsString());
			}
		}

		const FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		// Same fallback as RunAuthUserInfo and RunAuthLoginInteractive when the server has no authentication configured.
		const auto InvokeAuth = [&](const auto& InCallArgs, auto InFunction)
		{
			FLoreResult Result = InvokeResult(InHandler, Globals, InCallArgs, InFunction);

			OutMessages.Append(MoveTemp(Result.Messages));
			OutWarnings.Append(MoveTemp(Result.Warnings));

			if (Result.IsSuccess())
			{
				return true;
			}

			if (Result.StatusCode != 9)
			{
				OutErrors.Append(MoveTemp(Result.Errors));
				return false;
			}

			// Operation not supported: No authentication configured on server
			// Fall back to given ids as usernames.
			const TArray<FString> FallbackIds = IdsList.Num() > 0
				? IdsList
				: TArray<FString>{ FormatFallbackUserInfo(InRepositoryRoot) };
			for (const FString& FallbackId : FallbackIds)
			{
				FString JsonString;

				auto JsonWriter = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR> >::Create(&JsonString);
				JsonWriter->WriteObjectStart();
				JsonWriter->WriteValue(TEXT("tagName"), TEXT("authUserInfo"));
				JsonWriter->WriteObjectStart(TEXT("data"));
				JsonWriter->WriteValue(TEXT("id"), FallbackId);
				JsonWriter->WriteValue(TEXT("name"), FallbackId);
				JsonWriter->WriteObjectEnd();
				JsonWriter->WriteObjectEnd();
				JsonWriter->Close();

				InHandler.ExecuteIfBound(FScopedCall::CorrelationId(), TEXT("lore:event"), JsonString);
			}

			UpdateGuidCache(FallbackIds, FallbackIds);

			return true;
		};

		// Dispatched on the method, both resolve the current user when no ids are given.
		if (InMethod == TEXT("lore_auth_local_user_info"))
		{
			FLoreAuthLocalUserInfoArgs Args{};
			Args.SetUserIds(IdsList);

			return InvokeAuth(Args, &LoreCore::LoreAuthLocalUserInfo);
		}
		else
		{
			FLoreAuthUserInfoArgs Args{};
			Args.SetUserIds(IdsList);

			return InvokeAuth(Args, &LoreCore::LoreAuthUserInfo);
		}
	}

	return false;
}

void RunSubscribeAsync(
	const FString& InRepositoryRoot)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		// Destroyed on the END event, as subscribe is an async call.
		const auto Handler = [RepositoryRoot = InRepositoryRoot](FLoreEventView Event, uint64 UserContext)
		{
			if (Event.AsEnd())
			{
				FLoreEventUnsubscribedData EventData;

				LoreSourceControlTasks::ExecuteOnGameThread(UE_SOURCE_LOCATION, [RepositoryRoot = RepositoryRoot, EventData]() {
					if (FLoreSourceControlModule* Module = FLoreSourceControlModule::TryGet())
					{
						Module->GetNotification().OnUnsubscribed().Broadcast(RepositoryRoot, EventData);
					}
				});
			}
			else if (FLoreNotificationBranchCreatedEventDataView CreatedEvent = Event.AsNotificationBranchCreated())
			{
				FLoreEventBranchCreatedData EventData;
				EventData.Branch = CreatedEvent.GetBranch().ToString();

				LoreSourceControlTasks::ExecuteOnGameThread(UE_SOURCE_LOCATION, [RepositoryRoot = RepositoryRoot, EventData]() {
					if (FLoreSourceControlModule* Module = FLoreSourceControlModule::TryGet())
					{
						Module->GetNotification().OnBranchCreated().Broadcast(RepositoryRoot, EventData);
					}
				});
			}
			else if (FLoreNotificationBranchDeletedEventDataView DeletedEvent = Event.AsNotificationBranchDeleted())
			{
				FLoreEventBranchDeletedData EventData;
				EventData.Branch = DeletedEvent.GetBranch().ToString();

				LoreSourceControlTasks::ExecuteOnGameThread(UE_SOURCE_LOCATION, [RepositoryRoot = RepositoryRoot, EventData]() {
					if (FLoreSourceControlModule* Module = FLoreSourceControlModule::TryGet())
					{
						Module->GetNotification().OnBranchDeleted().Broadcast(RepositoryRoot, EventData);
					}
				});
			}
			else if (FLoreNotificationBranchPushedEventDataView PushedEvent = Event.AsNotificationBranchPushed())
			{
				FLoreEventBranchPushedData EventData;
				EventData.UserId = PushedEvent.GetUserId().ToString();
				EventData.Branch = PushedEvent.GetBranch().ToString();
				EventData.Revision = PushedEvent.GetRevision().ToString();
				EventData.RevisionNumber = PushedEvent.GetRevisionNumber();

				LoreSourceControlTasks::ExecuteOnGameThread(UE_SOURCE_LOCATION, [RepositoryRoot = RepositoryRoot, EventData]() {
					if (FLoreSourceControlModule* Module = FLoreSourceControlModule::TryGet())
					{
						Module->GetNotification().OnBranchPushed().Broadcast(RepositoryRoot, EventData);
					}
				});
			}
			else if (FLoreNotificationResourceLockedEventDataView LockedEvent = Event.AsNotificationResourceLocked())
			{
				FLoreEventResourceLockedData EventData;
				EventData.UserId = LockedEvent.GetUserId().ToString();
				EventData.Branch = LockedEvent.GetBranch().ToString();

				for (const FLoreStringView Path : LockedEvent.GetPaths())
				{
					const FString RelativePath = Path.ToString();
					const FString AbsolutePath = FPaths::Combine(RepositoryRoot, RelativePath);

					EventData.Resources.Emplace(AbsolutePath);
				}

				LoreSourceControlTasks::ExecuteOnGameThread(UE_SOURCE_LOCATION, [RepositoryRoot = RepositoryRoot, EventData]() {
					if (FLoreSourceControlModule* Module = FLoreSourceControlModule::TryGet())
					{
						Module->GetNotification().OnResourceLocked().Broadcast(RepositoryRoot, EventData);
					}
				});
			}
			else if (FLoreNotificationResourceUnlockedEventDataView UnlockedEvent = Event.AsNotificationResourceUnlocked())
			{
				FLoreEventResourceUnlockedData EventData;
				EventData.UserId = UnlockedEvent.GetUserId().ToString();
				EventData.Branch = UnlockedEvent.GetBranch().ToString();

				for (const FLoreStringView Path : UnlockedEvent.GetPaths())
				{
					const FString RelativePath = Path.ToString();
					const FString AbsolutePath = FPaths::Combine(RepositoryRoot, RelativePath);

					EventData.Resources.Add(AbsolutePath);
				}

				LoreSourceControlTasks::ExecuteOnGameThread(UE_SOURCE_LOCATION, [RepositoryRoot = RepositoryRoot, EventData]() {
					if (FLoreSourceControlModule* Module = FLoreSourceControlModule::TryGet())
					{
						Module->GetNotification().OnResourceUnlocked().Broadcast(RepositoryRoot, EventData);
					}
				});
			}
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreNotificationSubscribeArgs Args{};

		FLoreEventCallbackConfig Callback(Handler, 0, ELoreFoldChannels::None);

		LoreCore::LoreNotificationSubscribeAsync(Globals, Args, MoveTemp(Callback));
	}
}

bool RunUnsubscribe(
	const FString& InRepositoryRoot,
	TArray<FString>& OutMessages,
	TArray<FString>& OutWarnings,
	TArray<FString>& OutErrors)
{
	using namespace Helpers;

	{
		FScopedCall Call(ANSI_TO_TCHAR(__FUNCTION__));

		const auto Handler = [](FLoreEventView Event, uint64 UserContext)
		{
		};

		FLoreGlobalArgs Globals = MakeGlobalArgs(InRepositoryRoot, Call.CorrelationId());

		FLoreNotificationUnsubscribeArgs Args{};

		FLoreEventCallbackConfig Callback(Handler, 0, GetDefaultFoldChannels());

		FLoreResult Result = LoreCore::LoreNotificationUnsubscribe(Globals, Args, Callback);

		OutMessages.Append(MoveTemp(Result.Messages));
		OutWarnings.Append(MoveTemp(Result.Warnings));
		OutErrors.Append(MoveTemp(Result.Errors));

		if (!Result.IsSuccess())
		{
			return false;
		}
	}

	return true;
}

}

namespace LoreSourceControlCached
{

void Reset()
{
	FScopeLock ScopedLock(&Lock);

	UserId.Empty();
	UserName.Empty();
//	LocalRewound.Empty();
	LocalAhead.Empty();
	RemoteAhead.Empty();
	RemoteAvailable.Empty();
	RemoteAuthorized.Empty();
	LocalRepositoryId.Empty();
	LocalBranchId.Empty();
	DefaultBranchId.Empty();
	DefaultBranchName.Empty();
	StagedRevisionId.Empty();
	MergedRevisionId.Empty();
	MergedParentRevisionId.Empty();
	CurrentRevisionId.Empty();
	BranchChanges.Empty();
	UnsavedChanges.Empty();
	CombinedChanges.Empty();
	SubmittableChanges.Empty();
	DirectoryChanges.Empty();
	Branches.Empty();
	Revisions.Empty();
	InvokeEvents.Empty();
}

void SetLocalRewound(const FString& InRepositoryRoot, bool bRewound)
{
	Helpers::UpdateRewoundCache(InRepositoryRoot, bRewound);
}

void SetLocalMarker(const FString& InRepositoryRoot, const FString& InRevisionId /* = FString() */)
{
	const FString BranchId = GetBranchId(InRepositoryRoot);
	const FString RevisionId = InRevisionId.IsEmpty() ? GetCurrentRevisionId(InRepositoryRoot) : InRevisionId;
	const FString RepositoryId = GetLocalRepositoryId(InRepositoryRoot);
	if (!BranchId.IsEmpty() && !RevisionId.IsEmpty() && !RepositoryId.IsEmpty())
	{
		const FString Revision = BranchId + TEXT("@") + RevisionId;
		LoreSourceControlMarkers::Save(InRepositoryRoot, RepositoryId, Revision);
	}
}

FString GetUserId()
{
	FScopeLock ScopedLock(&Lock);

	return UserId;
}

FString GetUserName()
{
	FScopeLock ScopedLock(&Lock);

	return UserName;
}

bool GetLocalRewound(const FString& InRepositoryRoot)
{
	FScopeLock ScopedLock(&Lock);

	if (bool* bLocalRewound = LocalRewound.Find(InRepositoryRoot))
	{
		return *bLocalRewound;
	}
	return false;
}

bool GetLocalAhead(const FString& InRepositoryRoot)
{
	FScopeLock ScopedLock(&Lock);

	if (bool* bLocalAhead = LocalAhead.Find(InRepositoryRoot))
	{
		return *bLocalAhead;
	}
	return false;
}

bool GetRemoteAhead(const FString& InRepositoryRoot)
{
	FScopeLock ScopedLock(&Lock);

	if (bool* bRemoteAhead = RemoteAhead.Find(InRepositoryRoot))
	{
		return *bRemoteAhead;
	}
	return false;
}

bool GetRemoteAvailable(const FString& InRepositoryRoot)
{
	FScopeLock ScopedLock(&Lock);

	if (bool* bRemoteAvailable = RemoteAvailable.Find(InRepositoryRoot))
	{
		return *bRemoteAvailable;
	}
	return false;
}

bool GetRemoteAuthorized(const FString& InRepositoryRoot)
{
	FScopeLock ScopedLock(&Lock);

	if (bool* bRemoteAuthorized = RemoteAuthorized.Find(InRepositoryRoot))
	{
		return *bRemoteAuthorized;
	}
	return false;
}

uint32 GetLocalFileChanges(const FString& InRepositoryRoot)
{
	FScopeLock ScopedLock(&Lock);

	if (TSet<FString>* Changes = CombinedChanges.Find(InRepositoryRoot))
	{
		return Changes->Num();
	}
	return 0;
}

uint32 GetLocalFileChanges(const FString& InRepositoryRoot, TSet<FString>& OutFiles)
{
	FScopeLock ScopedLock(&Lock);

	if (TSet<FString>* Changes = CombinedChanges.Find(InRepositoryRoot))
	{
		OutFiles.Append(*Changes);
	}
	return OutFiles.Num();
}

uint32 GetLocalSubmittableFileChanges(const FString& InRepositoryRoot)
{
	FScopeLock ScopedLock(&Lock);

	if (TSet<FString>* Changes = SubmittableChanges.Find(InRepositoryRoot))
	{
		return Changes->Num();
	}
	return 0;
}

uint32 GetLocalSubmittableFileChanges(const FString& InRepositoryRoot, TSet<FString>& OutFiles)
{
	FScopeLock ScopedLock(&Lock);

	if (TSet<FString>* Changes = SubmittableChanges.Find(InRepositoryRoot))
	{
		OutFiles.Append(*Changes);
	}
	return OutFiles.Num();
}

uint32 GetLocalDirectoryChanges(const FString& InRepositoryRoot)
{
	FScopeLock ScopedLock(&Lock);

	if (TSet<FString>* Changes = DirectoryChanges.Find(InRepositoryRoot))
	{
		return Changes->Num();
	}
	return 0;
}

uint32 GetLocalDirectoryChanges(const FString& InRepositoryRoot, TArray<FString>& OutDirectories)
{
	FScopeLock ScopedLock(&Lock);

	OutDirectories.Reserve(DirectoryChanges.Num());
	if (TSet<FString>* Changes = DirectoryChanges.Find(InRepositoryRoot))
	{
		for (const FString& Change : *Changes)
		{
			OutDirectories.Emplace(*Change);
		}
	}
	return OutDirectories.Num();
}

FString GetLocalRepositoryId(const FString& InRepositoryRoot)
{
	FScopeLock ScopedLock(&Lock);

	if (FString* Value = LocalRepositoryId.Find(InRepositoryRoot))
	{
		return *Value;
	}

	static FString EmptyString;
	return EmptyString;
}

FString GetStagedRevisionId(const FString& InRepositoryRoot)
{
	FScopeLock ScopedLock(&Lock);

	if (FString* Value = StagedRevisionId.Find(InRepositoryRoot))
	{
		const FString& RevisionIdCurrent = GetCurrentRevisionId(InRepositoryRoot);
		const FString& RevisionIdStaged = *Value;

		if ((RevisionIdStaged != RevisionIdCurrent) && (RevisionIdStaged != FString()))
		{
			const FString& ReturnValue = RevisionIdStaged;

			if (!LoreSourceControlHelpers::IsEmptyOrZeros(ReturnValue))
			{
				return ReturnValue;
			}
		}
	}

	static FString EmptyString;
	return EmptyString;
}

FString GetMergedRevisionId(const FString& InRepositoryRoot)
{
	FScopeLock ScopedLock(&Lock);

	if (FString* Value = MergedRevisionId.Find(InRepositoryRoot))
	{
		const FString& RevisionIdCurrent = GetCurrentRevisionId(InRepositoryRoot);
		const FString& RevisionIdStaged = GetStagedRevisionId(InRepositoryRoot);
		const FString& RevisionIdMerged = *Value;

		if ((RevisionIdStaged != RevisionIdCurrent) && (RevisionIdStaged != FString()))
		{
			const FString& ReturnValue = RevisionIdMerged;

			if (!LoreSourceControlHelpers::IsEmptyOrZeros(ReturnValue))
			{
				return ReturnValue;
			}
		}
	}

	static FString EmptyString;
	return EmptyString;
}

FString GetCurrentRevisionId(const FString& InRepositoryRoot)
{
	FScopeLock ScopedLock(&Lock);

	if (FString* Value = CurrentRevisionId.Find(InRepositoryRoot))
	{
		const FString& ReturnValue = *Value;

		if (!LoreSourceControlHelpers::IsEmptyOrZeros(ReturnValue))
		{
			return ReturnValue;
		}
	}

	static FString EmptyString;
	return EmptyString;
}

// This returns a non-personal branch id.
FString GetLocalBranchId(const FString& InRepositoryRoot)
{
	FScopeLock ScopedLock(&Lock);

	const FString& BranchCategory = LoreSourceControlCached::GetBranchCategory(InRepositoryRoot);
	if (BranchCategory == ID_BranchCategory_Personal)
	{
		const FString& BranchId = GetBranchId(InRepositoryRoot);
		const FString& BranchParentId = GetBranchParentId(InRepositoryRoot, BranchId);
		return BranchParentId;
	}
	else
	{
		const FString& BranchId = GetBranchId(InRepositoryRoot);
		return BranchId;
	}
}

// This returns a non-personal branch id.
FString GetLocalBranchName(const FString& InRepositoryRoot)
{
	return GetBranchName(InRepositoryRoot, GetLocalBranchId(InRepositoryRoot));
}

// This returns a revision id that exists on the parent timeline if on a personal branch.
FString GetLocalRevisionId(const FString& InRepositoryRoot)
{
	FScopeLock ScopedLock(&Lock);

	const FString& BranchId = LoreSourceControlCached::GetBranchId(InRepositoryRoot);
	const FString& BranchCategory = LoreSourceControlCached::GetBranchCategory(InRepositoryRoot, BranchId);
	if (BranchCategory == ID_BranchCategory_Personal)
	{
		const FString& MergingRevisionId = LoreSourceControlCached::GetMergedRevisionId(InRepositoryRoot);
		const FString& MergingBranchId = LoreSourceControlCached::GetBranchIdFromRevision(InRepositoryRoot, MergingRevisionId);
		if (MergingRevisionId.Len() > 0)
		{
			// During conflict resolution, the merged in revision could come from:
			// - The parent branch, when 'bring changes forward' is used in rewound state.
			// - The other branch, when 'merge from' is used in the branch explorer.

			const FString& CurrentLocalBranchId = LoreSourceControlCached::GetLocalBranchId(InRepositoryRoot);
			if (MergingBranchId == CurrentLocalBranchId)
			{
				return MergingRevisionId;
			}
			else
			{
				// Returns last revision that was merged from parent branch to personal branch.
				return LoreSourceControlCached::GetBranchSyncPoint(InRepositoryRoot);
			}
		}
		else
		{
			// Returns last revision that was merged from parent branch to personal branch.
			return LoreSourceControlCached::GetBranchSyncPoint(InRepositoryRoot);
		}
	}
	else
	{
		// Return current revision.
		return LoreSourceControlCached::GetCurrentRevisionId(InRepositoryRoot);
	}
}

// This returns a revision id that exists on the parent timeline if on a personal branch.
FString GetLatestRevisionId(const FString& InRepositoryRoot)
{
	FScopeLock ScopedLock(&Lock);

	const FString& BranchCategory = LoreSourceControlCached::GetBranchCategory(InRepositoryRoot);
	if (BranchCategory == ID_BranchCategory_Personal)
	{
		const FString& BranchId = GetBranchId(InRepositoryRoot);
		const FString& BranchParentId = GetBranchParentId(InRepositoryRoot, BranchId);
		return GetBranchHeadIdRemote(InRepositoryRoot, BranchParentId);
	}
	else
	{
		const FString& BranchId = GetBranchId(InRepositoryRoot);
		return GetBranchHeadIdRemote(InRepositoryRoot, BranchId);
	}
}

TArray<FLoreSourceControlBranchRef> GetBranches(const FString& InRepositoryRoot)
{
	FScopeLock ScopedLock(&Lock);

	TArray<FLoreSourceControlBranchRef> Result;

	if (TMap<FString, FLoreSourceControlBranchRef>* FoundBranches = Branches.Find(InRepositoryRoot))
	{
		FoundBranches->GenerateValueArray(Result);
	}

	return Result;
}

TArray<FLoreSourceControlSnapshotRef> GetRevisions(const FString& InRepositoryRoot, const FString& InHead)
{
	FScopeLock ScopedLock(&Lock);

	TArray<FLoreSourceControlSnapshotRef> Result;

	if (TMap<FString, FLoreSourceControlSnapshotRef>* FoundRevisions = Revisions.Find(InRepositoryRoot))
	{
		FString RevisionId = InHead;
		while (FLoreSourceControlSnapshotRef* Revision = FoundRevisions->Find(RevisionId))
		{
			Result.Add(*Revision);
			RevisionId = (*Revision)->ParentIdSelf;
		}
	}

	return Result;
}

FString GetBranchId(const FString& InRepositoryRoot, const FString& InBranch /* = FString() */)
{
	FScopeLock ScopedLock(&Lock);

	if (InBranch.IsEmpty())
	{
		if (FString* Value = LocalBranchId.Find(InRepositoryRoot))
		{
			const FString& ReturnValue = *Value;

			if (!LoreSourceControlHelpers::IsEmptyOrZeros(ReturnValue))
			{
				return ReturnValue;
			}
		}
	}
	else
	{
		if (TMap<FString, FLoreSourceControlBranchRef>* BranchMap = Branches.Find(InRepositoryRoot))
		{
			const FLoreSourceControlBranchRef* Branch = nullptr;

			// Match by id.
			if (Branch == nullptr)
			{
				Branch = BranchMap->Find(InBranch);
			}

			// Match by name, unarchived.
			if (Branch == nullptr)
			{
				for (const TPair<FString, FLoreSourceControlBranchRef>& Entry : *BranchMap)
				{
					if (Entry.Value->Name == InBranch && !Entry.Value->bDeletedRemote)
					{
						Branch = &Entry.Value;
						break;
					}
				}
			}

			// Match by name, archived.
			if (Branch == nullptr)
			{
				for (const TPair<FString, FLoreSourceControlBranchRef>& Entry : *BranchMap)
				{
					if (Entry.Value->Name == InBranch)
					{
						Branch = &Entry.Value;
						break;
					}
				}
			}

			if (Branch != nullptr)
			{
				return (*Branch)->Id;
			}
		}
	}

	static FString EmptyString;
	return EmptyString;
}

void RemoveBranch(const FString& InRepositoryRoot, const FString& InBranchId)
{
	FScopeLock ScopedLock(&Lock);

	if (TMap<FString, FLoreSourceControlBranchRef>* BranchMap = Branches.Find(InRepositoryRoot))
	{
		BranchMap->Remove(InBranchId);
	}
}

FString GetBranchName(const FString& InRepositoryRoot, const FString& InBranch /* = FString() */)
{
	FScopeLock ScopedLock(&Lock);

	if (TMap<FString, FLoreSourceControlBranchRef>* BranchMap = Branches.Find(InRepositoryRoot))
	{
		const FString& BranchId = GetBranchId(InRepositoryRoot, InBranch);

		if (const FLoreSourceControlBranchRef* Branch = BranchMap->Find(BranchId))
		{
			return (*Branch)->Name;
		}
	}

	static FString EmptyString;
	return EmptyString;
}

FString GetBranchDefaultId(const FString& InRepositoryRoot)
{
	FScopeLock ScopedLock(&Lock);

	if (FString* Value = DefaultBranchId.Find(InRepositoryRoot))
	{
		const FString& ReturnValue = *Value;

		if (!LoreSourceControlHelpers::IsEmptyOrZeros(ReturnValue))
		{
			return ReturnValue;
		}
	}

	ensureMsgf(false, TEXT("An undetermined default branch id should not happen."));

	static FString EmptyString;
	return EmptyString;
}

FString GetBranchDefaultName(const FString& InRepositoryRoot)
{
	FScopeLock ScopedLock(&Lock);

	if (FString* Value = DefaultBranchName.Find(InRepositoryRoot))
	{
		const FString& ReturnValue = *Value;

		if (!LoreSourceControlHelpers::IsEmptyOrZeros(ReturnValue))
		{
			return ReturnValue;
		}
	}

	ensureMsgf(false, TEXT("An undetermined default branch name should not happen."));

	static FString EmptyString;
	return EmptyString;
}

FString GetBranchIdFromRevision(const FString& InRepositoryRoot, const FString& InRevision, bool bUpdateCache /* = false */)
{
	{
		FScopeLock ScopedLock(&Lock);

		if (TMap<FString, FLoreSourceControlSnapshotRef>* FoundRevisions = Revisions.Find(InRepositoryRoot))
		{
			if (FLoreSourceControlSnapshotRef* Revision = FoundRevisions->Find(InRevision))
			{
				return (*Revision)->BranchId;
			}
		}
	}
	
	if (bUpdateCache)
	{
		TArray<FString> DummyMessages;
		TArray<FString> DummyWarnings;
		TArray<FString> DummyErrors;

		FLoreSourceControlSnapshotPtr Revision;
		if (LoreSourceControlAPI::RunRevisionInfo(InRepositoryRoot, InRevision, TArray<FString>(), DummyMessages, DummyWarnings, DummyErrors, Revision))
		{
			return Revision->BranchId;
		}
	}

	static FString EmptyString;
	return EmptyString;
}

FString GetBranchNameFromRevision(const FString& InRepositoryRoot, const FString& InRevision, bool bUpdateCache /* = false */)
{
	const FString& BranchId = GetBranchIdFromRevision(InRepositoryRoot, InRevision, bUpdateCache);
	if (BranchId.Len() > 0)
	{
		const FString& BranchName = GetBranchName(InRepositoryRoot, BranchId);
		if (BranchName.Len() > 0)
		{
			return BranchName;
		}

		if (bUpdateCache)
		{
			TArray<FString> DummyMessages;
			TArray<FString> DummyWarnings;
			TArray<FString> DummyErrors;

			FLoreSourceControlBranchPtr Branch;
			if (LoreSourceControlAPI::RunBranchInfo(InRepositoryRoot, BranchId, DummyMessages, DummyWarnings, DummyErrors, Branch))
			{
				return Branch->Name;
			}
		}
	}

	static FString EmptyString;
	return EmptyString;
}

FString GetBranchCategory(const FString& InRepositoryRoot, const FString& InBranch /* = FString() */)
{
	FScopeLock ScopedLock(&Lock);

	if (TMap<FString, FLoreSourceControlBranchRef>* BranchMap = Branches.Find(InRepositoryRoot))
	{
		const FString& BranchId = GetBranchId(InRepositoryRoot, InBranch);

		if (const FLoreSourceControlBranchRef* Branch = BranchMap->Find(BranchId))
		{
			return (*Branch)->Category;
		}
	}

	static FString EmptyString;
	return EmptyString;
}

FString GetBranchCreator(const FString& InRepositoryRoot, const FString& InBranch /* = FString() */)
{
	FScopeLock ScopedLock(&Lock);

	if (TMap<FString, FLoreSourceControlBranchRef>* BranchMap = Branches.Find(InRepositoryRoot))
	{
		const FString& BranchId = GetBranchId(InRepositoryRoot, InBranch);

		if (const FLoreSourceControlBranchRef* Branch = BranchMap->Find(BranchId))
		{
			return (*Branch)->CreatedById;
		}
	}

	static FString EmptyString;
	return EmptyString;
}

FString GetBranchHeadIdLocal(const FString& InRepositoryRoot, const FString& InBranch /* = FString() */)
{
	FScopeLock ScopedLock(&Lock);

	if (TMap<FString, FLoreSourceControlBranchRef>* BranchMap = Branches.Find(InRepositoryRoot))
	{
		const FString& BranchId = GetBranchId(InRepositoryRoot, InBranch);

		if (const FLoreSourceControlBranchRef* Branch = BranchMap->Find(BranchId))
		{
			const FString& ReturnValue = (*Branch)->HeadLocal;

			if (!LoreSourceControlHelpers::IsEmptyOrZeros(ReturnValue))
			{
				return ReturnValue;
			}
		}
	}

	static FString EmptyString;
	return EmptyString;
}

FString GetBranchHeadIdRemote(const FString& InRepositoryRoot, const FString& InBranch /* = FString() */)
{
	FScopeLock ScopedLock(&Lock);

	if (TMap<FString, FLoreSourceControlBranchRef>* BranchMap = Branches.Find(InRepositoryRoot))
	{
		const FString& BranchId = GetBranchId(InRepositoryRoot, InBranch);

		if (const FLoreSourceControlBranchRef* Branch = BranchMap->Find(BranchId))
		{
			const FString& ReturnValue = (*Branch)->HeadRemote;

			if (!LoreSourceControlHelpers::IsEmptyOrZeros(ReturnValue))
			{
				return ReturnValue;
			}
		}
	}

	static FString EmptyString;
	return EmptyString;
}

FString GetBranchParentId(const FString& InRepositoryRoot, const FString& InBranch /* = FString() */)
{
	FScopeLock ScopedLock(&Lock);

	if (TMap<FString, FLoreSourceControlBranchRef>* BranchMap = Branches.Find(InRepositoryRoot))
	{
		const FString& BranchId = GetBranchId(InRepositoryRoot, InBranch);

		if (const FLoreSourceControlBranchRef* Branch = BranchMap->Find(BranchId))
		{
			const FString& ReturnValue = (*Branch)->Parent;

			if (!LoreSourceControlHelpers::IsEmptyOrZeros(ReturnValue))
			{
				return ReturnValue;
			}
		}
	}

	static FString EmptyString;
	return EmptyString;
}

FString GetBranchPoint(const FString& InRepositoryRoot, const FString& InBranch /* = FString() */)
{
	FScopeLock ScopedLock(&Lock);

	if (TMap<FString, FLoreSourceControlBranchRef>* BranchMap = Branches.Find(InRepositoryRoot))
	{
		const FString& BranchId = GetBranchId(InRepositoryRoot, InBranch);

		if (const FLoreSourceControlBranchRef* Branch = BranchMap->Find(BranchId))
		{
			const FString& ReturnValue = (*Branch)->BranchPoint;
			
			if (!LoreSourceControlHelpers::IsEmptyOrZeros(ReturnValue))
			{
				return ReturnValue;
			}
		}
	}

	static FString EmptyString;
	return EmptyString;
}

FString GetBranchSyncPoint(const FString& InRepositoryRoot)
{
	FScopeLock ScopedLock(&Lock);

	if (FString* Value = MergedParentRevisionId.Find(InRepositoryRoot))
	{
		const FString& ReturnValue = *Value;

		if (!LoreSourceControlHelpers::IsEmptyOrZeros(ReturnValue))
		{
			return ReturnValue;
		}
	}

	static FString EmptyString;
	return EmptyString;
}

bool GetBranchArchivedRemote(const FString& InRepositoryRoot, const FString& InBranch /* = FString() */)
{
	FScopeLock ScopedLock(&Lock);

	if (TMap<FString, FLoreSourceControlBranchRef>* BranchMap = Branches.Find(InRepositoryRoot))
	{
		const FString& BranchId = GetBranchId(InRepositoryRoot, InBranch);

		if (const FLoreSourceControlBranchRef* Branch = BranchMap->Find(BranchId))
		{
			return (*Branch)->bDeletedRemote;
		}
	}

	return false;
}

bool GetBranchArchivedLocal(const FString& InRepositoryRoot, const FString& InBranch /* = FString() */)
{
	FScopeLock ScopedLock(&Lock);

	if (TMap<FString, FLoreSourceControlBranchRef>* BranchMap = Branches.Find(InRepositoryRoot))
	{
		const FString& BranchId = GetBranchId(InRepositoryRoot, InBranch);

		if (const FLoreSourceControlBranchRef* Branch = BranchMap->Find(BranchId))
		{
			return (*Branch)->bDeletedLocal;
		}
	}

	return false;
}

FString GetRevisionCompatibilityVersion(const FString& InRepositoryRoot, const FString& InRevisionId)
{
	FScopeLock ScopedLock(&Lock);

	if (TMap<FString, FLoreSourceControlSnapshotRef>* FoundRevisions = Revisions.Find(InRepositoryRoot))
	{
		if (FLoreSourceControlSnapshotRef* Revision = FoundRevisions->Find(InRevisionId))
		{
			return (*Revision)->CompatibilityVersion;
		}
	}

	return FString();
}

uint64 GetRevisionNumber(const FString& InRevisionId)
{
	const uint64 CachedRevisionNumber = FLoreSourceControlModule::Get().GetGuidCache().Get(InRevisionId, 0llu);
	if (CachedRevisionNumber != 0)
	{
		return CachedRevisionNumber;
	}

	if (InRevisionId.IsNumeric())
	{
		const uint64 ParsedRevisionNumber = FCString::Strtoui64(*InRevisionId, nullptr, 10);
		if (ParsedRevisionNumber != 0)
		{
			return ParsedRevisionNumber;
		}
	}
	
	return 0llu;
}

} // namespace LoreSourceControlCached

namespace LoreSourceControlStatus
{

bool HasChangesToSync(const FString& InRepositoryRoot)
{
	FScopeLock ScopedLock(&LoreSourceControlCached::Lock);

	// Is the working copy behind the latest revision?
	const FString LocalRevisionId = LoreSourceControlCached::GetLocalRevisionId(InRepositoryRoot);
	const FString LatestRevisionId = LoreSourceControlCached::GetLatestRevisionId(InRepositoryRoot);
	return LatestRevisionId != LocalRevisionId && LatestRevisionId != FString();
}

bool HasChangesToCheckIn(const FString& InRepositoryRoot)
{
	FScopeLock ScopedLock(&LoreSourceControlCached::Lock);

	return LoreSourceControlCached::GetLocalSubmittableFileChanges(InRepositoryRoot) > 0;
}

} // namespace LoreSourceControlStatus

#undef LOCTEXT_NAMESPACE
