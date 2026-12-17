// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Async/TaskGraphInterfaces.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/CString.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Templates/SharedPointer.h"

#include "TraceServices/Model/AnalysisSession.h"
#include "TraceServices/Model/Modules.h"

#include "Insights/MemoryProfiler/ViewModels/MemorySharedState.h"
#include "Insights/Tests/FunctionalTests/MemoryInsightsTestHelpers.h"
#include "InsightsCore/Timing/ViewModels/BaseTimingTrack.h"
#include "Insights/Widgets/STimingView.h"

#if WITH_AUTOMATION_TESTS

namespace UE::Insights::Automation::MemoryGameTraceTests
{

using namespace UE::Insights::Automation::MemoryTests;
using namespace UE::Insights::MemoryProfiler;

const TCHAR* const TestPrefix = TEXT("UnrealInsights.MemoryGameTrace.");
constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter;

////////////////////////////////////////////////////////////////////////////////////////////////////

/** The game trace RunInsightsTests opened with -OpenTraceFile=. */
FString GetGameTracePath()
{
	FString Path;
	FParse::Value(FCommandLine::Get(), TEXT("OpenTraceFile="), Path);
	return Path.IsEmpty() ? Path : FPaths::ConvertRelativePathToFull(Path);
}

FString GetCopyFolder(const TCHAR* Name)
{
	return FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("MemoryGameTrace"), Name));
}

/** About twice the most errors of one kind seen on these tests' game traces. */
constexpr int64 MaxAnalysisErrorsPerType = 100;

/** Errors the memory analysis logs for a game trace; AddAnalysisErrorTotalsStep bounds their totals. */
void ExpectGameTraceAnalysisMessages(FAutomationTestBase& Test)
{
	for (const TCHAR* Message : { TEXT("[MemAlloc] HeapUnmarkAlloc: Could not find heap with address "),
		TEXT("[MemAlloc] HeapUnmarkAlloc: A fake heap alloc will be created"), TEXT("[MemAlloc] Invalid FREE event ("),
		TEXT("[MemAlloc] Invalid address ("), TEXT("[MemAlloc] FREE event errors: "), TEXT("[MemAlloc] HEAP event errors: "),
		TEXT("[MemAlloc] Other errors: ") })
	{
		Test.AddExpectedErrorPlain(Message, EAutomationExpectedErrorFlags::Contains, -1);
	}
}

/** The totals the memory analysis logs when it ends, such as "[MemAlloc] FREE event errors: 14". */
TMap<FString, int64> FindAnalysisErrorTotals(const FLogCapture& Log)
{
	const TCHAR* const Separator = TEXT(" errors: ");
	TMap<FString, int64> Totals;
	for (const FString& Line : Log.GetLines())
	{
		const TCHAR* const Prefix = TEXT("[MemAlloc] ");
		const int32 Start = Line.Find(Prefix);
		const int32 SeparatorIndex = Start == INDEX_NONE ? INDEX_NONE : Line.Find(Separator, ESearchCase::CaseSensitive, ESearchDir::FromStart, Start);
		if (SeparatorIndex != INDEX_NONE)
		{
			const int32 KindStart = Start + FCString::Strlen(Prefix);
			Totals.Add(Line.Mid(KindStart, SeparatorIndex - KindStart), FCString::Atoi64(*Line.Mid(SeparatorIndex + FCString::Strlen(Separator))));
		}
	}
	return Totals;
}

void AddAnalysisErrorTotalsStep(FAutomationTestBase& Test, TArray<FStep>& Steps, const TSharedRef<FLogCapture>& Log)
{
	FAutomationTestBase* TestPtr = &Test;
	Steps.Add({ TEXT("the memory analysis error totals"), 1.0, [TestPtr, Log]()
		{
			for (const TPair<FString, int64>& Total : FindAnalysisErrorTotals(*Log))
			{
				TestPtr->AddInfo(FString::Printf(TEXT("The memory analysis logged %lld '%s' errors"), Total.Value, *Total.Key));
				// Worded so it doesn't contain the expected messages, which would hide it.
				TestPtr->TestTrue(FString::Printf(TEXT("The memory analysis logged %lld '%s' errors, no more than %lld"), Total.Value, *Total.Key, MaxAnalysisErrorsPerType),
					Total.Value <= MaxAnalysisErrorsPerType);
			}
			return true;
		}, EStepKind::Check });
}

/** Reopens the game trace if an earlier test left another trace open. */
void AddUseGameTraceSteps(FAutomationTestBase& Test, TArray<FStep>& Steps)
{
	ExpectGameTraceAnalysisMessages(Test);
	FAutomationTestBase* TestPtr = &Test;
	Steps.Add({ TEXT("open the game trace"), 1.0, [TestPtr]()
		{
			const FString Trace = GetGameTracePath();
			if (TestPtr->TestFalse(TEXT("Insights was started with -OpenTraceFile=<game memory trace>"), Trace.IsEmpty()) && !IsSessionOf(Trace))
			{
				StartAnalysis(Trace);
			}
			return true;
		} });
	Steps.Add({ TEXT("analysis, symbol resolution and the Memory Insights window for the game trace"), OpenTimeoutSeconds, []()
		{
			return IsMemoryInsightsReady(GetGameTracePath());
		} });
}

void AddSymbolStatsInfo(FAutomationTestBase& Test, const TCHAR* When)
{
	const TraceServices::IModuleProvider::FStats Stats = GetSymbolStats();
	Test.AddInfo(FString::Printf(TEXT("%s: %u symbols discovered (%u cached + %u resolved + %u failed)"), When, Stats.SymbolsDiscovered,
		Stats.SymbolsCached, Stats.SymbolsResolved, Stats.SymbolsFailed));
}

void AddResolvedWithoutCacheStep(FAutomationTestBase& Test, TArray<FStep>& Steps)
{
	FAutomationTestBase* TestPtr = &Test;
	Steps.Add({ TEXT("symbols without a symbol cache"), 1.0, [TestPtr]()
		{
			AddSymbolStatsInfo(*TestPtr, TEXT("First open, no symbol cache"));
			const TraceServices::IModuleProvider::FStats Stats = GetSymbolStats();
			TestPtr->TestTrue(TEXT("Without a symbol cache, symbols are resolved from the binaries"), Stats.SymbolsResolved > 0);
			TestPtr->TestEqual(TEXT("Without a symbol cache, no symbols come from a cache"), (int64)Stats.SymbolsCached, (int64)0);
			return true;
		}, EStepKind::Check });
}

/** Closes the open copy, checks that it wrote its symbol cache, and reopens it. */
void AddCloseAndReopenCopySteps(FAutomationTestBase& Test, TArray<FStep>& Steps, const TSharedRef<FFixture>& Fixture,
	const TSharedRef<FLogCapture>& Log)
{
	FAutomationTestBase* TestPtr = &Test;
	AddSwitchToSmallTraceSteps(Test, Steps, Fixture);
	Steps.Add({ TEXT("the symbol cache written on closing, and reopen the copy"), 1.0, [TestPtr, Fixture, Log]()
		{
			TestPtr->TestTrue(TEXT("Closing the trace writes a symbol cache next to it, with the trace's name"),
				IFileManager::Get().FileSize(*Fixture->CachePath) > 0);
			Log->Reset();
			StartAnalysis(Fixture->TracePath);
			return true;
		}, EStepKind::Check });
	Steps.Add({ TEXT("analysis and symbol resolution of the reopened copy"), OpenTimeoutSeconds,
		[Fixture]() { return IsMemoryInsightsReady(Fixture->TracePath); } });
}

struct FGameModule
{
	uint64 Base = 0;
	FString Path;
	FString SymbolsFile;

	FString GetPdbPath() const
	{
		return FPaths::ChangeExtension(Path, TEXT("pdb"));
	}
};

/** The game executable: the traced module whose file is an .exe. */
FGameModule FindGameModule()
{
	FGameModule Result;
	TSharedPtr<const TraceServices::IAnalysisSession> Session = GetSession();
	const TraceServices::IModuleProvider* Provider = Session.IsValid() ? TraceServices::ReadModuleProvider(*Session) : nullptr;
	if (Provider)
	{
		Provider->EnumerateModules(0, [&Result](const TraceServices::FModule& Module)
			{
				if (Result.Path.IsEmpty() && Module.FullName && FString(Module.FullName).EndsWith(TEXT(".exe"), ESearchCase::IgnoreCase))
				{
					Result.Base = Module.Base;
					Result.Path = Module.FullName;
					Result.SymbolsFile = Module.StatusMessage ? Module.StatusMessage : TEXT("");
				}
			});
	}
	return Result;
}

/** A traced module's symbol status and symbol counts. */
struct FModuleState
{
	TraceServices::EModuleStatus Status = TraceServices::EModuleStatus::Discovered;
	uint32 CachedSymbols = 0;
	uint32 ResolvedSymbols = 0;
};

FModuleState FindModuleState(uint64 Base)
{
	FModuleState State;
	TSharedPtr<const TraceServices::IAnalysisSession> Session = GetSession();
	if (const TraceServices::IModuleProvider* Provider = Session.IsValid() ? TraceServices::ReadModuleProvider(*Session) : nullptr)
	{
		Provider->EnumerateModules(0, [&State, Base](const TraceServices::FModule& Module)
			{
				if (Module.Base == Base)
				{
					State.Status = Module.Status.load();
					State.CachedSymbols = Module.Stats.Cached.load();
					State.ResolvedSymbols = Module.Stats.Resolved.load();
				}
			});
	}
	return State;
}

FGraphEventRef LoadSymbolsUsingPath(uint64 Base, const FString& Path)
{
	TSharedPtr<const TraceServices::IAnalysisSession> Session = GetSession();
	TraceServices::IModuleProvider* Provider = Session.IsValid()
		? const_cast<TraceServices::IAnalysisSession*>(Session.Get())->EditProvider<TraceServices::IModuleProvider>("ModuleProvider")
		: nullptr;
	return Provider ? Provider->LoadSymbolsForModuleUsingPath(Base, *Path) : FGraphEventRef();
}

/** Renames files so Insights can't find them, until Restore or the destructor renames them back. */
class FHiddenFiles final
{
public:
	FHiddenFiles() = default;
	FHiddenFiles(const FHiddenFiles&) = delete;
	FHiddenFiles(FHiddenFiles&&) = delete;
	FHiddenFiles& operator=(const FHiddenFiles&) = delete;
	FHiddenFiles& operator=(FHiddenFiles&&) = delete;

	/** Also restores the files of a test that was stopped before its cleanup steps ran. */
	~FHiddenFiles()
	{
		Paths.RemoveAll([](const FString& Path) { return MoveBack(Path); });
		SaveMarker();
	}

	/** A file that doesn't exist counts as hidden. Engine binaries, such as UnrealInsights.exe, are never hidden. */
	bool Hide(FAutomationTestBase& Test, const FString& Path)
	{
		if (!Test.TestFalse(FString::Printf(TEXT("%s is not an engine binary"), *FPaths::GetCleanFilename(Path)),
				FPaths::IsUnderDirectory(Path, FPaths::EngineDir() / TEXT("Binaries")))
			|| (Paths.IsEmpty() && !Test.TestFalse(TEXT("No files are left hidden by an earlier run"), IFileManager::Get().FileExists(*GetMarkerPath()))))
		{
			return false;
		}
		if (!IFileManager::Get().FileExists(*Path))
		{
			return true;
		}
		const bool bHidden = IFileManager::Get().Move(*GetHiddenPath(Path), *Path);
		if (bHidden)
		{
			Paths.Add(Path);
			Test.TestTrue(TEXT("The list of hidden files is saved"), SaveMarker());
		}
		return Test.TestTrue(FString::Printf(TEXT("%s is hidden"), *FPaths::GetCleanFilename(Path)), bHidden);
	}

	void Restore(FAutomationTestBase& Test)
	{
		Paths.RemoveAll([&Test](const FString& Path)
			{
				return Test.TestTrue(FString::Printf(TEXT("%s is restored"), *FPaths::GetCleanFilename(Path)), MoveBack(Path));
			});
		SaveMarker();
	}

	/** Puts back the files a run left hidden when Insights crashed or was stopped before it could restore them. */
	static void RestoreLeftovers(FAutomationTestBase& Test)
	{
		TArray<FString> Leftovers;
		if (!FFileHelper::LoadFileToStringArray(Leftovers, *GetMarkerPath()))
		{
			return;
		}
		bool bAllRestored = true;
		for (const FString& Path : Leftovers)
		{
			if (IFileManager::Get().FileExists(*GetHiddenPath(Path)))
			{
				bAllRestored &= Test.TestTrue(FString::Printf(TEXT("%s, left hidden by an earlier run, is restored"), *FPaths::GetCleanFilename(Path)),
					MoveBack(Path));
			}
		}
		if (bAllRestored)
		{
			IFileManager::Get().Delete(*GetMarkerPath());
		}
	}

private:
	static FString GetHiddenPath(const FString& Path)
	{
		return Path + TEXT(".hidden");
	}

	/** One folder up from the game trace: the Package node empties the trace's folder, and Gauntlet deletes the automation transient folder. */
	static FString GetMarkerPath()
	{
		const FString Trace = GetGameTracePath();
		return FPaths::Combine(FPaths::GetPath(FPaths::GetPath(Trace)), FPaths::GetBaseFilename(Trace) + TEXT(".hiddenfiles"));
	}

	static bool MoveBack(const FString& Path)
	{
		return IFileManager::Get().Move(*Path, *GetHiddenPath(Path));
	}

	bool SaveMarker() const
	{
		return Paths.IsEmpty() ? IFileManager::Get().Delete(*GetMarkerPath(), false, false, true) : FFileHelper::SaveStringArrayToFile(Paths, *GetMarkerPath());
	}

	TArray<FString> Paths;
};

void AddRestoreLeftoversStep(FAutomationTestBase& Test, TArray<FStep>& Steps)
{
	FAutomationTestBase* TestPtr = &Test;
	Steps.Add({ TEXT("restore files an earlier run left hidden"), 1.0, [TestPtr]() { FHiddenFiles::RestoreLeftovers(*TestPtr); return true; } });
}

/** Hides the symbols file next to the game executable and, when it is another file, the one the executable names. */
bool HideGameSymbols(FAutomationTestBase& Test, FHiddenFiles& Hidden, const FGameModule& Game)
{
	bool bHidden = Hidden.Hide(Test, Game.GetPdbPath());
	if (Game.SymbolsFile.EndsWith(TEXT(".pdb"), ESearchCase::IgnoreCase) && !FPaths::IsSamePath(Game.SymbolsFile, Game.GetPdbPath()))
	{
		bHidden &= Hidden.Hide(Test, Game.SymbolsFile);
	}
	return bHidden;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void RunTracksTest(FAutomationTestBase& Test)
{
	FAutomationTestBase* TestPtr = &Test;
	TArray<FStep> Steps;
	AddUseGameTraceSteps(Test, Steps);
	Steps.Add({ TEXT("the Main Memory Graph, Live Allocation Count and Alloc/Free Event Count tracks"), 30.0, [TestPtr]()
		{
			FMemorySharedState* SharedState = GetMemorySharedState();
			TSharedPtr<TimingProfiler::STimingView> TimingView = SharedState ? SharedState->GetTimingView() : nullptr;
			if (!TimingView.IsValid())
			{
				return false;
			}
			TSet<FString> Shown;
			TimingView->EnumerateTracks([&Shown](const TSharedPtr<FBaseTimingTrack>& Track)
				{
					if (Track.IsValid() && Track->IsVisible())
					{
						Shown.Add(Track->GetName());
					}
				});
			const bool bAll = Shown.Contains(TEXT("Main Memory Graph")) && Shown.Contains(TEXT("Live Allocation Count"))
				&& Shown.Contains(TEXT("Alloc/Free Event Count"));
			if (bAll)
			{
				TestPtr->AddInfo(FString::Printf(TEXT("Tracks shown: %s"), *FString::Join(Shown, TEXT(", "))));
			}
			return bAll;
		} });
	RunSteps(Test, MoveTemp(Steps));
}

void RunAllocsTableTest(FAutomationTestBase& Test, const TArray<FRuleQuery>& Queries)
{
	TSharedRef<FAllocsTable> Table = MakeShared<FAllocsTable>();
	TArray<FStep> Steps;
	AddUseGameTraceSteps(Test, Steps);
	AddOpenAllocsTableStep(Test, Steps, Table);
	AddQuerySteps(Test, Steps, Table, Queries);
	AddPresetSteps(Test, Steps, Table);
	AddFilterSteps(Test, Steps, Table);
	AddCloseAllocsTableStep(Steps, Table);
	RunSteps(Test, MoveTemp(Steps));
}

void RunLlmTagsTest(FAutomationTestBase& Test, double TimeNear)
{
	TSharedRef<FAllocsTable> Table = MakeShared<FAllocsTable>();
	TArray<FStep> Steps;
	AddUseGameTraceSteps(Test, Steps);
	AddOpenAllocsTableStep(Test, Steps, Table);

	FLlmChecks Checks;
	Checks.TimeNear = TimeNear;
	Checks.MatchingTags = { TEXT("Animation"), TEXT("Audio"), TEXT("Lumen"), TEXT("Particles"), TEXT("Shaders"), TEXT("LoadMapMisc") };
	Checks.PresenceTags = { TEXT("Meshes"), TEXT("Nanite"), TEXT("Physics"), TEXT("RenderTargets"), TEXT("SceneRender"), TEXT("Textures"), TEXT("UObject") };
	Test.AddInfo(FString::Printf(TEXT("No 1 MiB check until UE-421840 is fixed: %s"), *FString::Join(Checks.PresenceTags, TEXT(", "))));
	Checks.TableTags = { TEXT("Trace"), TEXT("ProgramSize") };
	Checks.NoLlmTags = { TEXT("ProgramSize") };
	Checks.bUntaggedTraceFunctionsFail = true;
	AddLlmTagSteps(Test, Steps, Table, Checks);

	AddCloseAllocsTableStep(Steps, Table);
	RunSteps(Test, MoveTemp(Steps));
}

////////////////////////////////////////////////////////////////////////////////////////////////////

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMemoryGameStandaloneTracksTest, FString(TestPrefix) + TEXT("Standalone.MemoryTracks"), TestFlags)
bool FMemoryGameStandaloneTracksTest::RunTest(const FString& Parameters)
{
	RunTracksTest(*this);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMemoryGameStandaloneAllocsTableTest, FString(TestPrefix) + TEXT("Standalone.AllocsTable"), TestFlags)
bool FMemoryGameStandaloneAllocsTableTest::RunTest(const FString& Parameters)
{
	RunAllocsTableTest(*this, {
		{ ERule::aAf, { 5.0 } },
		{ ERule::afA, { 10.0 } },
		{ ERule::Aaf, { 10.0 } },
		{ ERule::aAfB, { 50.0, 60.0 } },
		{ ERule::AaBf, { 50.0, 60.0 } },
		{ ERule::AafB, { 50.0, 60.0 } },
		{ ERule::aABf, { 50.0, 60.0 } },
		{ ERule::AaBCf, { 50.0, 60.0, 70.0 } },
		{ ERule::AaBfC, { 50.0, 60.0, 70.0 } },
		{ ERule::aABfC, { 50.0, 60.0, 70.0 } },
		{ ERule::AaBCfD, { 50.0, 60.0, 70.0, 80.0 } },
	});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMemoryGameStandaloneLlmTagsTest, FString(TestPrefix) + TEXT("Standalone.LlmTagsVsAllocsTable"), TestFlags)
bool FMemoryGameStandaloneLlmTagsTest::RunTest(const FString& Parameters)
{
	RunLlmTagsTest(*this, 60.0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMemoryGameStandaloneSymbolCacheTest, FString(TestPrefix) + TEXT("Standalone.SymbolCache"), TestFlags)
bool FMemoryGameStandaloneSymbolCacheTest::RunTest(const FString& Parameters)
{
	TSharedRef<FFixture> Fixture = MakeShared<FFixture>();
	TSharedRef<FLogCapture> Log = MakeShared<FLogCapture>();
	TSharedRef<FAllocsTable> Table = MakeShared<FAllocsTable>();
	TArray<FStep> Steps;
	ExpectGameTraceAnalysisMessages(*this);
	Steps.Add({ TEXT("capture the log"), 1.0, [Log]() { GLog->AddOutputDevice(&Log.Get()); return true; } });
	AddOpenCopySteps(*this, Steps, Fixture, GetGameTracePath(), GetCopyFolder(TEXT("StandaloneSymbolCache")), ECacheCopy::None);

	AddResolvedWithoutCacheStep(*this, Steps);
	AddAnalysisErrorTotalsStep(*this, Steps, Log);
	AddCloseAndReopenCopySteps(*this, Steps, Fixture, Log);
	Steps.Add({ TEXT("symbols from the symbol cache"), 1.0, [this, Log]()
		{
			AddSymbolStatsInfo(*this, TEXT("Reopen"));
			const TArray<int64> Loaded = FindLoggedCounts(*Log, TEXT("[Modules] Loaded "), TEXT(" symbols from cache."));
			TestTrue(TEXT("Reopening the trace loads symbols from its symbol cache"), Loaded.Num() == 1 && Loaded.Last() > 0);
			TestTrue(TEXT("The symbol statistics count cached symbols"), GetSymbolStats().SymbolsCached > 0);
			return true;
		}, EStepKind::Check });
	AddOpenAllocsTableStep(*this, Steps, Table);
	AddQuerySteps(*this, Steps, Table, { { ERule::aAf, { 5.0 } } });
	AddCloseAllocsTableStep(Steps, Table);

	AddCloseCopySteps(Steps, Fixture, EAfterClose::OpenSmallTrace);
	Steps.Add({ TEXT("stop capturing the log"), 1.0, [Log]() { GLog->RemoveOutputDevice(&Log.Get()); return true; }, EStepKind::Cleanup });
	RunSteps(*this, MoveTemp(Steps));
	return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMemoryGamePackageTracksTest, FString(TestPrefix) + TEXT("Package.MemoryTracks"), TestFlags)
bool FMemoryGamePackageTracksTest::RunTest(const FString& Parameters)
{
	RunTracksTest(*this);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMemoryGamePackageAllocsTableTest, FString(TestPrefix) + TEXT("Package.AllocsTable"), TestFlags)
bool FMemoryGamePackageAllocsTableTest::RunTest(const FString& Parameters)
{
	TArray<FRuleQuery> Queries;
	for (ERule Rule : { ERule::aAf, ERule::afA, ERule::Aaf, ERule::aAfB, ERule::AaBf, ERule::aAfaBf, ERule::AfB, ERule::AaB, ERule::AafB, ERule::aABf,
		ERule::AaBCf, ERule::AaBfC, ERule::AoB, ERule::AiB })
	{
		Queries.Add({ Rule, { 5.0, 15.0, 30.0, 45.0 } });
	}
	// Windows that contain the shared markers' windows; on some agents' traces these still find few or no allocations, so none is a warning.
	Queries.Add({ ERule::aABfC, { 5.0, 15.0, 55.0 }, true });
	Queries.Add({ ERule::AaBCfD, { 5.0, 20.0, 25.0, 55.0 }, true });
	RunAllocsTableTest(*this, Queries);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMemoryGamePackageLlmTagsTest, FString(TestPrefix) + TEXT("Package.LlmTagsVsAllocsTable"), TestFlags)
bool FMemoryGamePackageLlmTagsTest::RunTest(const FString& Parameters)
{
	RunLlmTagsTest(*this, 30.0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMemoryGamePackageSymbolCacheTest, FString(TestPrefix) + TEXT("Package.SymbolCache"), TestFlags)
bool FMemoryGamePackageSymbolCacheTest::RunTest(const FString& Parameters)
{
	TSharedRef<FFixture> Fixture = MakeShared<FFixture>();
	TSharedRef<FLogCapture> Log = MakeShared<FLogCapture>();
	TSharedRef<FHiddenFiles> Hidden = MakeShared<FHiddenFiles>();
	TSharedRef<FGameModule> Game = MakeShared<FGameModule>();
	TSharedRef<FAllocsTable> Table = MakeShared<FAllocsTable>();
	TArray<FStep> Steps;
	ExpectGameTraceAnalysisMessages(*this);
	AddRestoreLeftoversStep(*this, Steps);
	Steps.Add({ TEXT("capture the log"), 1.0, [Log]() { GLog->AddOutputDevice(&Log.Get()); return true; } });
	AddOpenCopySteps(*this, Steps, Fixture, GetGameTracePath(), GetCopyFolder(TEXT("PackageSymbolCache")), ECacheCopy::None);

	AddResolvedWithoutCacheStep(*this, Steps);
	AddAnalysisErrorTotalsStep(*this, Steps, Log);
	Steps.Add({ TEXT("find the game executable"), 1.0, [this, Game]()
		{
			*Game = FindGameModule();
			TestFalse(TEXT("The trace lists the game executable"), Game->Path.IsEmpty());
			return true;
		} });
	AddCloseAndReopenCopySteps(*this, Steps, Fixture, Log);
	AddSwitchToSmallTraceSteps(*this, Steps, Fixture);
	Steps.Add({ TEXT("the symbol cache on closing the reopened copy"), 1.0, [this, Log]()
		{
			const TArray<int64> Added = FindLoggedCounts(*Log, TEXT("[Modules] Added "), TEXT(" symbols to the "));
			const TArray<int64> Saved = FindLoggedCounts(*Log, TEXT(" symbols to the "), TEXT(" previously saved symbols"));
			AddInfo(FString::Printf(TEXT("Second close: added %s symbols to %s previously saved"),
				Added.Num() > 0 ? *LexToString(Added.Last()) : TEXT("no"), Saved.Num() > 0 ? *LexToString(Saved.Last()) : TEXT("no")));
			TestTrue(TEXT("Closing the reopened trace keeps the symbols previously saved in its cache"), Saved.Num() > 0 && Saved.Last() > 0);
			return true;
		}, EStepKind::Check });
	Steps.Add({ TEXT("hide the game's binaries and reopen the copy"), 1.0, [this, Fixture, Log, Hidden, Game]()
		{
			if (Hidden->Hide(*this, Game->Path) && HideGameSymbols(*this, *Hidden, *Game))
			{
				Log->Reset();
				StartAnalysis(Fixture->TracePath);
			}
			return true;
		} });
	Steps.Add({ TEXT("analysis and symbol resolution without the game's binaries"), OpenTimeoutSeconds,
		[Fixture]() { return IsMemoryInsightsReady(Fixture->TracePath); } });
	Steps.Add({ TEXT("symbols from the cache without the game's binaries"), 1.0, [this, Log, Game]()
		{
			AddSymbolStatsInfo(*this, TEXT("Without binaries"));
			const FModuleState State = FindModuleState(Game->Base);
			AddInfo(FString::Printf(TEXT("Game module without its binaries: %s, %u symbols from the cache"),
				TraceServices::ModuleStatusToString(State.Status), State.CachedSymbols));
			TestTrue(TEXT("Without its binaries, the game module's symbols can't be loaded"),
				State.Status >= TraceServices::EModuleStatus::FailedStatusStart);
			const TArray<int64> Loaded = FindLoggedCounts(*Log, TEXT("[Modules] Loaded "), TEXT(" symbols from cache."));
			TestTrue(TEXT("Without the game's binaries, symbols are loaded from the cache"), Loaded.Num() == 1 && Loaded.Last() > 0);
			TestTrue(TEXT("The game module's symbols come from the cache"), State.CachedSymbols > 0);
			return true;
		}, EStepKind::Check });
	AddOpenAllocsTableStep(*this, Steps, Table);
	AddQuerySteps(*this, Steps, Table, { { ERule::aAf, { 5.0 } } });
	AddCloseAllocsTableStep(Steps, Table);

	Steps.Add({ TEXT("restore the game's binaries"), 1.0, [this, Hidden]() { Hidden->Restore(*this); return true; }, EStepKind::Cleanup });
	AddCloseCopySteps(Steps, Fixture, EAfterClose::OpenSmallTrace);
	Steps.Add({ TEXT("stop capturing the log"), 1.0, [Log]() { GLog->RemoveOutputDevice(&Log.Get()); return true; }, EStepKind::Cleanup });
	RunSteps(*this, MoveTemp(Steps));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMemoryGamePackageModulesLoadSymbolsTest, FString(TestPrefix) + TEXT("Package.ModulesLoadSymbols"), TestFlags)
bool FMemoryGamePackageModulesLoadSymbolsTest::RunTest(const FString& Parameters)
{
	const FString CopyFolder = GetCopyFolder(TEXT("PackageModulesLoadSymbols"));
	TSharedRef<FFixture> Fixture = MakeShared<FFixture>();
	// Cleanup puts its copies next to this folder, also when a step fails before the first copy.
	Fixture->Folder = CopyFolder;
	TSharedRef<FHiddenFiles> Hidden = MakeShared<FHiddenFiles>();
	TSharedRef<FGameModule> Game = MakeShared<FGameModule>();
	const FString SymbolsFolder = GetCopyFolder(TEXT("PackageModulesSymbols"));
	TSharedRef<FGraphEventRef> LoadTask = MakeShared<FGraphEventRef>();
	TArray<FStep> Steps;
	AddRestoreLeftoversStep(*this, Steps);
	AddUseGameTraceSteps(*this, Steps);
	Steps.Add({ TEXT("move the game's symbols to another folder"), 60.0, [this, Game, Hidden, SymbolsFolder]()
		{
			*Game = FindGameModule();
			const FString Pdb = Game->GetPdbPath();
			if (!TestFalse(TEXT("The trace lists the game executable"), Game->Path.IsEmpty())
				|| !TestTrue(TEXT("The game's symbols are next to its executable"), IFileManager::Get().FileExists(*Pdb)))
			{
				return true;
			}
			IFileManager::Get().DeleteDirectory(*SymbolsFolder, false, true);
			TestEqual(TEXT("The game's symbols are copied to another folder"),
				(int32)IFileManager::Get().Copy(*(SymbolsFolder / FPaths::GetCleanFilename(Pdb)), *Pdb), (int32)COPY_OK);
			HideGameSymbols(*this, *Hidden, *Game);
			return true;
		} });

	for (const bool bFromFile : { true, false })
	{
		const FString How = bFromFile ? TEXT("from the symbols file") : TEXT("from the folder with the symbols file");
		AddOpenCopySteps(*this, Steps, Fixture, GetGameTracePath(), CopyFolder, ECacheCopy::None);
		Steps.Add({ FString::Printf(TEXT("load the game's symbols %s"), *How), 1.0, [this, Game, SymbolsFolder, LoadTask, bFromFile]()
			{
				const TraceServices::EModuleStatus Status = FindModuleState(Game->Base).Status;
				AddInfo(FString::Printf(TEXT("Game module status before loading: %s"), TraceServices::ModuleStatusToString(Status)));
				if (TestTrue(TEXT("Without its symbols file, the game module's symbols are not loaded"),
					Status >= TraceServices::EModuleStatus::FailedStatusStart))
				{
					const FString Path = bFromFile ? SymbolsFolder / FPaths::GetCleanFilename(Game->GetPdbPath()) : SymbolsFolder;
					*LoadTask = LoadSymbolsUsingPath(Game->Base, Path);
					TestTrue(TEXT("Loading symbols starts"), LoadTask->IsValid());
				}
				return true;
			} });
		Steps.Add({ FString::Printf(TEXT("the game's symbols loaded %s"), *How), QueryTimeoutSeconds, [this, Game, LoadTask]()
			{
				if (LoadTask->IsValid() && !(*LoadTask)->IsComplete())
				{
					return false;
				}
				const FModuleState State = FindModuleState(Game->Base);
				AddSymbolStatsInfo(*this, TEXT("After loading"));
				AddInfo(FString::Printf(TEXT("Game module after loading: %u symbols resolved"), State.ResolvedSymbols));
				TestEqual(TEXT("The game module's status is Loaded"), FString(TraceServices::ModuleStatusToString(State.Status)),
					FString(TraceServices::ModuleStatusToString(TraceServices::EModuleStatus::Loaded)));
				return true;
			}, EStepKind::Check });
		TSharedRef<FAllocsTable> Table = MakeShared<FAllocsTable>();
		AddOpenAllocsTableStep(*this, Steps, Table);
		AddQuerySteps(*this, Steps, Table, { { ERule::aAf, { 5.0 } } });
		AddCloseAllocsTableStep(Steps, Table);
		if (bFromFile)
		{
			// The next open copies the trace again, which needs this copy's session released.
			AddSwitchToSmallTraceSteps(*this, Steps, Fixture);
		}
	}

	Steps.Add({ TEXT("restore the game's symbols"), 1.0, [this, Hidden]() { Hidden->Restore(*this); return true; }, EStepKind::Cleanup });
	AddCloseCopySteps(Steps, Fixture, EAfterClose::OpenSmallTrace);
	// The copy's session can keep the copied symbols file open until it is closed.
	Steps.Add({ TEXT("delete the copied symbols"), 1.0, [SymbolsFolder]()
		{
			IFileManager::Get().DeleteDirectory(*SymbolsFolder, false, true);
			return true;
		}, EStepKind::Cleanup });
	RunSteps(*this, MoveTemp(Steps));
	return true;
}

} // namespace UE::Insights::Automation::MemoryGameTraceTests

#endif // WITH_AUTOMATION_TESTS
