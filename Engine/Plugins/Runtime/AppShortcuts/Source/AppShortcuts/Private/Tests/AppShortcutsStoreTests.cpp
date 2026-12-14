// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AppShortcutsStore.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::AppShortcuts::Tests
{
	constexpr EAutomationTestFlags StoreTestFlags = EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter;

	FString TempStorePath()
	{
		return FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("AppShortcuts"), FGuid::NewGuid().ToString() + TEXT(".json"));
	}

	FAppShortcutRequest MakeRequest(const FString& Id, EAppShortcutPlacement Placement, const TCHAR* Link = TEXT("game://island/1"))
	{
		FAppShortcutRequest Request;
		Request.Id = Id;
		Request.Label = FText::FromString(TEXT("Label ") + Id);
		Request.Link = Link;
		Request.IconVersion = 7;
		Request.Placement = static_cast<uint8>(Placement);
		return Request;
	}

	FAppShortcutResult MakeResult(const FString& Id, EAppShortcutOutcome Outcome, EAppShortcutPlacement Placement, bool bCorrection = false)
	{
		FAppShortcutResult Result;
		Result.Id = Id;
		Result.Outcome = Outcome;
		Result.Placement = static_cast<uint8>(Placement);
		Result.bCorrection = bCorrection;
		return Result;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsStoreLifecycleTest, "AppShortcuts.Store.Lifecycle", UE::AppShortcuts::Tests::StoreTestFlags)
bool FAppShortcutsStoreLifecycleTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	const FDateTime Now = FDateTime::UtcNow();
	FAppShortcutStore Store(TempStorePath());

	Store.BeginRequest(MakeRequest(TEXT("a"), EAppShortcutPlacement::HomeScreen), Now);
	TestNull(TEXT("pending is hidden"), Store.Find(TEXT("a")));
	TestEqual(TEXT("pending counts toward placement"), Store.CountWithPlacement(EAppShortcutPlacement::HomeScreen, TEXT("")), 1);

	TestTrue(TEXT("apply"), Store.ApplyResult(MakeResult(TEXT("a"), EAppShortcutOutcome::Added, EAppShortcutPlacement::HomeScreen), Now));
	const FAppShortcutRecord* Record = Store.Find(TEXT("a"));
	if (TestNotNull(TEXT("added is visible"), Record))
	{
		TestEqual(TEXT("placement"), Record->GetPlacement(), EAppShortcutPlacement::HomeScreen);
		TestEqual(TEXT("version"), Record->IconVersion, int64(7));
		TestTrue(TEXT("link"), Record->Link.Equals(TEXT("game://island/1"), ESearchCase::CaseSensitive));
	}

	Store.BeginRequest(MakeRequest(TEXT("b"), EAppShortcutPlacement::HomeScreen), Now);
	Store.ApplyResult(MakeResult(TEXT("b"), EAppShortcutOutcome::NotAdded, EAppShortcutPlacement::HomeScreen), Now);
	TestNull(TEXT("failed add is hidden"), Store.Find(TEXT("b")));
	TestEqual(TEXT("only active listed"), Store.GetActive().Num(), 1);
	TestEqual(TEXT("tombstone does not count"), Store.CountWithPlacement(EAppShortcutPlacement::HomeScreen, TEXT("")), 1);

	Store.ApplyResult(MakeResult(TEXT("b"), EAppShortcutOutcome::Added, EAppShortcutPlacement::HomeScreen, true), Now);
	TestNotNull(TEXT("correction re-creates the record"), Store.Find(TEXT("b")));

	TestFalse(TEXT("unknown id"), Store.ApplyResult(MakeResult(TEXT("zzz"), EAppShortcutOutcome::Added, EAppShortcutPlacement::HomeScreen), Now));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsStoreReAddTest, "AppShortcuts.Store.ReAddCancelKeepsActive", UE::AppShortcuts::Tests::StoreTestFlags)
bool FAppShortcutsStoreReAddTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	const FDateTime Now = FDateTime::UtcNow();
	FAppShortcutStore Store(TempStorePath());

	Store.BeginRequest(MakeRequest(TEXT("a"), EAppShortcutPlacement::HomeScreen), Now);
	Store.ApplyResult(MakeResult(TEXT("a"), EAppShortcutOutcome::Added, EAppShortcutPlacement::HomeScreen), Now);

	FAppShortcutRequest Second = MakeRequest(TEXT("a"), EAppShortcutPlacement::HomeScreen, TEXT("game://island/2"));
	Store.BeginRequest(Second, Now);
	Store.ApplyResult(MakeResult(TEXT("a"), EAppShortcutOutcome::NotAdded, EAppShortcutPlacement::HomeScreen), Now);
	const FAppShortcutRecord* Record = Store.Find(TEXT("a"));
	if (TestNotNull(TEXT("still active after a cancelled re-add"), Record))
	{
		TestTrue(TEXT("keeps the confirmed link"), Record->Link.Equals(TEXT("game://island/1"), ESearchCase::CaseSensitive));
	}

	Store.BeginRequest(Second, Now);
	Store.ApplyResult(MakeResult(TEXT("a"), EAppShortcutOutcome::AlreadyPresent, EAppShortcutPlacement::HomeScreen), Now);
	Record = Store.Find(TEXT("a"));
	if (TestNotNull(TEXT("active"), Record))
	{
		TestTrue(TEXT("AlreadyPresent takes the request's link"), Record->Link.Equals(TEXT("game://island/2"), ESearchCase::CaseSensitive));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsStorePartialTest, "AppShortcuts.Store.PartialPlacement", UE::AppShortcuts::Tests::StoreTestFlags)
bool FAppShortcutsStorePartialTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	const FDateTime Now = FDateTime::UtcNow();
	FAppShortcutStore Store(TempStorePath());

	Store.BeginRequest(MakeRequest(TEXT("a"), EAppShortcutPlacement::HomeScreen | EAppShortcutPlacement::LongPress), Now);
	Store.ApplyResult(MakeResult(TEXT("a"), EAppShortcutOutcome::Added, EAppShortcutPlacement::LongPress), Now);
	Store.ApplyResult(MakeResult(TEXT("a"), EAppShortcutOutcome::NotAdded, EAppShortcutPlacement::HomeScreen), Now);
	const FAppShortcutRecord* Record = Store.Find(TEXT("a"));
	if (TestNotNull(TEXT("visible"), Record))
	{
		TestEqual(TEXT("only the successful placement"), Record->GetPlacement(), EAppShortcutPlacement::LongPress);
	}

	TestTrue(TEXT("remove placement"), Store.RemovePlacements(TEXT("a"), EAppShortcutPlacement::LongPress));
	TestNull(TEXT("entry gone when nothing is left"), Store.Find(TEXT("a")));
	TestEqual(TEXT("no entries"), Store.CountWithPlacement(EAppShortcutPlacement::LongPress, TEXT("")), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsStorePersistenceTest, "AppShortcuts.Store.Persistence", UE::AppShortcuts::Tests::StoreTestFlags)
bool FAppShortcutsStorePersistenceTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	const FDateTime Now = FDateTime::UtcNow();
	const FString Path = TempStorePath();
	{
		FAppShortcutStore Store(Path);
		Store.BeginRequest(MakeRequest(TEXT("a"), EAppShortcutPlacement::LongPress), Now);
		Store.ApplyResult(MakeResult(TEXT("a"), EAppShortcutOutcome::Added, EAppShortcutPlacement::LongPress), Now);
		Store.BeginRequest(MakeRequest(TEXT("p"), EAppShortcutPlacement::HomeScreen), Now);
		TestTrue(TEXT("save"), Store.Save());
		TestFalse(TEXT("temp file renamed away"), IFileManager::Get().FileExists(*(Path + TEXT(".tmp"))));
	}
	{
		FAppShortcutStore Store(Path);
		Store.Load();
		const FAppShortcutRecord* Record = Store.Find(TEXT("a"));
		if (TestNotNull(TEXT("round trip"), Record))
		{
			// FString TestEqual ignores case.
			TestTrue(TEXT("label"), Record->Label.ToString().Equals(TEXT("Label a"), ESearchCase::CaseSensitive));
			TestEqual(TEXT("version"), Record->IconVersion, int64(7));
			TestEqual(TEXT("placement"), Record->GetPlacement(), EAppShortcutPlacement::LongPress);
		}
		// A result that arrives after a restart must still find the pending entry.
		TestTrue(TEXT("pending survives"), Store.ApplyResult(MakeResult(TEXT("p"), EAppShortcutOutcome::Added, EAppShortcutPlacement::HomeScreen), Now));
		TestNotNull(TEXT("pending resolved after reload"), Store.Find(TEXT("p")));
	}

	FFileHelper::SaveStringToFile(TEXT("{ not json"), *Path);
	{
		FAppShortcutStore Store(Path);
		AddExpectedError(TEXT("Corrupt shortcut list"), EAutomationExpectedErrorFlags::Contains, 1);
		Store.Load();
		TestEqual(TEXT("corrupt loads empty"), Store.GetActive().Num(), 0);
	}

	FFileHelper::SaveStringToFile(TEXT("{\"SchemaVersion\":99,\"Entries\":[]}"), *Path);
	{
		FAppShortcutStore Store(Path);
		AddExpectedError(TEXT("has schema 99"), EAutomationExpectedErrorFlags::Contains, 1);
		Store.Load();
		TestEqual(TEXT("unknown schema loads empty"), Store.GetActive().Num(), 0);
	}

	// Everything but the id is valid (the control load proves it), so only id validation can reject the entry.
	auto WriteEntry = [&Path](const TCHAR* Id)
	{
		const FString Fields = FString::Printf(TEXT("\"Id\":\"%s\",\"Link\":\"game://a\",\"IconVersion\":1,\"Label\":\"x\",\"Placement\":1"), Id);
		FFileHelper::SaveStringToFile(FString::Printf(TEXT("{\"SchemaVersion\":1,\"Entries\":[{%s,\"Pending\":0,\"Request\":{%s}}]}"), *Fields, *Fields), *Path);
	};
	WriteEntry(TEXT("x"));
	{
		FAppShortcutStore Store(Path);
		Store.Load();
		TestEqual(TEXT("control entry loads"), Store.GetActive().Num(), 1);
	}
	WriteEntry(TEXT("../x"));
	{
		FAppShortcutStore Store(Path);
		AddExpectedMessage(TEXT("Skipping invalid entry"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		Store.Load();
		TestEqual(TEXT("hostile entry skipped"), Store.GetActive().Num(), 0);
	}

	IFileManager::Get().Delete(*Path);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsStoreTombstoneTest, "AppShortcuts.Store.TombstoneCap", UE::AppShortcuts::Tests::StoreTestFlags)
bool FAppShortcutsStoreTombstoneTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	FAppShortcutStore Store(TempStorePath());
	const FDateTime Start = FDateTime::UtcNow();

	for (int32 Index = 0; Index < FAppShortcutStore::MaxTombstones + 4; ++Index)
	{
		const FString Id = FString::Printf(TEXT("t%d"), Index);
		const FDateTime Now = Start + FTimespan::FromSeconds(Index);
		Store.BeginRequest(MakeRequest(Id, EAppShortcutPlacement::HomeScreen), Now);
		Store.ApplyResult(MakeResult(Id, EAppShortcutOutcome::NotAdded, EAppShortcutPlacement::HomeScreen), Now);
	}
	const FDateTime After = Start + FTimespan::FromSeconds(100);
	TestFalse(TEXT("oldest tombstone pruned"), Store.ApplyResult(MakeResult(TEXT("t0"), EAppShortcutOutcome::Added, EAppShortcutPlacement::HomeScreen, true), After));
	TestTrue(TEXT("recent tombstone kept"), Store.ApplyResult(MakeResult(TEXT("t19"), EAppShortcutOutcome::Added, EAppShortcutPlacement::HomeScreen, true), After));

	Store.BeginRequest(MakeRequest(TEXT("old"), EAppShortcutPlacement::HomeScreen), Start);
	Store.ApplyResult(MakeResult(TEXT("old"), EAppShortcutOutcome::NotAdded, EAppShortcutPlacement::HomeScreen), Start);
	Store.BeginRequest(MakeRequest(TEXT("new"), EAppShortcutPlacement::HomeScreen), Start + FTimespan::FromDays(8));
	TestFalse(TEXT("week-old tombstone pruned"), Store.ApplyResult(MakeResult(TEXT("old"), EAppShortcutOutcome::Added, EAppShortcutPlacement::HomeScreen, true), Start + FTimespan::FromDays(8)));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsStoreFreshInstallTest, "AppShortcuts.Store.FreshInstall", UE::AppShortcuts::Tests::StoreTestFlags)
bool FAppShortcutsStoreFreshInstallTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	// The real path's AppShortcuts/ directory doesn't exist on a fresh install; the file writer must create it.
	const FString Dir = FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("AppShortcuts"), FGuid::NewGuid().ToString());
	const FString Path = FPaths::Combine(Dir, TEXT("shortcuts.json"));
	TestFalse(TEXT("directory starts missing"), IFileManager::Get().DirectoryExists(*Dir));
	{
		FAppShortcutStore Store(Path);
		const FDateTime Now = FDateTime::UtcNow();
		Store.BeginRequest(MakeRequest(TEXT("a"), EAppShortcutPlacement::LongPress), Now);
		Store.ApplyResult(MakeResult(TEXT("a"), EAppShortcutOutcome::Added, EAppShortcutPlacement::LongPress), Now);
		TestTrue(TEXT("save into a missing directory"), Store.Save());
	}
	FAppShortcutStore Reloaded(Path);
	Reloaded.Load();
	TestNotNull(TEXT("record persisted"), Reloaded.Find(TEXT("a")));
	IFileManager::Get().DeleteDirectory(*Dir, false, true);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsStoreUnexpectedResultTest, "AppShortcuts.Store.UnexpectedResult", UE::AppShortcuts::Tests::StoreTestFlags)
bool FAppShortcutsStoreUnexpectedResultTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	const FDateTime Now = FDateTime::UtcNow();
	FAppShortcutStore Store(TempStorePath());
	Store.BeginRequest(MakeRequest(TEXT("a"), EAppShortcutPlacement::HomeScreen | EAppShortcutPlacement::LongPress), Now);
	Store.ApplyResult(MakeResult(TEXT("a"), EAppShortcutOutcome::Added, EAppShortcutPlacement::LongPress), Now);

	// Removed while its home screen pin was still in flight.
	Store.RemovePlacements(TEXT("a"), EAppShortcutPlacement::HomeScreen);
	TestFalse(TEXT("late success for a removed placement is refused"),
		Store.ApplyResult(MakeResult(TEXT("a"), EAppShortcutOutcome::Added, EAppShortcutPlacement::HomeScreen), Now));
	const FAppShortcutRecord* Record = Store.Find(TEXT("a"));
	if (TestNotNull(TEXT("record kept"), Record))
	{
		TestEqual(TEXT("removed placement stays removed"), Record->GetPlacement(), EAppShortcutPlacement::LongPress);
	}

	TestFalse(TEXT("duplicate success is refused"),
		Store.ApplyResult(MakeResult(TEXT("a"), EAppShortcutOutcome::Added, EAppShortcutPlacement::LongPress), Now));

	// Only non-correction results are refused: a correction overrides an earlier failure the platform reported.
	TestTrue(TEXT("correction still applies"),
		Store.ApplyResult(MakeResult(TEXT("a"), EAppShortcutOutcome::Added, EAppShortcutPlacement::HomeScreen, true), Now));
	Record = Store.Find(TEXT("a"));
	if (TestNotNull(TEXT("record kept after correction"), Record))
	{
		TestEqual(TEXT("correction restores the placement"), Record->GetPlacement(), EAppShortcutPlacement::HomeScreen | EAppShortcutPlacement::LongPress);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsStoreStalePendingTest, "AppShortcuts.Store.StalePending", UE::AppShortcuts::Tests::StoreTestFlags)
bool FAppShortcutsStoreStalePendingTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	const FDateTime Then = FDateTime::UtcNow() - FTimespan::FromDays(3);
	const FDateTime Now = FDateTime::UtcNow();
	const FString Path = TempStorePath();
	{
		FAppShortcutStore Store(Path);
		Store.BeginRequest(MakeRequest(TEXT("old"), EAppShortcutPlacement::LongPress), Then);
		Store.BeginRequest(MakeRequest(TEXT("new"), EAppShortcutPlacement::LongPress), Now);

		const TArray<TPair<FString, EAppShortcutPlacement>> Stale = Store.FindStalePending(Now - FTimespan::FromHours(1), Now - FTimespan::FromMinutes(5));
		if (TestEqual(TEXT("only the old request is stale"), Stale.Num(), 1))
		{
			TestEqual(TEXT("stale id"), Stale[0].Key, FString(TEXT("old")));
			TestEqual(TEXT("stale placement"), Stale[0].Value, EAppShortcutPlacement::LongPress);
		}
		TestTrue(TEXT("finding leaves it pending"), Store.HasPending(TEXT("old")));

		Store.BeginRequest(MakeRequest(TEXT("carried"), EAppShortcutPlacement::HomeScreen), Then);
		TestTrue(TEXT("save"), Store.Save());
	}

	// Its result may still be queued on the device, so a carried request also waits for the load to settle.
	FAppShortcutStore Reloaded(Path);
	Reloaded.Load();
	const FDateTime AfterLoad = FDateTime::UtcNow() + FTimespan::FromSeconds(1);
	TestTrue(TEXT("carried request still pending"), Reloaded.HasPending(TEXT("carried")));
	TestEqual(TEXT("carried requests wait for the load to settle"), Reloaded.FindStalePending(Now - FTimespan::FromHours(1), Now - FTimespan::FromMinutes(5)).Num(), 0);
	// Persisted age: a short session must not restart the clock, or a lost request would never expire.
	TestEqual(TEXT("stale by the persisted time once the load settles"), Reloaded.FindStalePending(Then + FTimespan::FromSeconds(1), AfterLoad).Num(), 2);

	Reloaded.BeginRequest(MakeRequest(TEXT("fresh"), EAppShortcutPlacement::LongPress), AfterLoad);
	const TArray<TPair<FString, EAppShortcutPlacement>> Unsettled = Reloaded.FindStalePending(AfterLoad + FTimespan::FromHours(2), Now - FTimespan::FromMinutes(5));
	if (TestEqual(TEXT("a request begun after the load isn't held by it"), Unsettled.Num(), 1))
	{
		TestEqual(TEXT("only the new request"), Unsettled[0].Key, FString(TEXT("fresh")));
	}

	// Carried through a second load: the earlier run had its chance, so a short session no longer holds it. No Save
	// in between: the count must persist even when the earlier session changed nothing.
	FAppShortcutStore Again(Path);
	Again.Load();
	TestEqual(TEXT("carried twice is stale at once"), Again.FindStalePending(Then + FTimespan::FromSeconds(1), Now - FTimespan::FromMinutes(5)).Num(), 2);
	IFileManager::Get().Delete(*Path);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsStoreCorrectionAfterUpdateTest, "AppShortcuts.Store.CorrectionAfterUpdate", UE::AppShortcuts::Tests::StoreTestFlags)
bool FAppShortcutsStoreCorrectionAfterUpdateTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	const FDateTime Now = FDateTime::UtcNow();
	FAppShortcutStore Store(TempStorePath());
	Store.BeginRequest(MakeRequest(TEXT("a"), EAppShortcutPlacement::HomeScreen | EAppShortcutPlacement::LongPress), Now);
	Store.ApplyResult(MakeResult(TEXT("a"), EAppShortcutOutcome::Added, EAppShortcutPlacement::LongPress), Now);
	Store.ApplyResult(MakeResult(TEXT("a"), EAppShortcutOutcome::TimedOut, EAppShortcutPlacement::HomeScreen), Now);
	TestTrue(TEXT("update"), Store.Update(TEXT("a"), 9, FText::FromString(TEXT("New")), Now));

	// The correction copies the request into the record, so the request must carry the update too.
	Store.ApplyResult(MakeResult(TEXT("a"), EAppShortcutOutcome::Added, EAppShortcutPlacement::HomeScreen, true), Now);
	const FAppShortcutRecord* Record = Store.Find(TEXT("a"));
	if (TestNotNull(TEXT("record"), Record))
	{
		TestEqual(TEXT("both placements"), Record->GetPlacement(), EAppShortcutPlacement::HomeScreen | EAppShortcutPlacement::LongPress);
		TestEqual(TEXT("updated version kept"), Record->IconVersion, int64(9));
		TestTrue(TEXT("updated label kept"), Record->Label.ToString().Equals(TEXT("New"), ESearchCase::CaseSensitive));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsStoreOldestByPlacementTest, "AppShortcuts.Store.OldestByPlacement", UE::AppShortcuts::Tests::StoreTestFlags)
bool FAppShortcutsStoreOldestByPlacementTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	const FString Path = TempStorePath();
	const FDateTime T0 = FDateTime::UtcNow();
	FAppShortcutStore Store(Path);
	// a is created first, but gains LongPress after b has it.
	Store.BeginRequest(MakeRequest(TEXT("a"), EAppShortcutPlacement::HomeScreen), T0);
	Store.ApplyResult(MakeResult(TEXT("a"), EAppShortcutOutcome::Added, EAppShortcutPlacement::HomeScreen), T0);
	Store.BeginRequest(MakeRequest(TEXT("b"), EAppShortcutPlacement::LongPress), T0);
	Store.ApplyResult(MakeResult(TEXT("b"), EAppShortcutOutcome::Added, EAppShortcutPlacement::LongPress), T0 + FTimespan::FromMinutes(1));
	Store.BeginRequest(MakeRequest(TEXT("a"), EAppShortcutPlacement::LongPress), T0);
	Store.ApplyResult(MakeResult(TEXT("a"), EAppShortcutOutcome::Added, EAppShortcutPlacement::LongPress), T0 + FTimespan::FromMinutes(2));

	const FAppShortcutRecord* Oldest = Store.FindOldestWithPlacement(EAppShortcutPlacement::LongPress, TEXT(""));
	TestTrue(TEXT("oldest long-press entry, not oldest record"), Oldest && Oldest->Id.Equals(TEXT("b"), ESearchCase::CaseSensitive));
	Oldest = Store.FindOldestWithPlacement(EAppShortcutPlacement::HomeScreen, TEXT(""));
	TestTrue(TEXT("home screen still ranks a"), Oldest && Oldest->Id.Equals(TEXT("a"), ESearchCase::CaseSensitive));

	Store.SetResultSeq(9);
	TestTrue(TEXT("save"), Store.Save());
	FAppShortcutStore Reloaded(Path);
	Reloaded.Load();
	Oldest = Reloaded.FindOldestWithPlacement(EAppShortcutPlacement::LongPress, TEXT(""));
	TestTrue(TEXT("times persist"), Oldest && Oldest->Id.Equals(TEXT("b"), ESearchCase::CaseSensitive));
	TestEqual(TEXT("result number persists"), Reloaded.GetResultSeq(), int64(9));
	TestEqual(TEXT("loaded number counts as saved"), Reloaded.GetSavedResultSeq(), int64(9));

	// Removing LongPress and adding it back starts its age over.
	Reloaded.RemovePlacements(TEXT("b"), EAppShortcutPlacement::LongPress);
	Reloaded.BeginRequest(MakeRequest(TEXT("b"), EAppShortcutPlacement::LongPress), T0);
	Reloaded.ApplyResult(MakeResult(TEXT("b"), EAppShortcutOutcome::Added, EAppShortcutPlacement::LongPress), T0 + FTimespan::FromMinutes(3));
	Oldest = Reloaded.FindOldestWithPlacement(EAppShortcutPlacement::LongPress, TEXT(""));
	TestTrue(TEXT("re-added placement is newest"), Oldest && Oldest->Id.Equals(TEXT("a"), ESearchCase::CaseSensitive));
	IFileManager::Get().Delete(*Path);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsStoreTempRecoveryTest, "AppShortcuts.Store.TempRecovery", UE::AppShortcuts::Tests::StoreTestFlags)
bool FAppShortcutsStoreTempRecoveryTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts::Tests;
	const FDateTime Now = FDateTime::UtcNow();
	const FString Path = TempStorePath();
	const FString TempPath = Path + TEXT(".tmp");
	{
		FAppShortcutStore Store(Path);
		Store.BeginRequest(MakeRequest(TEXT("a"), EAppShortcutPlacement::LongPress), Now);
		Store.ApplyResult(MakeResult(TEXT("a"), EAppShortcutOutcome::Added, EAppShortcutPlacement::LongPress), Now);
		TestTrue(TEXT("save"), Store.Save());
	}
	// What a crash between the replacing move's delete and its rename leaves behind.
	TestTrue(TEXT("simulate interrupted save"), IFileManager::Get().Move(*TempPath, *Path));

	FAppShortcutStore Recovered(Path);
	AddExpectedMessage(TEXT("from an interrupted save"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	Recovered.Load();
	TestNotNull(TEXT("record recovered from the temp file"), Recovered.Find(TEXT("a")));
	// Promoted on load, so the next save's temp write can't truncate the only good copy.
	TestTrue(TEXT("main file restored on load"), IFileManager::Get().FileExists(*Path));
	TestFalse(TEXT("temp file promoted"), IFileManager::Get().FileExists(*TempPath));
	TestTrue(TEXT("save after recovery"), Recovered.Save());
	FAppShortcutStore Reloaded(Path);
	Reloaded.Load();
	TestNotNull(TEXT("record survives the save"), Reloaded.Find(TEXT("a")));
	IFileManager::Get().Delete(*Path);
	return true;
}

#endif
