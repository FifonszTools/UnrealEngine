// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AppShortcutsPlatform.h"
#include "AppShortcutsSettings.h"
#include "AppShortcutsSubsystem.h"
#include "AppShortcutsValidation.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/EnumRange.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "UObject/StrongObjectPtr.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::AppShortcuts::Tests
{
	constexpr EAutomationTestFlags SubsystemTestFlags = EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter;

	/** Resolves every placement with NextOutcome; records what it was asked to do. */
	class FFakePlatform final : public IAppShortcutsPlatform
	{
	public:
		EAppShortcutOutcome NextOutcome = EAppShortcutOutcome::Added;
		bool bUpdateSucceeds = true;
		bool bRemoveSucceeds = true;
		TArray<FString> Requested;
		TArray<EAppShortcutPlacement> RequestedPlacements;
		TArray<TPair<FString, EAppShortcutPlacement>> Removed;
		TArray<FAppShortcutResult> Queued;
		TArray<FAppShortcutLaunch> QueuedLaunches;
		/** Results survive until acknowledged, numbered like Android's outbox. */
		bool bDurable = false;
		bool bDropAcks = false;
		int64 NextSeq = 1;
		TArray<TPair<int64, FAppShortcutResult>> Durable;
		TArray<int64> PolledAfter;
		TArray<int64> Acked;

		virtual void RequestAdd(const FAppShortcutRequest& Request) override
		{
			Requested.Add(Request.Id);
			RequestedPlacements.Add(Request.GetPlacement());
			for (EAppShortcutPlacement Placement : MakeFlagsRange(Request.GetPlacement()))
			{
				FAppShortcutResult Result;
				Result.Id = Request.Id;
				Result.Outcome = NextOutcome;
				Result.Placement = static_cast<uint8>(Placement);
				Queue(MoveTemp(Result));
			}
		}
		void Queue(FAppShortcutResult&& Result)
		{
			if (bDurable)
			{
				Durable.Emplace(NextSeq++, MoveTemp(Result));
			}
			else
			{
				Queued.Add(MoveTemp(Result));
			}
		}
		EAppShortcutPresence Presence = EAppShortcutPresence::HomeScreen;
		virtual EAppShortcutPresence GetPresence(const FString& Id) const override { return Presence; }
		EAppShortcutAvailability HomeAvailability = EAppShortcutAvailability::Available;
		EAppShortcutAvailability LongPressAvailability = EAppShortcutAvailability::Available;
		mutable TArray<EAppShortcutPlacement> AvailabilityQueries;
		virtual EAppShortcutAvailability GetAvailability(EAppShortcutPlacement Placement) const override
		{
			AvailabilityQueries.Add(Placement);
			return Placement == EAppShortcutPlacement::HomeScreen ? HomeAvailability : LongPressAvailability;
		}
		virtual bool Update(const FAppShortcutRecord& Record, const FAppShortcutIcon& Icon) override { return bUpdateSucceeds; }
		virtual bool Remove(const FString& Id, EAppShortcutPlacement Placements) override
		{
			Removed.Emplace(Id, Placements);
			return bRemoveSucceeds;
		}
		virtual int64 Poll(int64 AfterSeq, TArray<FAppShortcutResult>& OutResults, TArray<FAppShortcutLaunch>& OutLaunches) override
		{
			PolledAfter.Add(AfterSeq);
			OutResults.Append(MoveTemp(Queued));
			Queued.Reset();
			OutLaunches.Append(MoveTemp(QueuedLaunches));
			QueuedLaunches.Reset();
			int64 Highest = 0;
			for (const TPair<int64, FAppShortcutResult>& Entry : Durable)
			{
				Highest = FMath::Max(Highest, Entry.Key);
				if (Entry.Key > AfterSeq)
				{
					OutResults.Add(Entry.Value);
				}
			}
			return Highest;
		}
		virtual void AcknowledgeResults(int64 ThroughSeq) override
		{
			Acked.Add(ThroughSeq);
			if (!bDropAcks)
			{
				Durable.RemoveAll([ThroughSeq](const TPair<int64, FAppShortcutResult>& Entry) { return Entry.Key <= ThroughSeq; });
			}
		}
	};

	/** A standalone subsystem (not the engine's) with a fake backend and test settings, restored on destruction. */
	struct FHarness
	{
		TStrongObjectPtr<UAppShortcutsSubsystem> Subsystem;
		TSharedRef<FFakePlatform> Platform = MakeShared<FFakePlatform>();
		TArray<FAppShortcutResult> Results;
		FString StorePath;

		FHarness()
			: Subsystem(NewObject<UAppShortcutsSubsystem>())
			, StorePath(FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("AppShortcuts"), FGuid::NewGuid().ToString() + TEXT(".json")))
		{
			// The settings default object is shared; automation runs on the game thread with no shortcut launch being handled.
			UAppShortcutsSettings* Settings = GetMutableDefault<UAppShortcutsSettings>();
			SavedPrefixes = Settings->AllowedLinkPrefixes;
			SavedMax = Settings->MaxLongPressShortcuts;
			SavedOverflow = Settings->LongPressOverflow;
			SavedCapMs = Settings->BackgroundCapMs;
			Settings->AllowedLinkPrefixes = { TEXT("game://") };
			Settings->MaxLongPressShortcuts = 0;
			Settings->LongPressOverflow = EAppShortcutLongPressOverflow::Reject;
			Subsystem->SetPlatformForTesting(Platform, StorePath);
		}

		~FHarness()
		{
			UAppShortcutsSettings* Settings = GetMutableDefault<UAppShortcutsSettings>();
			Settings->AllowedLinkPrefixes = SavedPrefixes;
			Settings->MaxLongPressShortcuts = SavedMax;
			Settings->LongPressOverflow = SavedOverflow;
			Settings->BackgroundCapMs = SavedCapMs;
			IFileManager::Get().Delete(*StorePath);
		}

		void Bind()
		{
			Subsystem->OnResult.AddLambda([this](const FAppShortcutResult& Result) { Results.Add(Result); });
		}

		FString Add(const FString& Id, EAppShortcutPlacement Placement, const TCHAR* Link = TEXT("game://island/1"))
		{
			FAppShortcutRequest Request;
			Request.Id = Id;
			Request.Label = FText::FromString(TEXT("Island"));
			Request.Link = Link;
			Request.Placement = static_cast<uint8>(Placement);
			return Subsystem->RequestAdd(Request);
		}

	private:
		TArray<FString> SavedPrefixes;
		int32 SavedMax = 0;
		EAppShortcutLongPressOverflow SavedOverflow = EAppShortcutLongPressOverflow::Reject;
		int32 SavedCapMs = 0;
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsSubsystemInvalidTest, "AppShortcuts.Subsystem.InvalidRequest", UE::AppShortcuts::Tests::SubsystemTestFlags)
bool FAppShortcutsSubsystemInvalidTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	FHarness H;
	H.Bind();
	AddExpectedMessage(TEXT("rejected: link_not_allowed"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

	const FString Id = H.Add(TEXT(""), EAppShortcutPlacement::HomeScreen | EAppShortcutPlacement::LongPress, TEXT("https://evil.example/"));
	TestTrue(TEXT("generated id returned"), UE::AppShortcuts::IsValidId(Id));
	TestEqual(TEXT("not delivered inside the call"), H.Results.Num(), 0);
	TestEqual(TEXT("platform not called"), H.Platform->Requested.Num(), 0);

	H.Subsystem->Pump();
	if (TestEqual(TEXT("one result per placement"), H.Results.Num(), 2))
	{
		for (const FAppShortcutResult& Result : H.Results)
		{
			TestEqual(TEXT("outcome"), Result.Outcome, EAppShortcutOutcome::InvalidRequest);
			TestEqual(TEXT("id"), Result.Id, Id);
			TestEqual(TEXT("detail"), Result.Detail, FString(TEXT("link_not_allowed")));
		}
		TestNotEqual(TEXT("placements differ"), H.Results[0].GetPlacement(), H.Results[1].GetPlacement());
		TestEqual(TEXT("both placements covered"), H.Results[0].GetPlacement() | H.Results[1].GetPlacement(),
			EAppShortcutPlacement::HomeScreen | EAppShortcutPlacement::LongPress);
	}
	TestEqual(TEXT("nothing listed"), H.Subsystem->GetShortcuts().Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsSubsystemHoldTest, "AppShortcuts.Subsystem.HoldUntilBound", UE::AppShortcuts::Tests::SubsystemTestFlags)
bool FAppShortcutsSubsystemHoldTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	FHarness H;
	H.Add(TEXT("a"), EAppShortcutPlacement::HomeScreen);
	H.Subsystem->Pump();
	TestEqual(TEXT("store applied even with no listener"), H.Subsystem->GetShortcuts().Num(), 1);

	FAppShortcutLaunch Launch;
	Launch.Id = TEXT("a");
	Launch.bColdStart = true;
	H.Platform->QueuedLaunches.Add(Launch);
	H.Subsystem->Pump();
	TestTrue(TEXT("cold start launch recorded"), H.Subsystem->GetColdStartLaunch().IsSet());

	H.Bind();
	int32 Launches = 0;
	H.Subsystem->OnLaunch.AddLambda([&Launches](const FAppShortcutLaunch&) { ++Launches; });
	H.Subsystem->Pump();
	TestEqual(TEXT("held result flushed to first binder"), H.Results.Num(), 1);
	TestEqual(TEXT("held launch flushed"), Launches, 1);
	H.Subsystem->Pump();
	TestEqual(TEXT("flushed exactly once"), H.Results.Num(), 1);
	TestEqual(TEXT("launch flushed once"), Launches, 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsSubsystemCapTest, "AppShortcuts.Subsystem.LongPressCap", UE::AppShortcuts::Tests::SubsystemTestFlags)
bool FAppShortcutsSubsystemCapTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	FHarness H;
	H.Bind();
	UAppShortcutsSettings* Settings = GetMutableDefault<UAppShortcutsSettings>();
	Settings->MaxLongPressShortcuts = 2;

	H.Add(TEXT("a"), EAppShortcutPlacement::LongPress);
	H.Subsystem->Pump();
	H.Add(TEXT("b"), EAppShortcutPlacement::LongPress);
	H.Subsystem->Pump();
	H.Results.Reset();

	H.Add(TEXT("c"), EAppShortcutPlacement::LongPress | EAppShortcutPlacement::HomeScreen);
	H.Subsystem->Pump();
	TestEqual(TEXT("two results"), H.Results.Num(), 2);
	const FAppShortcutResult* Limit = H.Results.FindByPredicate([](const FAppShortcutResult& R) { return R.Outcome == EAppShortcutOutcome::LimitReached; });
	if (TestNotNull(TEXT("LimitReached for the long-press placement"), Limit))
	{
		TestEqual(TEXT("placement"), Limit->GetPlacement(), EAppShortcutPlacement::LongPress);
	}
	if (TestEqual(TEXT("three requests forwarded"), H.Platform->Requested.Num(), 3))
	{
		TestEqual(TEXT("home screen still requested"), H.Platform->Requested.Last(), FString(TEXT("c")));
		TestEqual(TEXT("only the home screen forwarded"), H.Platform->RequestedPlacements.Last(), EAppShortcutPlacement::HomeScreen);
	}

	// Lowered below the current count: an id that already holds its entry still replaces it in place.
	Settings->MaxLongPressShortcuts = 1;
	H.Add(TEXT("a"), EAppShortcutPlacement::LongPress);
	H.Results.Reset();
	H.Subsystem->Pump();
	if (TestEqual(TEXT("one re-add result"), H.Results.Num(), 1))
	{
		TestEqual(TEXT("re-adding an id that holds its entry is not capped"), H.Results[0].Outcome, EAppShortcutOutcome::Added);
	}
	Settings->MaxLongPressShortcuts = 2;

	Settings->LongPressOverflow = EAppShortcutLongPressOverflow::ReplaceOldest;
	H.Results.Reset();
	H.Add(TEXT("d"), EAppShortcutPlacement::LongPress);
	H.Subsystem->Pump();
	if (TestEqual(TEXT("one platform removal"), H.Platform->Removed.Num(), 1))
	{
		TestEqual(TEXT("oldest removed"), H.Platform->Removed[0].Key, FString(TEXT("a")));
		TestEqual(TEXT("long-press-only record removed at both placements"), H.Platform->Removed[0].Value, EAppShortcutPlacement::HomeScreen | EAppShortcutPlacement::LongPress);
	}
	if (TestEqual(TEXT("one result for d"), H.Results.Num(), 1))
	{
		TestEqual(TEXT("d added"), H.Results[0].Outcome, EAppShortcutOutcome::Added);
	}
	TestFalse(TEXT("a dropped from the list"), H.Subsystem->GetShortcuts().ContainsByPredicate([](const FAppShortcutRecord& R) { return R.Id == TEXT("a"); }));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsSubsystemReplaceOldestTest, "AppShortcuts.Subsystem.ReplaceOldest", UE::AppShortcuts::Tests::SubsystemTestFlags)
bool FAppShortcutsSubsystemReplaceOldestTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	FHarness H;
	H.Bind();
	UAppShortcutsSettings* Settings = GetMutableDefault<UAppShortcutsSettings>();
	Settings->MaxLongPressShortcuts = 1;
	Settings->LongPressOverflow = EAppShortcutLongPressOverflow::ReplaceOldest;

	H.Add(TEXT("a"), EAppShortcutPlacement::HomeScreen | EAppShortcutPlacement::LongPress);
	H.Subsystem->Pump();
	H.Add(TEXT("b"), EAppShortcutPlacement::LongPress);
	H.Subsystem->Pump();
	if (TestEqual(TEXT("one platform removal"), H.Platform->Removed.Num(), 1))
	{
		TestEqual(TEXT("oldest removed"), H.Platform->Removed[0].Key, FString(TEXT("a")));
		TestEqual(TEXT("a record holding the home screen loses only its long-press entry"), H.Platform->Removed[0].Value, EAppShortcutPlacement::LongPress);
	}
	TestTrue(TEXT("a kept with its home screen placement"), H.Subsystem->GetShortcuts().ContainsByPredicate([](const FAppShortcutRecord& R)
	{
		return R.Id == TEXT("a") && R.GetPlacement() == EAppShortcutPlacement::HomeScreen;
	}));

	// Re-add b and keep its result in flight: an eviction now would be undone when that result lands.
	H.Add(TEXT("b"), EAppShortcutPlacement::LongPress);
	H.Platform->Queued.Reset();
	H.Results.Reset();
	H.Add(TEXT("c"), EAppShortcutPlacement::LongPress);
	H.Subsystem->Pump();
	TestEqual(TEXT("entry with a pending re-add not evicted"), H.Platform->Removed.Num(), 1);
	if (TestEqual(TEXT("one result"), H.Results.Num(), 1))
	{
		TestEqual(TEXT("c capped instead"), H.Results[0].Outcome, EAppShortcutOutcome::LimitReached);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsSubsystemUpdateRemoveTest, "AppShortcuts.Subsystem.UpdateRemove", UE::AppShortcuts::Tests::SubsystemTestFlags)
bool FAppShortcutsSubsystemUpdateRemoveTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	FHarness H;
	H.Add(TEXT("a"), EAppShortcutPlacement::HomeScreen);
	H.Subsystem->Pump();
	if (!TestEqual(TEXT("setup record"), H.Subsystem->GetShortcuts().Num(), 1))
	{
		return false;
	}

	TestFalse(TEXT("unknown id"), H.Subsystem->UpdateShortcut(TEXT("nope"), 2, FAppShortcutIcon(), FText()));
	TestEqual(TEXT("unknown id presence"), H.Subsystem->GetPresence(TEXT("nope")), EAppShortcutPresence::None);
	TestEqual(TEXT("known id presence"), H.Subsystem->GetPresence(TEXT("a")), EAppShortcutPresence::HomeScreen);

	H.Platform->bUpdateSucceeds = false;
	AddExpectedMessage(TEXT("OS update failed"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	TestFalse(TEXT("OS failure"), H.Subsystem->UpdateShortcut(TEXT("a"), 2, FAppShortcutIcon(), FText()));
	TestEqual(TEXT("record untouched"), H.Subsystem->GetShortcuts()[0].IconVersion, int64(0));

	H.Platform->bUpdateSucceeds = true;
	TestTrue(TEXT("update"), H.Subsystem->UpdateShortcut(TEXT("a"), 2, FAppShortcutIcon(), FText::FromString(TEXT("New"))));
	TestEqual(TEXT("version"), H.Subsystem->GetShortcuts()[0].IconVersion, int64(2));
	TestEqual(TEXT("label"), H.Subsystem->GetShortcuts()[0].Label.ToString(), FString(TEXT("New")));

	TestFalse(TEXT("remove unknown"), H.Subsystem->RemoveShortcut(TEXT("nope")));
	H.Platform->bRemoveSucceeds = false;
	AddExpectedMessage(TEXT("OS removal failed"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	TestFalse(TEXT("OS removal failure"), H.Subsystem->RemoveShortcut(TEXT("a")));
	TestEqual(TEXT("record kept after a failed removal"), H.Subsystem->GetShortcuts().Num(), 1);

	H.Platform->bRemoveSucceeds = true;
	TestTrue(TEXT("remove"), H.Subsystem->RemoveShortcut(TEXT("a")));
	TestEqual(TEXT("both placements removed at the OS"), H.Platform->Removed.Last().Value, EAppShortcutPlacement::HomeScreen | EAppShortcutPlacement::LongPress);
	TestEqual(TEXT("list empty"), H.Subsystem->GetShortcuts().Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsSubsystemChangeWhilePendingTest, "AppShortcuts.Subsystem.ChangeWhilePending", UE::AppShortcuts::Tests::SubsystemTestFlags)
bool FAppShortcutsSubsystemChangeWhilePendingTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	FHarness H;
	AddExpectedMessage(TEXT("UpdateShortcut a rejected: request_pending"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessage(TEXT("RemoveShortcut a rejected: request_pending"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	H.Add(TEXT("a"), EAppShortcutPlacement::HomeScreen | EAppShortcutPlacement::LongPress);
	const int32 HomeIndex = H.Platform->Queued.IndexOfByPredicate([](const FAppShortcutResult& R) { return R.GetPlacement() == EAppShortcutPlacement::HomeScreen; });
	if (!TestNotEqual(TEXT("home screen result queued"), HomeIndex, int32(INDEX_NONE)))
	{
		return false;
	}
	const FAppShortcutResult HomeResult = H.Platform->Queued[HomeIndex];
	H.Platform->Queued.RemoveAt(HomeIndex);
	H.Subsystem->Pump();
	const TArray<FAppShortcutRecord> Pending = H.Subsystem->GetShortcuts();
	if (!TestEqual(TEXT("long-press record visible"), Pending.Num(), 1))
	{
		return false;
	}
	TestEqual(TEXT("long-press confirmed, home screen pending"), Pending[0].GetPlacement(), EAppShortcutPlacement::LongPress);

	// The pending add would overwrite the update, or re-create what the removal deleted.
	TestFalse(TEXT("update refused while pending"), H.Subsystem->UpdateShortcut(TEXT("a"), 5, FAppShortcutIcon(), FText::FromString(TEXT("New"))));
	TestFalse(TEXT("remove refused while pending"), H.Subsystem->RemoveShortcut(TEXT("a")));
	TestEqual(TEXT("OS not asked to remove"), H.Platform->Removed.Num(), 0);

	H.Platform->Queued.Add(HomeResult);
	H.Subsystem->Pump();
	TestTrue(TEXT("update once resolved"), H.Subsystem->UpdateShortcut(TEXT("a"), 5, FAppShortcutIcon(), FText::FromString(TEXT("New"))));
	const TArray<FAppShortcutRecord> Records = H.Subsystem->GetShortcuts();
	if (TestEqual(TEXT("one record"), Records.Num(), 1))
	{
		TestEqual(TEXT("both placements confirmed"), Records[0].GetPlacement(), EAppShortcutPlacement::HomeScreen | EAppShortcutPlacement::LongPress);
		TestEqual(TEXT("updated version"), Records[0].IconVersion, int64(5));
	}
	TestTrue(TEXT("remove once resolved"), H.Subsystem->RemoveShortcut(TEXT("a")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsSubsystemStoreWriteFailTest, "AppShortcuts.Subsystem.StoreWriteFailed", UE::AppShortcuts::Tests::SubsystemTestFlags)
bool FAppShortcutsSubsystemStoreWriteFailTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	FHarness H;
	H.Bind();
	// A regular file where the store's directory should be makes every save fail.
	const FString Blocker = FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("AppShortcuts"), FGuid::NewGuid().ToString());
	TestTrue(TEXT("blocker written"), FFileHelper::SaveStringToFile(TEXT("x"), *Blocker));
	H.Subsystem->SetPlatformForTesting(H.Platform, FPaths::Combine(Blocker, TEXT("shortcuts.json")));

	AddExpectedError(TEXT("Could not write"), EAutomationExpectedErrorFlags::Contains, 1);
	const FString Id = H.Add(TEXT("a"), EAppShortcutPlacement::HomeScreen | EAppShortcutPlacement::LongPress);
	TestEqual(TEXT("platform not called"), H.Platform->Requested.Num(), 0);
	H.Subsystem->Pump();
	if (TestEqual(TEXT("one result per placement"), H.Results.Num(), 2))
	{
		for (const FAppShortcutResult& Result : H.Results)
		{
			TestEqual(TEXT("id"), Result.Id, Id);
			TestEqual(TEXT("outcome"), Result.Outcome, EAppShortcutOutcome::Error);
			TestEqual(TEXT("detail"), Result.Detail, FString(TEXT("store_write_failed")));
		}
		TestNotEqual(TEXT("placements differ"), H.Results[0].GetPlacement(), H.Results[1].GetPlacement());
	}

	// Once writable again, a left-over pending entry for a would count against the long-press cap.
	IFileManager::Get().Delete(*Blocker);
	GetMutableDefault<UAppShortcutsSettings>()->MaxLongPressShortcuts = 1;
	H.Add(TEXT("b"), EAppShortcutPlacement::LongPress);
	if (TestEqual(TEXT("b requested"), H.Platform->Requested.Num(), 1))
	{
		TestEqual(TEXT("with its long-press placement"), H.Platform->RequestedPlacements[0], EAppShortcutPlacement::LongPress);
	}
	IFileManager::Get().DeleteDirectory(*Blocker, false, true);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsSubsystemAvailabilityTest, "AppShortcuts.Subsystem.Availability", UE::AppShortcuts::Tests::SubsystemTestFlags)
bool FAppShortcutsSubsystemAvailabilityTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	FHarness H;
	const int32 Home = static_cast<int32>(EAppShortcutPlacement::HomeScreen);
	const int32 LongPress = static_cast<int32>(EAppShortcutPlacement::LongPress);

	TestEqual(TEXT("both available"), H.Subsystem->GetAvailability(Home | LongPress), EAppShortcutAvailability::Available);
	TestEqual(TEXT("one query per placement"), H.Platform->AvailabilityQueries.Num(), 2);

	H.Platform->HomeAvailability = EAppShortcutAvailability::Blocked;
	TestEqual(TEXT("home blocked"), H.Subsystem->GetAvailability(Home), EAppShortcutAvailability::Blocked);
	TestEqual(TEXT("long-press unaffected"), H.Subsystem->GetAvailability(LongPress), EAppShortcutAvailability::Available);
	TestEqual(TEXT("blocked beats available"), H.Subsystem->GetAvailability(Home | LongPress), EAppShortcutAvailability::Blocked);

	H.Platform->LongPressAvailability = EAppShortcutAvailability::Unsupported;
	TestEqual(TEXT("unsupported beats blocked"), H.Subsystem->GetAvailability(Home | LongPress), EAppShortcutAvailability::Unsupported);

	H.Platform->AvailabilityQueries.Reset();
	TestEqual(TEXT("no placement"), H.Subsystem->GetAvailability(0), EAppShortcutAvailability::Unsupported);
	TestEqual(TEXT("unknown bits ignored"), H.Subsystem->GetAvailability(0x4), EAppShortcutAvailability::Unsupported);
	TestEqual(TEXT("platform not asked"), H.Platform->AvailabilityQueries.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsSubsystemBlockedTest, "AppShortcuts.Subsystem.BlockedOutcome", UE::AppShortcuts::Tests::SubsystemTestFlags)
bool FAppShortcutsSubsystemBlockedTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	FHarness H;
	H.Bind();
	H.Platform->NextOutcome = EAppShortcutOutcome::Blocked;
	H.Add(TEXT("a"), EAppShortcutPlacement::HomeScreen);
	H.Subsystem->Pump();
	if (TestEqual(TEXT("one result"), H.Results.Num(), 1))
	{
		TestEqual(TEXT("outcome"), H.Results[0].Outcome, EAppShortcutOutcome::Blocked);
		TestFalse(TEXT("not a success"), H.Results[0].IsSuccess());
	}
	// The Java side reports outcomes by name; a renamed enumerator would silently become Error.
	TestEqual(TEXT("wire name"), StaticEnum<EAppShortcutOutcome>()->GetValueByNameString(TEXT("Blocked")), static_cast<int64>(EAppShortcutOutcome::Blocked));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsSubsystemRequestPendingTest, "AppShortcuts.Subsystem.RequestPending", UE::AppShortcuts::Tests::SubsystemTestFlags)
bool FAppShortcutsSubsystemRequestPendingTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	FHarness H;
	H.Bind();
	AddExpectedMessage(TEXT("rejected: request_pending"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

	H.Add(TEXT("a"), EAppShortcutPlacement::HomeScreen);
	// Same id, different link, before the first result arrives.
	H.Add(TEXT("a"), EAppShortcutPlacement::LongPress, TEXT("game://island/2"));
	TestEqual(TEXT("second request not forwarded"), H.Platform->Requested.Num(), 1);

	H.Subsystem->Pump();
	if (TestEqual(TEXT("two results"), H.Results.Num(), 2))
	{
		const FAppShortcutResult* Rejected = H.Results.FindByPredicate([](const FAppShortcutResult& R) { return R.Outcome == EAppShortcutOutcome::InvalidRequest; });
		if (TestNotNull(TEXT("second rejected"), Rejected))
		{
			TestEqual(TEXT("detail"), Rejected->Detail, FString(TEXT("request_pending")));
			TestEqual(TEXT("for its placement"), Rejected->GetPlacement(), EAppShortcutPlacement::LongPress);
		}
	}
	const TArray<FAppShortcutRecord> Records = H.Subsystem->GetShortcuts();
	if (TestEqual(TEXT("one record"), Records.Num(), 1))
	{
		TestEqual(TEXT("first request's link kept"), Records[0].Link, FString(TEXT("game://island/1")));
	}

	H.Add(TEXT("a"), EAppShortcutPlacement::LongPress, TEXT("game://island/2"));
	TestEqual(TEXT("accepted once nothing is pending"), H.Platform->Requested.Num(), 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsSubsystemStalePendingTest, "AppShortcuts.Subsystem.StalePending", UE::AppShortcuts::Tests::SubsystemTestFlags)
bool FAppShortcutsSubsystemStalePendingTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	FHarness H;
	H.Bind();
	AddExpectedMessage(TEXT("got no result"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
	UAppShortcutsSettings* Settings = GetMutableDefault<UAppShortcutsSettings>();
	Settings->MaxLongPressShortcuts = 1;
	Settings->LongPressOverflow = EAppShortcutLongPressOverflow::Reject;

	// A request whose result never comes, as when the process dies before the OS sees it.
	H.Add(TEXT("a"), EAppShortcutPlacement::LongPress);
	H.Platform->Queued.Reset();

	// A negative cap pulls the expiry timeout (an hour plus the cap) into the past, so "a" is already stale.
	Settings->BackgroundCapMs = -2 * 60 * 60 * 1000;
	H.Add(TEXT("b"), EAppShortcutPlacement::LongPress);
	TestEqual(TEXT("stale request no longer holds the cap"), H.Platform->Requested.Num(), 2);

	H.Subsystem->Pump();
	const FAppShortcutResult* Stale = H.Results.FindByPredicate([](const FAppShortcutResult& R) { return R.Id == TEXT("a"); });
	if (TestNotNull(TEXT("stale request resolved"), Stale))
	{
		TestEqual(TEXT("outcome"), Stale->Outcome, EAppShortcutOutcome::TimedOut);
		TestEqual(TEXT("detail"), Stale->Detail, FString(TEXT("no_result")));
	}
	const FAppShortcutResult* Next = H.Results.FindByPredicate([](const FAppShortcutResult& R) { return R.Id == TEXT("b"); });
	if (TestNotNull(TEXT("next request resolved"), Next))
	{
		TestEqual(TEXT("next added"), Next->Outcome, EAppShortcutOutcome::Added);
	}

	// A lost success: the fake platform reports a home screen pin present, so the OS decides it was Added.
	H.Add(TEXT("c"), EAppShortcutPlacement::HomeScreen);
	H.Platform->Queued.Reset();
	H.Add(TEXT("d"), EAppShortcutPlacement::HomeScreen);
	H.Subsystem->Pump();
	const FAppShortcutResult* Present = H.Results.FindByPredicate([](const FAppShortcutResult& R) { return R.Id == TEXT("c"); });
	if (TestNotNull(TEXT("lost success resolved"), Present))
	{
		TestEqual(TEXT("present outcome"), Present->Outcome, EAppShortcutOutcome::Added);
		TestEqual(TEXT("present detail"), Present->Detail, FString(TEXT("no_result_present")));
	}
	TestTrue(TEXT("lost success keeps its record"), H.Subsystem->GetShortcuts().ContainsByPredicate([](const FAppShortcutRecord& R) { return R.Id == TEXT("c"); }));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsSubsystemStaleOnPumpTest, "AppShortcuts.Subsystem.StaleOnPump", UE::AppShortcuts::Tests::SubsystemTestFlags)
bool FAppShortcutsSubsystemStaleOnPumpTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	FHarness H;
	H.Bind();
	AddExpectedMessage(TEXT("got no result"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	H.Add(TEXT("a"), EAppShortcutPlacement::HomeScreen);
	H.Platform->Queued.Reset();
	GetMutableDefault<UAppShortcutsSettings>()->BackgroundCapMs = -2 * 60 * 60 * 1000;

	// Guessing while the OS can't tell could report a pin that exists as TimedOut.
	H.Platform->Presence = EAppShortcutPresence::Unknown;
	H.Subsystem->Pump();
	TestEqual(TEXT("no guess while presence is unknown"), H.Results.Num(), 0);

	// Expired by the pump alone; the game never touches the id again.
	H.Platform->Presence = EAppShortcutPresence::None;
	H.Subsystem->Pump();
	if (TestEqual(TEXT("resolved on pump"), H.Results.Num(), 1))
	{
		TestEqual(TEXT("outcome"), H.Results[0].Outcome, EAppShortcutOutcome::TimedOut);
		TestEqual(TEXT("detail"), H.Results[0].Detail, FString(TEXT("no_result")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsSubsystemStaleReAddTest, "AppShortcuts.Subsystem.StaleReAdd", UE::AppShortcuts::Tests::SubsystemTestFlags)
bool FAppShortcutsSubsystemStaleReAddTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	FHarness H;
	H.Bind();
	AddExpectedMessage(TEXT("got no result"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	H.Add(TEXT("a"), EAppShortcutPlacement::HomeScreen);
	H.Subsystem->Pump();
	H.Results.Reset();

	// A re-add with a new link whose result is lost: the pin the OS shows is the old one.
	H.Add(TEXT("a"), EAppShortcutPlacement::HomeScreen, TEXT("game://island/2"));
	H.Platform->Queued.Reset();
	GetMutableDefault<UAppShortcutsSettings>()->BackgroundCapMs = -2 * 60 * 60 * 1000;
	H.Subsystem->Pump();
	if (TestEqual(TEXT("one result"), H.Results.Num(), 1))
	{
		TestEqual(TEXT("not taken as applied"), H.Results[0].Outcome, EAppShortcutOutcome::TimedOut);
	}
	const TArray<FAppShortcutRecord> Records = H.Subsystem->GetShortcuts();
	if (TestEqual(TEXT("record kept"), Records.Num(), 1))
	{
		TestEqual(TEXT("keeps the link the OS is known to have"), Records[0].Link, FString(TEXT("game://island/1")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsSubsystemPollBeforeExpireTest, "AppShortcuts.Subsystem.PollBeforeExpire", UE::AppShortcuts::Tests::SubsystemTestFlags)
bool FAppShortcutsSubsystemPollBeforeExpireTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	FHarness H;
	H.Bind();
	// The real result is queued but not yet pumped when the request turns stale.
	H.Platform->Presence = EAppShortcutPresence::None;
	H.Add(TEXT("a"), EAppShortcutPlacement::HomeScreen);
	GetMutableDefault<UAppShortcutsSettings>()->BackgroundCapMs = -2 * 60 * 60 * 1000;

	TestTrue(TEXT("not pending once the queued result is collected"), H.Subsystem->UpdateShortcut(TEXT("a"), 3, FAppShortcutIcon(), FText()));
	H.Subsystem->Pump();
	if (TestEqual(TEXT("only the real result"), H.Results.Num(), 1))
	{
		TestEqual(TEXT("real outcome, not a guess"), H.Results[0].Outcome, EAppShortcutOutcome::Added);
		TestTrue(TEXT("no guess detail"), H.Results[0].Detail.IsEmpty());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsSubsystemResultHandOffTest, "AppShortcuts.Subsystem.ResultHandOff", UE::AppShortcuts::Tests::SubsystemTestFlags)
bool FAppShortcutsSubsystemResultHandOffTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	FHarness H;
	H.Bind();
	H.Platform->bDurable = true;

	H.Add(TEXT("a"), EAppShortcutPlacement::HomeScreen);
	H.Subsystem->Pump();
	TestEqual(TEXT("delivered"), H.Results.Num(), 1);
	TestTrue(TEXT("acknowledged after the save"), H.Platform->Acked.Num() == 1 && H.Platform->Acked[0] == 1);
	TestEqual(TEXT("dropped from the platform"), H.Platform->Durable.Num(), 0);

	// The process dies after the save but before the platform drops the result: the next run must not apply it twice.
	H.Platform->bDropAcks = true;
	H.Add(TEXT("b"), EAppShortcutPlacement::HomeScreen);
	H.Subsystem->Pump();
	TestEqual(TEXT("b delivered"), H.Results.Num(), 2);
	H.Platform->bDropAcks = false;
	H.Subsystem->SetPlatformForTesting(H.Platform, H.StorePath);
	H.Subsystem->Pump();
	TestEqual(TEXT("next run asks after the saved number"), H.Platform->PolledAfter.Last(), int64(2));
	TestEqual(TEXT("not delivered again"), H.Results.Num(), 2);
	TestEqual(TEXT("repeat acknowledged"), H.Platform->Durable.Num(), 0);
	TestNotNull(TEXT("record kept"), H.Subsystem->GetShortcuts().FindByPredicate([](const FAppShortcutRecord& Record) { return Record.Id == TEXT("b"); }));

	// A failed save must leave the result on the platform for a later run.
	const FString Blocker = FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("AppShortcuts"), FGuid::NewGuid().ToString());
	TestTrue(TEXT("blocker written"), FFileHelper::SaveStringToFile(TEXT("x"), *Blocker));
	H.Subsystem->SetPlatformForTesting(H.Platform, FPaths::Combine(Blocker, TEXT("shortcuts.json")));
	AddExpectedError(TEXT("Could not write"), EAutomationExpectedErrorFlags::Contains, 0);
	FAppShortcutResult Late;
	Late.Id = TEXT("c");
	Late.Outcome = EAppShortcutOutcome::Added;
	Late.Placement = static_cast<uint8>(EAppShortcutPlacement::HomeScreen);
	H.Platform->Acked.Reset();
	H.Platform->Queue(MoveTemp(Late));
	H.Subsystem->Pump();
	H.Subsystem->Pump();
	TestEqual(TEXT("delivered once"), H.Results.Num(), 3);
	TestEqual(TEXT("not acknowledged while unsaved"), H.Platform->Acked.Num(), 0);
	TestEqual(TEXT("still on the platform"), H.Platform->Durable.Num(), 1);
	IFileManager::Get().Delete(*Blocker);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsSubsystemUndeliveredTest, "AppShortcuts.Subsystem.UndeliveredSurvivesRestart", UE::AppShortcuts::Tests::SubsystemTestFlags)
bool FAppShortcutsSubsystemUndeliveredTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	FHarness H;
	H.Platform->bDurable = true;
	H.Add(TEXT("a"), EAppShortcutPlacement::HomeScreen);
	H.Subsystem->Pump();
	TestEqual(TEXT("platform dropped it once saved"), H.Platform->Durable.Num(), 0);

	// The process dies before the game binds OnResult: the next run still delivers the outcome, once.
	H.Subsystem->SetPlatformForTesting(H.Platform, H.StorePath);
	H.Bind();
	H.Subsystem->Pump();
	if (TestEqual(TEXT("delivered after restart"), H.Results.Num(), 1))
	{
		TestEqual(TEXT("id"), H.Results[0].Id, FString(TEXT("a")));
		TestEqual(TEXT("outcome"), H.Results[0].Outcome, EAppShortcutOutcome::Added);
		TestEqual(TEXT("placement"), H.Results[0].GetPlacement(), EAppShortcutPlacement::HomeScreen);
	}
	H.Subsystem->SetPlatformForTesting(H.Platform, H.StorePath);
	H.Subsystem->Pump();
	TestEqual(TEXT("not delivered again"), H.Results.Num(), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsSubsystemReentrantFlushTest, "AppShortcuts.Subsystem.ReentrantFlush", UE::AppShortcuts::Tests::SubsystemTestFlags)
bool FAppShortcutsSubsystemReentrantFlushTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	FHarness H;
	H.Platform->bDurable = true;
	H.Add(TEXT("a"), EAppShortcutPlacement::HomeScreen);
	H.Add(TEXT("b"), EAppShortcutPlacement::HomeScreen);
	H.Subsystem->Pump();

	// A listener that adds a shortcut saves the store mid-batch; b, not yet delivered, must still be on disk.
	bool bRestStillSaved = false;
	H.Subsystem->OnResult.AddLambda([&H, &bRestStillSaved](const FAppShortcutResult& Result)
	{
		H.Results.Add(Result);
		if (Result.Id == TEXT("a"))
		{
			H.Add(TEXT("c"), EAppShortcutPlacement::HomeScreen);
			// Read as text: loading a store with a pending entry would save it back over the file under test.
			FString Text;
			FFileHelper::LoadFileToString(Text, *H.StorePath);
			const int32 Undelivered = Text.Find(TEXT("\"Undelivered\""));
			const int32 End = Undelivered != INDEX_NONE ? Text.Find(TEXT("]"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Undelivered) : INDEX_NONE;
			bRestStillSaved = End != INDEX_NONE && Text.Mid(Undelivered, End - Undelivered).Contains(TEXT("\"b\""), ESearchCase::CaseSensitive);
		}
	});
	H.Subsystem->Pump();
	TestTrue(TEXT("rest of the batch still saved during the callback"), bRestStillSaved);
	TestEqual(TEXT("a and b delivered"), H.Results.Num(), 2);
	H.Subsystem->Pump();
	TestEqual(TEXT("c delivered next"), H.Results.Num(), 3);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsSubsystemPumpFromCallbackTest, "AppShortcuts.Subsystem.PumpFromCallback", UE::AppShortcuts::Tests::SubsystemTestFlags)
bool FAppShortcutsSubsystemPumpFromCallbackTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	FHarness H;
	H.Add(TEXT("a"), EAppShortcutPlacement::HomeScreen);
	H.Add(TEXT("b"), EAppShortcutPlacement::HomeScreen);
	H.Subsystem->Pump();

	H.Subsystem->OnResult.AddLambda([&H](const FAppShortcutResult& Result)
	{
		H.Results.Add(Result);
		H.Subsystem->Pump();
	});
	H.Subsystem->Pump();
	if (TestEqual(TEXT("each result delivered once"), H.Results.Num(), 2))
	{
		TestEqual(TEXT("first"), H.Results[0].Id, FString(TEXT("a")));
		TestEqual(TEXT("second"), H.Results[1].Id, FString(TEXT("b")));
	}
	H.Subsystem->Pump();
	TestEqual(TEXT("nothing left to deliver"), H.Results.Num(), 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsSubsystemIdCasingTest, "AppShortcuts.Subsystem.IdCasing", UE::AppShortcuts::Tests::SubsystemTestFlags)
bool FAppShortcutsSubsystemIdCasingTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	FHarness H;
	// FString == ignores case, so every check here compares case-sensitively: the OS sees exact strings.
	const FString Id = H.Add(TEXT("Foo"), EAppShortcutPlacement::HomeScreen);
	TestTrue(TEXT("returned id is canonical"), Id.Equals(TEXT("foo"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("platform asked with the canonical id"), H.Platform->Requested.Num() == 1 && H.Platform->Requested[0].Equals(TEXT("foo"), ESearchCase::CaseSensitive));
	H.Subsystem->Pump();

	TestEqual(TEXT("presence by any casing"), H.Subsystem->GetPresence(TEXT("FOO")), EAppShortcutPresence::HomeScreen);
	TestTrue(TEXT("remove by another casing"), H.Subsystem->RemoveShortcut(TEXT("FOO")));
	if (TestEqual(TEXT("one OS removal"), H.Platform->Removed.Num(), 1))
	{
		TestTrue(TEXT("OS removal uses the id the OS has"), H.Platform->Removed[0].Key.Equals(TEXT("foo"), ESearchCase::CaseSensitive));
	}
	TestEqual(TEXT("record gone"), H.Subsystem->GetShortcuts().Num(), 0);
	return true;
}

#endif
