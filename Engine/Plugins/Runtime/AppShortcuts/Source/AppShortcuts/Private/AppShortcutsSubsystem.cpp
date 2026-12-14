// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AppShortcutsSubsystem.h"

#include "AppShortcutsPlatform.h"
#include "AppShortcutsSettings.h"
#include "AppShortcutsStore.h"
#include "AppShortcutsValidation.h"
#include "Engine/Engine.h"
#include "HAL/IConsoleManager.h"
#include "Misc/CoreDelegates.h"
#include "Misc/EnumRange.h"
#include "Misc/Paths.h"
#include "Templates/UnrealTemplate.h"

namespace UE::AppShortcuts::Private
{
	FString DefaultStorePath()
	{
		return FPaths::Combine(FPaths::ProjectPersistentDownloadDir(), TEXT("AppShortcuts"), TEXT("shortcuts.json"));
	}

	EAppShortcutPresence ToPresence(EAppShortcutPlacement Placement)
	{
		return static_cast<EAppShortcutPresence>(static_cast<uint8>(Placement) & 0x3);
	}
}

UAppShortcutsSubsystem::UAppShortcutsSubsystem() = default;
UAppShortcutsSubsystem::~UAppShortcutsSubsystem() = default;

UAppShortcutsSubsystem* UAppShortcutsSubsystem::Get()
{
	return GEngine ? GEngine->GetEngineSubsystem<UAppShortcutsSubsystem>() : nullptr;
}

void UAppShortcutsSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);

	Store = MakeShared<FAppShortcutStore>(UE::AppShortcuts::Private::DefaultStorePath());
	Store->Load();
	HeldResults = Store->GetUndelivered();
	Platform = CreateAppShortcutsPlatform();

	// The Android outbox may hold results produced while the game was backgrounded or dead.
	ForegroundHandle = FCoreDelegates::ApplicationHasEnteredForegroundDelegate.AddLambda([]()
	{
		UE::AppShortcuts::NotifyEventsAvailable();
	});
	TickHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateUObject(this, &UAppShortcutsSubsystem::OnTick));

	Pump();
}

void UAppShortcutsSubsystem::Deinitialize()
{
	FTSTicker::RemoveTicker(TickHandle);
	FCoreDelegates::ApplicationHasEnteredForegroundDelegate.Remove(ForegroundHandle);
	Platform.Reset();
	Store.Reset();
	Super::Deinitialize();
}

FString UAppShortcutsSubsystem::RequestAdd(const FAppShortcutRequest& InRequest)
{
	using namespace UE::AppShortcuts;

	FAppShortcutRequest Request = InRequest;
	Request.Id = Request.Id.IsEmpty() ? GenerateId() : NormalizeId(Request.Id);

	const UAppShortcutsSettings* Settings = GetDefault<UAppShortcutsSettings>();
	const FString Invalid = ValidateRequest(Request, Settings->AllowedLinkPrefixes);
	if (!Invalid.IsEmpty() || !Platform || !Store)
	{
		UE_LOGF(LogAppShortcuts, Warning, "RequestAdd %ls rejected: %ls", *Request.Id, Invalid.IsEmpty() ? TEXT("not_initialized") : *Invalid);
		QueueFailure(Request.Id, Request.GetPlacement(), EAppShortcutOutcome::InvalidRequest, Invalid.IsEmpty() ? TEXT("not_initialized") : Invalid);
		return Request.Id;
	}

	if (IsRequestPending(Request.Id, TEXT("RequestAdd")))
	{
		QueueFailure(Request.Id, Request.GetPlacement(), EAppShortcutOutcome::InvalidRequest, TEXT("request_pending"));
		return Request.Id;
	}

	const EAppShortcutPlacement Remaining = ApplyLongPressCap(Request.Id, Request.GetPlacement());
	if (Remaining == EAppShortcutPlacement::None)
	{
		return Request.Id;
	}
	Request.Placement = static_cast<uint8>(Remaining);

	// Recorded before the OS call, so a result that resolves in a later process still finds its entry.
	const FAppShortcutStore Rollback = *Store;
	Store->BeginRequest(Request, FDateTime::UtcNow());
	if (!SaveStore())
	{
		// Asking the OS anyway could pin a shortcut whose result no future process can match to a record.
		*Store = Rollback;
		QueueFailure(Request.Id, Remaining, EAppShortcutOutcome::Error, TEXT("store_write_failed"));
		return Request.Id;
	}
	Platform->RequestAdd(Request);
	return Request.Id;
}

bool UAppShortcutsSubsystem::IsRequestPending(const FString& Id, const TCHAR* Operation)
{
	ExpireStalePending();
	if (!Store->HasPending(Id))
	{
		return false;
	}
	// Results match by id and placement, not by attempt, so anything else on this id would race the request still in
	// flight: a second request's snapshot, an update the add then overwrites, or a removal the add then re-creates.
	UE_LOGF(LogAppShortcuts, Warning, "%ls %ls rejected: request_pending", Operation, *Id);
	return true;
}

void UAppShortcutsSubsystem::ExpireStalePending()
{
	// Well past the longest the platform takes to resolve (the background cap). A request carried over from an earlier
	// run also waits for this run to collect any result the device kept for it, which takes at most the cap.
	const FTimespan Cap = FTimespan::FromMilliseconds(GetDefault<UAppShortcutsSettings>()->BackgroundCapMs);
	const FDateTime Now = FDateTime::UtcNow();
	const FDateTime Cutoff = Now - FTimespan::FromHours(1) - Cap;
	const FDateTime LoadCutoff = Now - FTimespan::FromMinutes(5) - Cap;
	if (Store->FindStalePending(Cutoff, LoadCutoff).IsEmpty())
	{
		return;
	}
	// A result the platform already holds must win over a guess.
	PollPlatform();

	TArray<FAppShortcutResult> Results;
	for (const TPair<FString, EAppShortcutPlacement>& Stale : Store->FindStalePending(Cutoff, LoadCutoff))
	{
		// A lost result may have been a success, so the OS decides rather than assuming failure; if it can't tell yet, ask again later.
		const EAppShortcutPresence Presence = Platform->GetPresence(Stale.Key);
		if (Presence == EAppShortcutPresence::Unknown)
		{
			continue;
		}
		UE_LOGF(LogAppShortcuts, Warning, "Request %ls got no result; resolving it from what the OS shows", *Stale.Key);
		const FAppShortcutRecord* Existing = Store->Find(Stale.Key);
		const EAppShortcutPlacement Confirmed = Existing ? Existing->GetPlacement() : EAppShortcutPlacement::None;
		for (EAppShortcutPlacement Placement : MakeFlagsRange(Stale.Value))
		{
			// For a re-add of a confirmed placement, presence only shows the old shortcut, not that the new values reached
			// it, so it resolves as a failure and the record keeps the values the OS is known to have. Presence can't tell
			// the home id from a long-press copy dragged to the home screen; either is a home-screen shortcut for this id.
			const bool bPresent = !EnumHasAnyFlags(Confirmed, Placement) && (static_cast<uint8>(Presence) & static_cast<uint8>(Placement)) != 0;
			FAppShortcutResult& Result = Results.AddDefaulted_GetRef();
			Result.Id = Stale.Key;
			Result.Placement = static_cast<uint8>(Placement);
			Result.Outcome = bPresent ? EAppShortcutOutcome::Added : EAppShortcutOutcome::TimedOut;
			Result.Detail = bPresent ? TEXT("no_result_present") : TEXT("no_result");
		}
	}
	ApplyResults(MoveTemp(Results));
}

EAppShortcutPlacement UAppShortcutsSubsystem::ApplyLongPressCap(const FString& Id, EAppShortcutPlacement Placement)
{
	const UAppShortcutsSettings* Settings = GetDefault<UAppShortcutsSettings>();
	if (!EnumHasAnyFlags(Placement, EAppShortcutPlacement::LongPress) || Settings->MaxLongPressShortcuts <= 0)
	{
		return Placement;
	}
	// Re-adding an id that already has its long-press entry replaces that entry, so it takes no new slot.
	const FAppShortcutRecord* Existing = Store->Find(Id);
	if (Existing && EnumHasAnyFlags(Existing->GetPlacement(), EAppShortcutPlacement::LongPress))
	{
		return Placement;
	}
	if (Store->CountWithPlacement(EAppShortcutPlacement::LongPress, Id) < Settings->MaxLongPressShortcuts)
	{
		return Placement;
	}

	if (Settings->LongPressOverflow == EAppShortcutLongPressOverflow::ReplaceOldest)
	{
		if (const FAppShortcutRecord* Oldest = Store->FindOldestWithPlacement(EAppShortcutPlacement::LongPress, Id))
		{
			const FString OldestId = Oldest->Id;
			// A long-press-only record goes entirely, as in RemoveShortcut, so a home-screen copy pinned under the .lp id is not orphaned; one that also holds HomeScreen keeps it.
			const EAppShortcutPlacement Evict = Oldest->GetPlacement() == EAppShortcutPlacement::LongPress
				? EAppShortcutPlacement::HomeScreen | EAppShortcutPlacement::LongPress
				: EAppShortcutPlacement::LongPress;
			// One eviction per add, so a lowered cap trims players' shortcuts gradually rather than several at once. If the
			// add's save then fails, the eviction stands and the add reports store_write_failed; the slot stays free for a retry.
			if (Platform->Remove(OldestId, Evict))
			{
				UE_LOGF(LogAppShortcuts, Log, "Replacing oldest long-press shortcut %ls with %ls", *OldestId, *Id);
				Store->RemovePlacements(OldestId, Evict);
				SaveStore();
				return Placement;
			}
		}
	}

	FAppShortcutResult Result;
	Result.Id = Id;
	Result.Outcome = EAppShortcutOutcome::LimitReached;
	Result.Placement = static_cast<uint8>(EAppShortcutPlacement::LongPress);
	Result.Detail = TEXT("plugin_long_press_cap");
	QueueResult(MoveTemp(Result));
	return Placement & ~EAppShortcutPlacement::LongPress;
}

TArray<FAppShortcutRecord> UAppShortcutsSubsystem::GetShortcuts() const
{
	return Store ? Store->GetActive() : TArray<FAppShortcutRecord>();
}

EAppShortcutPresence UAppShortcutsSubsystem::GetPresence(const FString& InId) const
{
	const FString Id = UE::AppShortcuts::NormalizeId(InId);
	if (!Store || !Platform || !Store->Find(Id))
	{
		return EAppShortcutPresence::None;
	}
	return Platform->GetPresence(Id);
}

EAppShortcutAvailability UAppShortcutsSubsystem::GetAvailability(int32 Placement) const
{
	const EAppShortcutPlacement Placements = static_cast<EAppShortcutPlacement>(Placement & 0x3);
	if (!Platform || Placements == EAppShortcutPlacement::None)
	{
		return EAppShortcutAvailability::Unsupported;
	}
	EAppShortcutAvailability Worst = EAppShortcutAvailability::Available;
	for (EAppShortcutPlacement Single : MakeFlagsRange(Placements))
	{
		Worst = FMath::Max(Worst, Platform->GetAvailability(Single));
	}
	return Worst;
}

bool UAppShortcutsSubsystem::UpdateShortcut(const FString& InId, int64 NewIconVersion, const FAppShortcutIcon& Icon, const FText& NewLabel)
{
	using namespace UE::AppShortcuts;
	const FString Id = NormalizeId(InId);

	// Pending check first: resolving a stale request can prune entries and move the one Find would point at.
	if (!Store || !Platform || IsRequestPending(Id, TEXT("UpdateShortcut")))
	{
		return false;
	}
	const FAppShortcutRecord* Existing = Store->Find(Id);
	if (!Existing)
	{
		return false;
	}
	if (NewIconVersion < 0 || NewIconVersion > MAX_uint32 || !IsValidResourceName(Icon.ResourceName) || !IsAllowedImage(Icon.ImageData)
		|| (!NewLabel.IsEmpty() && !IsValidLabel(NewLabel.ToString())))
	{
		UE_LOGF(LogAppShortcuts, Warning, "UpdateShortcut %ls rejected: invalid input", *Id);
		return false;
	}

	FAppShortcutRecord Updated = *Existing;
	Updated.IconVersion = NewIconVersion;
	if (!NewLabel.IsEmpty())
	{
		Updated.Label = NewLabel;
	}
	if (!Platform->Update(Updated, Icon))
	{
		UE_LOGF(LogAppShortcuts, Warning, "UpdateShortcut %ls: OS update failed", *Id);
		return false;
	}
	Store->Update(Id, NewIconVersion, NewLabel, FDateTime::UtcNow());
	// The OS already changed (on iOS, on the main queue moments later), so a save failure is not reported: the change
	// can't be rolled back reliably, the in-memory record is right, and the next successful save writes it.
	SaveStore();
	return true;
}

bool UAppShortcutsSubsystem::RemoveShortcut(const FString& InId)
{
	// The OS id must be built from the canonical form; the store would match any casing, the OS only the exact one.
	const FString Id = UE::AppShortcuts::NormalizeId(InId);
	if (!Store || !Platform || !Store->Find(Id) || IsRequestPending(Id, TEXT("RemoveShortcut")))
	{
		return false;
	}
	// Both placements regardless of the record: a long-press entry dragged to the home screen is pinned under the .lp id.
	if (!Platform->Remove(Id, EAppShortcutPlacement::HomeScreen | EAppShortcutPlacement::LongPress))
	{
		UE_LOGF(LogAppShortcuts, Warning, "RemoveShortcut %ls: OS removal failed", *Id);
		return false;
	}
	Store->Remove(Id);
	// As in UpdateShortcut: the OS removal already happened, so a failed save is caught up by the next one.
	SaveStore();
	return true;
}

TOptional<FAppShortcutLaunch> UAppShortcutsSubsystem::GetColdStartLaunch() const
{
	return ColdStartLaunch;
}

bool UAppShortcutsSubsystem::TryGetColdStartLaunch(FAppShortcutLaunch& OutLaunch) const
{
	if (ColdStartLaunch.IsSet())
	{
		OutLaunch = ColdStartLaunch.GetValue();
		return true;
	}
	return false;
}

void UAppShortcutsSubsystem::Pump()
{
	PollPlatform();
	// Here, not only on calls for an id, so a lost request resolves even if the game never asks about it again.
	if (Platform && Store)
	{
		ExpireStalePending();
	}
	LastPumpSeconds = FPlatformTime::Seconds();
	Flush();
}

void UAppShortcutsSubsystem::PollPlatform()
{
	if (!Platform)
	{
		return;
	}
	TArray<FAppShortcutResult> Results;
	TArray<FAppShortcutLaunch> Launches;
	const int64 ThroughSeq = Platform->Poll(Store ? Store->GetResultSeq() : 0, Results, Launches);

	ApplyResults(MoveTemp(Results), ThroughSeq);
	for (FAppShortcutLaunch& Launch : Launches)
	{
		UE_LOGF(LogAppShortcuts, Log, "Launch from shortcut %ls (source %d, cold %d)", *Launch.Id, static_cast<int32>(Launch.Source), Launch.bColdStart);
		if (Launch.bColdStart && !ColdStartLaunch.IsSet())
		{
			ColdStartLaunch = Launch;
		}
		HeldLaunches.Add(MoveTemp(Launch));
	}
}

void UAppShortcutsSubsystem::ApplyResults(TArray<FAppShortcutResult>&& Results, int64 ThroughSeq)
{
	const bool bNewSeq = Store && ThroughSeq > Store->GetResultSeq();
	if (Results.IsEmpty() && !bNewSeq)
	{
		// Only repeats are queued (a lost acknowledgement, or a save that failed and has since succeeded).
		AcknowledgeSavedResults(ThroughSeq);
		return;
	}
	const FDateTime Now = FDateTime::UtcNow();
	for (FAppShortcutResult& Result : Results)
	{
		if (Store && !Store->ApplyResult(Result, Now))
		{
			// Still reported: analytics wants the outcome even if the game removed the record meanwhile.
			UE_LOGF(LogAppShortcuts, Log, "Result for %ls placement %d matches no pending request; record unchanged", *Result.Id, Result.Placement);
		}
		QueueResult(MoveTemp(Result));
	}
	if (bNewSeq)
	{
		Store->SetResultSeq(ThroughSeq);
	}
	SaveStore();
	AcknowledgeSavedResults(ThroughSeq);
}

void UAppShortcutsSubsystem::AcknowledgeSavedResults(int64 ThroughSeq)
{
	// Never past what is on disk: a process death before the save must find the results still queued on the platform,
	// and one after it skips them by the saved sequence.
	const int64 Saved = Store ? FMath::Min(ThroughSeq, Store->GetSavedResultSeq()) : 0;
	if (Platform && Saved > 0)
	{
		Platform->AcknowledgeResults(Saved);
	}
}

void UAppShortcutsSubsystem::QueueResult(FAppShortcutResult&& Result)
{
	UE_LOGF(LogAppShortcuts, Log, "Result %ls placement %d: %ls%ls%ls (%lld ms) %ls",
		*Result.Id, Result.Placement, *UEnum::GetValueAsString(Result.Outcome),
		Result.bCorrection ? TEXT(" [correction]") : TEXT(""), Result.bAfterRestart ? TEXT(" [after restart]") : TEXT(""),
		Result.LatencyMs, *Result.Detail);
	HeldResults.Add(MoveTemp(Result));
}

void UAppShortcutsSubsystem::QueueFailure(const FString& Id, EAppShortcutPlacement Placement, EAppShortcutOutcome Outcome, const FString& Detail)
{
	const EAppShortcutPlacement Valid = Placement & (EAppShortcutPlacement::HomeScreen | EAppShortcutPlacement::LongPress);
	if (Valid == EAppShortcutPlacement::None)
	{
		FAppShortcutResult Result;
		Result.Id = Id;
		Result.Outcome = Outcome;
		Result.Detail = Detail;
		QueueResult(MoveTemp(Result));
		return;
	}
	for (EAppShortcutPlacement Single : MakeFlagsRange(Valid))
	{
		FAppShortcutResult Result;
		Result.Id = Id;
		Result.Outcome = Outcome;
		Result.Placement = static_cast<uint8>(Single);
		Result.Detail = Detail;
		QueueResult(MoveTemp(Result));
	}
}

void UAppShortcutsSubsystem::Flush()
{
	// Held until someone listens, so a game that binds late in startup still sees what happened before.
	// A listener that pumps from its callback must not rebroadcast this batch; what it queues goes out on the next flush.
	if (!bFlushingResults && !HeldResults.IsEmpty() && (OnResult.IsBound() || OnResultBP.IsBound()))
	{
		TGuardValue<bool> FlushingGuard(bFlushingResults, true);
		// Copied, not moved: a listener that calls back in (RequestAdd) saves the store, which must still hold the rest of
		// the batch. Results it queues land after these.
		const TArray<FAppShortcutResult> Results = HeldResults;
		for (const FAppShortcutResult& Result : Results)
		{
			OnResult.Broadcast(Result);
			OnResultBP.Broadcast(Result);
		}
		HeldResults.RemoveAt(0, Results.Num());
		// If this save fails, the saved copies are delivered again after a restart: at least once, never lost.
		if (Store && !Store->GetUndelivered().IsEmpty())
		{
			SaveStore();
		}
	}
	if (!HeldLaunches.IsEmpty() && (OnLaunch.IsBound() || OnLaunchBP.IsBound()))
	{
		TArray<FAppShortcutLaunch> Launches = MoveTemp(HeldLaunches);
		HeldLaunches.Reset();
		for (const FAppShortcutLaunch& Launch : Launches)
		{
			OnLaunch.Broadcast(Launch);
			OnLaunchBP.Broadcast(Launch);
		}
	}
}

bool UAppShortcutsSubsystem::OnTick(float DeltaTime)
{
	// The periodic pump catches what no event announces: a request going stale, or a drain that failed and left results queued.
	if (UE::AppShortcuts::ConsumeEventsAvailable() || FPlatformTime::Seconds() - LastPumpSeconds >= PeriodicPumpSeconds)
	{
		Pump();
	}
	else if (!HeldResults.IsEmpty() || !HeldLaunches.IsEmpty())
	{
		Flush();
	}
	return true;
}

bool UAppShortcutsSubsystem::SaveStore()
{
	if (!Store)
	{
		return false;
	}
	Store->SetUndelivered(HeldResults);
	return Store->Save();
}

void UAppShortcutsSubsystem::SetPlatformForTesting(TSharedPtr<IAppShortcutsPlatform> InPlatform, const FString& StorePath)
{
	Platform = MoveTemp(InPlatform);
	Store = MakeShared<FAppShortcutStore>(StorePath);
	Store->Load();
	HeldResults = Store->GetUndelivered();
	HeldLaunches.Reset();
	ColdStartLaunch.Reset();
}

#if !UE_BUILD_SHIPPING
void UAppShortcutsSubsystem::SimulateResult(const FAppShortcutResult& Result)
{
	ApplyResults(TArray<FAppShortcutResult>({ Result }));
}

namespace UE::AppShortcuts::Private
{
	FAutoConsoleCommand SimulateCommand(
		TEXT("AppShortcuts.Simulate"),
		TEXT("AppShortcuts.Simulate <Outcome> <Id> [home|lp] [correction] - inject an OnResult as if the platform produced it"),
		FConsoleCommandWithArgsDelegate::CreateLambda([](const TArray<FString>& Args)
		{
			UAppShortcutsSubsystem* Subsystem = UAppShortcutsSubsystem::Get();
			const int64 Outcome = Args.Num() >= 2 ? StaticEnum<EAppShortcutOutcome>()->GetValueByNameString(Args[0]) : INDEX_NONE;
			if (!Subsystem || Outcome == INDEX_NONE)
			{
				UE_LOGF(LogAppShortcuts, Display, "Usage: AppShortcuts.Simulate <Added|NotAdded|TimedOut|Blocked|...> <Id> [home|lp] [correction]");
				return;
			}
			FAppShortcutResult Result;
			Result.Outcome = static_cast<EAppShortcutOutcome>(Outcome);
			Result.Id = UE::AppShortcuts::NormalizeId(Args[1]);
			Result.Placement = static_cast<uint8>(Args.IsValidIndex(2) && Args[2] == TEXT("lp") ? EAppShortcutPlacement::LongPress : EAppShortcutPlacement::HomeScreen);
			Result.bCorrection = Args.Contains(TEXT("correction"));
			Result.Detail = TEXT("simulated");
			Subsystem->SimulateResult(Result);
		}));

	FAutoConsoleCommand AddCommand(
		TEXT("AppShortcuts.Add"),
		TEXT("AppShortcuts.Add <Link> [Label] [home|lp|both] [Id] - request a shortcut"),
		FConsoleCommandWithArgsDelegate::CreateLambda([](const TArray<FString>& Args)
		{
			UAppShortcutsSubsystem* Subsystem = UAppShortcutsSubsystem::Get();
			if (!Subsystem || Args.IsEmpty())
			{
				UE_LOGF(LogAppShortcuts, Display, "Usage: AppShortcuts.Add <Link> [Label] [home|lp|both] [Id]");
				return;
			}
			FAppShortcutRequest Request;
			Request.Link = Args[0];
			Request.Label = FText::FromString(Args.IsValidIndex(1) ? Args[1] : TEXT("Shortcut"));
			const FString Where = Args.IsValidIndex(2) ? Args[2] : TEXT("home");
			Request.Placement = static_cast<uint8>(Where == TEXT("lp") ? EAppShortcutPlacement::LongPress
				: Where == TEXT("both") ? EAppShortcutPlacement::HomeScreen | EAppShortcutPlacement::LongPress
				: EAppShortcutPlacement::HomeScreen);
			Request.Id = Args.IsValidIndex(3) ? Args[3] : FString();
			const FString Id = Subsystem->RequestAdd(Request);
			UE_LOGF(LogAppShortcuts, Display, "Requested %ls", *Id);
		}));

	FAutoConsoleCommand ListCommand(
		TEXT("AppShortcuts.List"),
		TEXT("AppShortcuts.List - log the plugin's shortcut list with OS presence"),
		FConsoleCommandDelegate::CreateLambda([]()
		{
			if (UAppShortcutsSubsystem* Subsystem = UAppShortcutsSubsystem::Get())
			{
				for (const FAppShortcutRecord& Record : Subsystem->GetShortcuts())
				{
					UE_LOGF(LogAppShortcuts, Display, "%ls v%lld placement %d presence %ls link %ls", *Record.Id, Record.IconVersion, Record.Placement,
						*UEnum::GetValueAsString(Subsystem->GetPresence(Record.Id)), *Record.Link);
				}
			}
		}));

	FAutoConsoleCommand RemoveCommand(
		TEXT("AppShortcuts.Remove"),
		TEXT("AppShortcuts.Remove <Id>"),
		FConsoleCommandWithArgsDelegate::CreateLambda([](const TArray<FString>& Args)
		{
			UAppShortcutsSubsystem* Subsystem = UAppShortcutsSubsystem::Get();
			if (Subsystem && !Args.IsEmpty())
			{
				UE_LOGF(LogAppShortcuts, Display, "Remove %ls: %d", *Args[0], Subsystem->RemoveShortcut(Args[0]));
			}
		}));
}
#endif
