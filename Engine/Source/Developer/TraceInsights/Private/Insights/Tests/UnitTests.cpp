// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CborWriter.h"
#include "CoreTypes.h"
#include "Internationalization/Internationalization.h"
#include "Misc/AutomationTest.h"
#include "Misc/Guid.h"
#include "Misc/StringBuilder.h"
#include "Serialization/MemoryWriter.h"
#include "UObject/SoftObjectPath.h"
#include "InsightsCore/Common/AsyncOperationProgress.h"
#include "TraceServices/Model/ObjectProvider.h"
#include "Insights/ObjectProfiler/Common/ObjectOwnership.h"
#include "Insights/ObjectProfiler/IAssetInfoProvider.h"
#include "Insights/ObjectProfiler/ViewModels/ObjectGroupingByClassCategory.h"
#include "Insights/ObjectProfiler/ViewModels/ObjectGroupingByObjectName.h"
#include "Insights/ObjectProfiler/ViewModels/ObjectGroupingFlat.h"
#include "Insights/ObjectProfiler/ViewModels/ObjectNode.h"
#include "Insights/ObjectProfiler/ViewModels/ObjectReferencesModel.h"
#include "Insights/ObjectProfiler/ViewModels/SnapshotMetrics.h"
#include "Insights/Metrics/ViewModels/MetricsTable.h"
#include "Insights/TaskGraphProfiler/TaskGraphProfilerManager.h"
#include "Insights/Tests/InsightsTestUtils.h"
#include "Insights/TimingProfiler/ViewModels/VerseCallSites.h"
#include "Insights/TimingProfiler/ViewModels/VerseTimerName.h"
#include "TraceServices/Model/TasksProfiler.h"
#include "TraceServices/Model/TimingProfiler.h"

namespace UE::Insights::Automation
{

FString GetTraceInsightsUnitTestBaseName()
{
	return FString(TestNames::UnitTests) + TEXT("TraceInsights.");
}

//This test is a stub for Unreal Insights Automation Unit Tests.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTraceInsightsUnitTest, GetTraceInsightsUnitTestBaseName() + TEXT("Example"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FTraceInsightsUnitTest::RunTest(const FString& Parameters)
{
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseTimerNameTest, GetTraceInsightsUnitTestBaseName() + TEXT("VerseTimerName"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FVerseTimerNameTest::RunTest(const FString& Parameters)
{
	using namespace UE::Insights::TimingProfiler;

	auto Describe = [](FStringView Name) { return FString::Printf(TEXT("\"%.*s\""), Name.Len(), Name.GetData()); };

	auto TestSplits = [this, &Describe](FStringView QualifiedName, FStringView ExpectedScopePath, FStringView ExpectedFunction, FStringView ExpectedShortName)
	{
		const FString Description = Describe(QualifiedName);

		FVerseNameParts Parts;
		if (!TestTrue(Description + TEXT(" is a qualified Verse name"), SplitQualifiedVerseName(QualifiedName, Parts)))
		{
			return;
		}
		TestEqual(Description + TEXT(" scope path"), FString(Parts.ScopePath), FString(ExpectedScopePath));
		TestEqual(Description + TEXT(" function"), FString(Parts.Function), FString(ExpectedFunction));
		TestEqual(Description + TEXT(" short name"), FString(Parts.ShortName), FString(ExpectedShortName));
	};

	auto TestDoesNotSplit = [this, &Describe](FStringView Name)
	{
		const FString Description = Describe(Name);

		FVerseNameParts Parts;
		TestFalse(Description + TEXT(" is not a qualified Verse name"), SplitQualifiedVerseName(Name, Parts));
		TestEqual(Description + TEXT(" is displayed unchanged"), FString(GetVerseTimerDisplayName(Name, EVerseTimerNameDisplayMode::FunctionOnly)), FString(Name));
	};

	TestSplits(TEXTVIEW("(/Verse.org/Tests/Lib:)f(:int)"), TEXTVIEW("/Verse.org/Tests/Lib"), TEXTVIEW("f"), TEXTVIEW("f(:int)"));
	TestSplits(TEXTVIEW("(/invaliddomain/MyProject/verse_profiler_load_device:)ChurnIntegers(:int)"), TEXTVIEW("/invaliddomain/MyProject/verse_profiler_load_device"), TEXTVIEW("ChurnIntegers"), TEXTVIEW("ChurnIntegers(:int)"));
	TestSplits(TEXTVIEW("(/A:)f(:int,:?int)"), TEXTVIEW("/A"), TEXTVIEW("f"), TEXTVIEW("f(:int,:?int)"));
	TestSplits(TEXTVIEW("(/A:)f"), TEXTVIEW("/A"), TEXTVIEW("f"), TEXTVIEW("f"));

	// A qualified parameter type puts further parentheses after the leading qualifier.
	TestSplits(TEXTVIEW("(/A:)f(:(/B:)t)"), TEXTVIEW("/A"), TEXTVIEW("f"), TEXTVIEW("f(:(/B:)t)"));

	// Undecorated names, which is how <suspends> functions and all non-Verse timers are traced.
	TestDoesNotSplit(TEXTVIEW("OnBegin"));
	TestDoesNotSplit(TEXTVIEW(">bytecode"));
	TestDoesNotSplit(TEXTVIEW("__SpawnReturnImpl__"));
	TestDoesNotSplit(TEXTVIEW("FEngineLoop::Tick"));
	TestDoesNotSplit(TEXTVIEW("f(:int)"));

	TestDoesNotSplit(TEXTVIEW(""));
	TestDoesNotSplit(TEXTVIEW("("));
	TestDoesNotSplit(TEXTVIEW(")"));
	TestDoesNotSplit(TEXTVIEW("()f"));
	TestDoesNotSplit(TEXTVIEW("(:)"));
	TestDoesNotSplit(TEXTVIEW("(:)f"));
	TestDoesNotSplit(TEXTVIEW("(/A)f"));
	TestDoesNotSplit(TEXTVIEW("(/A:)"));

	const FStringView Name = TEXTVIEW("(/A/B:)Func(:int)");
	TestEqual(TEXT("Full keeps the qualifier"), FString(GetVerseTimerDisplayName(Name, EVerseTimerNameDisplayMode::Full)), FString(Name));
	TestEqual(TEXT("FunctionAndSignature drops the qualifier"), FString(GetVerseTimerDisplayName(Name, EVerseTimerNameDisplayMode::FunctionAndSignature)), FString(TEXTVIEW("Func(:int)")));
	TestEqual(TEXT("FunctionOnly drops the signature too"), FString(GetVerseTimerDisplayName(Name, EVerseTimerNameDisplayMode::FunctionOnly)), FString(TEXTVIEW("Func")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FObjectOwnershipStreamingCellTest, GetTraceInsightsUnitTestBaseName() + TEXT("ObjectOwnershipStreamingCell"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FObjectOwnershipStreamingCellTest::RunTest(const FString& Parameters)
{
	using namespace UE::Insights::ObjectProfiler::ObjectOwnership;

	TStringBuilder<512> SourceWorldPath;

	TestTrue(TEXT("A cell world maps to its map"), TryGetStreamingCellSourceWorldPath(TEXTVIEW("/cfeaa8f9-6837-49ed-a3ea-16dbeb06e2c9/MyProject2026_10_14_21/_Generated_/C4VFZZZDNXN578GRKDL5HZUMB.MyProject2026_10_14_21"), TEXTVIEW("MyProject2026_10_14_21"), SourceWorldPath));
	TestEqual(TEXT("Cell source world path"), FString(SourceWorldPath.ToView()), FString(TEXTVIEW("/cfeaa8f9-6837-49ed-a3ea-16dbeb06e2c9/MyProject2026_10_14_21.MyProject2026_10_14_21")));

	TestTrue(TEXT("An instanced cell package still maps to its map"), TryGetStreamingCellSourceWorldPath(TEXTVIEW("/MyProject/Maps/Island/_Generated_/CELL_LevelInstance_1.Island"), TEXTVIEW("Island"), SourceWorldPath));
	TestEqual(TEXT("Instanced cell source world path"), FString(SourceWorldPath.ToView()), FString(TEXTVIEW("/MyProject/Maps/Island.Island")));

	TestFalse(TEXT("A generated package not named like its folder is not a cell"), TryGetStreamingCellSourceWorldPath(TEXTVIEW("/ToolsetRegistry/ToolsetManifestSeed/_Generated_/GameplayCaptureCore.ToolsetManifest"), TEXTVIEW("ToolsetManifest"), SourceWorldPath));
	TestFalse(TEXT("An actor in a cell is not a cell world"), TryGetStreamingCellSourceWorldPath(TEXTVIEW("/MyProject/Island/_Generated_/CELL.Island:PersistentLevel.Prop_1"), TEXTVIEW("Prop_1"), SourceWorldPath));
	TestFalse(TEXT("A cell subobject path is not a cell world even with the map's name"), TryGetStreamingCellSourceWorldPath(TEXTVIEW("/MyProject/Island/_Generated_/CELL.Island:PersistentLevel"), TEXTVIEW("Island"), SourceWorldPath));
	TestFalse(TEXT("A world outside _Generated_ is not a cell"), TryGetStreamingCellSourceWorldPath(TEXTVIEW("/MyProject/Island.Island"), TEXTVIEW("Island"), SourceWorldPath));
	TestFalse(TEXT("An empty cell name is not a cell"), TryGetStreamingCellSourceWorldPath(TEXTVIEW("/MyProject/Island/_Generated_/.Island"), TEXTVIEW("Island"), SourceWorldPath));
	TestFalse(TEXT("A world named unlike the map is not a cell"), TryGetStreamingCellSourceWorldPath(TEXTVIEW("/MyProject/Island/_Generated_/CELL.Other"), TEXTVIEW("Other"), SourceWorldPath));

	TestEqual(TEXT("Cell name of a cell world"), FString(GetStreamingCellName(TEXTVIEW("/MyProject/Island/_Generated_/C4VFZZZ.Island"))), FString(TEXTVIEW("C4VFZZZ")));
	TestEqual(TEXT("Cell name of a cell package"), FString(GetStreamingCellName(TEXTVIEW("/MyProject/Island/_Generated_/C4VFZZZ_LevelInstance_1"))), FString(TEXTVIEW("C4VFZZZ_LevelInstance_1")));
	TestTrue(TEXT("No cell name outside _Generated_"), GetStreamingCellName(TEXTVIEW("/MyProject/Island.Island")).IsEmpty());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FObjectOwnershipPackageCacheTest, GetTraceInsightsUnitTestBaseName() + TEXT("ObjectOwnershipPackageCache"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FObjectOwnershipPackageCacheTest::RunTest(const FString& Parameters)
{
	using namespace UE::Insights::ObjectProfiler::ObjectOwnership;

	TestEqual(TEXT("Mount of a project package"), FString(GetOwnershipMountName(TEXTVIEW("/MyProject/Maps/Island"))), FString(TEXTVIEW("MyProject")));
	TestEqual(TEXT("Mount of a script package"), FString(GetOwnershipMountName(TEXTVIEW("/Script/Engine"))), FString(TEXTVIEW("Script")));
	TestEqual(TEXT("Mount of the engine transient package"), FString(GetOwnershipMountName(TEXTVIEW("/Engine/Transient"))), FString(TEXTVIEW("Engine")));

	TArray<FString> AskedPaths;
	auto AskProvider = [&AskedPaths](FStringView PackagePath) -> bool
	{
		AskedPaths.Emplace(PackagePath);
		return GetOwnershipMountName(PackagePath) == TEXTVIEW("MyProject");
	};

	FPackageOwnershipCache Cache;
	TestTrue(TEXT("A project package is owned"), Cache.IsOwned(TEXTVIEW("/MyProject/GameFeatureData"), AskProvider));
	TestTrue(TEXT("A project cell package is owned"), Cache.IsOwned(TEXTVIEW("/MyProject/Maps/Island/_Generated_/CELL"), AskProvider));
	TestTrue(TEXT("A project map package (converted source name) is owned"), Cache.IsOwned(TEXTVIEW("/MyProject/Maps/Island"), AskProvider));
	TestFalse(TEXT("A script package is not owned"), Cache.IsOwned(TEXTVIEW("/Script/Engine"), AskProvider));
	TestFalse(TEXT("The engine transient package is not owned"), Cache.IsOwned(TEXTVIEW("/Engine/Transient"), AskProvider));
	TestFalse(TEXT("A Fortnite package is not owned"), Cache.IsOwned(TEXTVIEW("/Game/Athena/Props/Wall"), AskProvider));
	TestFalse(TEXT("A second engine package reuses the engine answer"), Cache.IsOwned(TEXTVIEW("/Engine/EngineMaterials/Default"), AskProvider));

	TestEqual(TEXT("The provider is asked once per mount"), AskedPaths.Num(), 4);
	TestEqual(TEXT("Mounts asked"), Cache.GetNumMountsAsked(), 4);
	TestEqual(TEXT("Mounts owned"), Cache.GetNumMountsOwned(), 1);
	TestTrue(TEXT("The provider gets the first project package path, not the bare mount"), AskedPaths.Num() > 0 && AskedPaths[0] == TEXT("/MyProject/GameFeatureData"));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FObjectOwnershipRuntimePackageTest, GetTraceInsightsUnitTestBaseName() + TEXT("ObjectOwnershipRuntimePackage"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FObjectOwnershipRuntimePackageTest::RunTest(const FString& Parameters)
{
	using namespace UE::Insights::ObjectProfiler::ObjectOwnership;

	TestTrue(TEXT("/Engine/Transient"), IsRuntimeOnlyPackageName(TEXTVIEW("/Engine/Transient")));
	TestTrue(TEXT("/Transient"), IsRuntimeOnlyPackageName(TEXTVIEW("/Transient")));
	TestTrue(TEXT("/Transient/ThumbnailPreviewWorld"), IsRuntimeOnlyPackageName(TEXTVIEW("/Transient/ThumbnailPreviewWorld")));
	TestTrue(TEXT("/Temp/Untitled_1"), IsRuntimeOnlyPackageName(TEXTVIEW("/Temp/Untitled_1")));
	TestTrue(TEXT("/Memory/MainGrid_L0"), IsRuntimeOnlyPackageName(TEXTVIEW("/Memory/MainGrid_L0")));

	TestFalse(TEXT("/Engine/TransientX"), IsRuntimeOnlyPackageName(TEXTVIEW("/Engine/TransientX")));
	TestFalse(TEXT("/TransientX"), IsRuntimeOnlyPackageName(TEXTVIEW("/TransientX")));
	TestFalse(TEXT("/Game/Transient"), IsRuntimeOnlyPackageName(TEXTVIEW("/Game/Transient")));
	TestFalse(TEXT("/Engine/EngineMaterials"), IsRuntimeOnlyPackageName(TEXTVIEW("/Engine/EngineMaterials")));
	TestFalse(TEXT("/MyProject/Maps/Island"), IsRuntimeOnlyPackageName(TEXTVIEW("/MyProject/Maps/Island")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FObjectOwnershipClassifyTest, GetTraceInsightsUnitTestBaseName() + TEXT("ObjectOwnershipClassify"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FObjectOwnershipClassifyTest::RunTest(const FString& Parameters)
{
	using namespace UE::Insights::ObjectProfiler::ObjectOwnership;

	// Shaped like a UEFN island snapshot: the island map (by its converted source name) and a streaming cell under the
	// project mount, the host Fortnite map, runtime-only packages, a script package, a gap and two broken outer chains.
	TArray<FObjectOwnershipInput> Objects;
	auto AddObject = [&Objects](uint32 OuterId, FStringView PackagePath, uint64 SummaryBytes, bool bIsValid = true, uint32 NumReferencingActors = 0)
	{
		FObjectOwnershipInput& Input = Objects.AddDefaulted_GetRef();
		Input.OuterId = OuterId;
		Input.PackagePath = PackagePath;
		Input.SummaryBytes = SummaryBytes;
		Input.bIsValid = bIsValid;
		Input.NumReferencingActors = NumReferencingActors;
	};
	constexpr uint32 NoOuter = FObjectOwnershipInput::InvalidObjectId;
	AddObject(NoOuter, TEXTVIEW("/MyProject/MyProject2026"), 100);                // 0 island map package
	AddObject(0, FStringView(), 10);                                              // 1 World
	AddObject(1, FStringView(), 20);                                              // 2 PersistentLevel
	AddObject(2, FStringView(), 30, true, 1);                                     // 3 actor, referenced (owned, so not "used")
	AddObject(3, FStringView(), 40);                                              // 4 component
	AddObject(NoOuter, TEXTVIEW("/MyProject/MyProject2026/_Generated_/CELL1"), 5); // 5 cell package
	AddObject(5, FStringView(), 1000);                                            // 6 cell World
	AddObject(NoOuter, TEXTVIEW("/MyProject/GameFeatureData"), 0);                // 7
	AddObject(7, FStringView(), 1);                                               // 8
	AddObject(NoOuter, TEXTVIEW("/Engine/Transient"), 0);                         // 9
	AddObject(9, FStringView(), 200, true, 1);                                    // 10 dynamic material, referenced (temporary, so not "used")
	AddObject(NoOuter, TEXTVIEW("/Transient/ThumbnailPreviewWorld"), 2);          // 11
	AddObject(11, FStringView(), 3);                                              // 12
	AddObject(NoOuter, TEXTVIEW("/Script/Engine"), 7);                            // 13
	AddObject(13, FStringView(), 8);                                              // 14 class
	AddObject(NoOuter, TEXTVIEW("/VKEdit/Maps/VKEdit_EmptyOcean"), 9);            // 15 host world package
	AddObject(15, FStringView(), 11, true, 1);                                    // 16 player pawn, referenced: "used"
	AddObject(NoOuter, FStringView(), 999, false);                                // 17 gap
	AddObject(17, FStringView(), 13, true, 1);                                    // 18 outer is the gap, referenced (no package, so not "used")
	AddObject(1000, FStringView(), 17);                                           // 19 outer out of range

	TArray<FString> AskedPaths;
	const FObjectOwnershipResult Result = ClassifyObjects(Objects, [&AskedPaths](FStringView PackagePath) -> bool
		{
			AskedPaths.Emplace(PackagePath);
			return GetOwnershipMountName(PackagePath) == TEXTVIEW("MyProject");
		});

	if (!TestEqual(TEXT("One flag per object id"), Result.IsOwned.Num(), Objects.Num()))
	{
		return false;
	}
	for (int32 ObjectId = 0; ObjectId < Objects.Num(); ++ObjectId)
	{
		const bool bExpectedOwned = ObjectId <= 8;
		TestEqual(FString::Printf(TEXT("Object %d owned"), ObjectId), Result.IsOwned[ObjectId], bExpectedOwned);
	}

	TestEqual(TEXT("Owned packages"), Result.NumOwnedPackages, 3);
	TestEqual(TEXT("Owned objects"), Result.NumOwnedObjects, 9);
	TestEqual(TEXT("Mounts asked"), Result.NumMountsAsked, 5);
	TestEqual(TEXT("Mounts owned"), Result.NumMountsOwned, 1);
	TestEqual(TEXT("Provider calls"), AskedPaths.Num(), 5);
	TestTrue(TEXT("The provider gets the island map package path"), AskedPaths.Num() > 0 && AskedPaths[0] == TEXT("/MyProject/MyProject2026"));

	TestEqual(TEXT("Owned bytes"), int64(Result.OwnedBytes), int64(100 + 10 + 20 + 30 + 40 + 5 + 1000 + 0 + 1));
	TestEqual(TEXT("Runtime bytes"), int64(Result.RuntimeBytes), int64(0 + 200 + 2 + 3));
	TestEqual(TEXT("Other bytes"), int64(Result.OtherBytes), int64(7 + 8 + 9 + 11 + 13 + 17));
	TestEqual(TEXT("Used bytes: referenced objects in another real package"), int64(Result.UsedBytes), int64(11));

	if (TestEqual(TEXT("One other-package flag per object id"), Result.IsInOtherPackage.Num(), Objects.Num()))
	{
		for (int32 ObjectId = 0; ObjectId < Objects.Num(); ++ObjectId)
		{
			const bool bExpectedInOtherPackage = ObjectId >= 13 && ObjectId <= 16;
			TestEqual(FString::Printf(TEXT("Object %d in another package"), ObjectId), Result.IsInOtherPackage[ObjectId], bExpectedInOtherPackage);
		}

		// The rows and the footer agree: what the group shows is what UsedBytes counts.
		TestTrue(TEXT("The referenced host world object is used content"), IsUsedExternalContent(Result.IsInOtherPackage[16], 1));
		TestFalse(TEXT("A referenced object with no package is not"), IsUsedExternalContent(Result.IsInOtherPackage[18], 1));
		TestFalse(TEXT("A referenced object in a temporary package is not"), IsUsedExternalContent(Result.IsInOtherPackage[10], 1));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FObjectOwnershipSummaryBytesTest, GetTraceInsightsUnitTestBaseName() + TEXT("ObjectOwnershipSummaryBytes"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FObjectOwnershipSummaryBytesTest::RunTest(const FString& Parameters)
{
	using namespace UE::Insights::ObjectProfiler::ObjectOwnership;

	TestEqual(TEXT("Without total sizes: a package counts its exclusive size"), int64(GetSummaryBytes(ESummarySize::Exclusive, false, 80, 0)), int64(80));
	TestEqual(TEXT("Without total sizes: a top-level object counts its exclusive size"), int64(GetSummaryBytes(ESummarySize::Exclusive, true, 10, 100)), int64(10));
	TestEqual(TEXT("With total sizes: a top-level object counts its total"), int64(GetSummaryBytes(ESummarySize::TopLevelTotal, true, 10, 100)), int64(100));
	TestEqual(TEXT("With total sizes: a package counts nothing"), int64(GetSummaryBytes(ESummarySize::TopLevelTotal, false, 80, 0)), int64(0));
	TestEqual(TEXT("With total sizes: a sub-object counts nothing"), int64(GetSummaryBytes(ESummarySize::TopLevelTotal, false, 20, 90)), int64(0));

	// A snapshot with total sizes, fed the way the widget feeds it: each bucket must be the sum of the top-level Totals, which
	// is what the Assets preset's All row adds, even where a traced Total doesn't match the sizes under it.
	struct FTestObject
	{
		uint32 OuterId;
		FStringView PackagePath;
		uint64 ExclusiveBytes;
		uint64 TotalBytes;
	};
	constexpr uint32 NoOuter = FObjectOwnershipInput::InvalidObjectId;
	const FTestObject TestObjects[] =
	{
		{ NoOuter, TEXTVIEW("/MyProject/MyProject2026"), 80, 0 },  // 0 island map package
		{ 0, FStringView(), 10, 150 },                             // 1 World, Total above its subtree (garbage children)
		{ 1, FStringView(), 20, 90 },                              // 2 PersistentLevel
		{ 2, FStringView(), 70, 70 },                              // 3 actor
		{ NoOuter, TEXTVIEW("/Engine/Transient"), 80, 0 },         // 4
		{ 4, FStringView(), 200, 200 },                            // 5 dynamic material
		{ NoOuter, TEXTVIEW("/Script/ReplicationGraph"), 80, 0 },  // 6
		{ 6, FStringView(), 0, 0 },                                // 7 class default object, Total below its subtree
		{ 7, FStringView(), 5, 5 },                                // 8 its sub-object
	};

	TArray<FObjectOwnershipInput> Inputs;
	for (const FTestObject& TestObject : TestObjects)
	{
		const bool bIsTopLevel = TestObject.OuterId != NoOuter && TestObjects[TestObject.OuterId].OuterId == NoOuter;
		FObjectOwnershipInput& Input = Inputs.AddDefaulted_GetRef();
		Input.bIsValid = true;
		Input.OuterId = TestObject.OuterId;
		Input.PackagePath = TestObject.PackagePath;
		Input.SummaryBytes = GetSummaryBytes(ESummarySize::TopLevelTotal, bIsTopLevel, TestObject.ExclusiveBytes, TestObject.TotalBytes);
	}

	const FObjectOwnershipResult Result = ClassifyObjects(Inputs, [](FStringView PackagePath) -> bool
		{
			return GetOwnershipMountName(PackagePath) == TEXTVIEW("MyProject");
		});

	TestEqual(TEXT("Owned bytes are the island World's Total"), int64(Result.OwnedBytes), int64(150));
	TestEqual(TEXT("Runtime bytes"), int64(Result.RuntimeBytes), int64(200));
	TestEqual(TEXT("Other bytes are the class default object's Total"), int64(Result.OtherBytes), int64(0));
	TestEqual(TEXT("Ownership doesn't depend on the sizes"), Result.NumOwnedObjects, 4);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FObjectOwnershipOuterRoleTest, GetTraceInsightsUnitTestBaseName() + TEXT("ObjectOwnershipOuterRole"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FObjectOwnershipOuterRoleTest::RunTest(const FString& Parameters)
{
	using namespace UE::Insights::ObjectProfiler::ObjectOwnership;

	const FOuterLink Package;
	const FOuterLink WithOuter = { .bHasOuter = true };
	const FOuterLink OuterMissing = { .bIsOuterMissing = true };

	const EOuterMissingRole TopLevelMode = EOuterMissingRole::TopLevel;
	TestTrue(TEXT("A package is a root"), GetOuterRole(Package, FOuterLink(), TopLevelMode) == EOuterRole::Root);
	TestTrue(TEXT("An object outered to a package is top-level"), GetOuterRole(WithOuter, Package, TopLevelMode) == EOuterRole::TopLevel);
	TestTrue(TEXT("An object whose outer is missing is top-level"), GetOuterRole(OuterMissing, FOuterLink(), TopLevelMode) == EOuterRole::TopLevel);
	TestTrue(TEXT("An object outered to a top-level object is a sub-object"), GetOuterRole(WithOuter, WithOuter, TopLevelMode) == EOuterRole::SubObject);

	// The outer-missing outer has no outer either, but isn't a root: its inner's size is in its total, so the inner must
	// not count as top-level too.
	TestTrue(TEXT("An object outered to an outer-missing object is a sub-object"), GetOuterRole(WithOuter, OuterMissing, TopLevelMode) == EOuterRole::SubObject);

	const EOuterMissingRole RootMode = EOuterMissingRole::Root;
	TestTrue(TEXT("With traced totals, an object whose outer is missing is a root"), GetOuterRole(OuterMissing, FOuterLink(), RootMode) == EOuterRole::Root);
	TestTrue(TEXT("With traced totals, an object outered to an outer-missing object is top-level"), GetOuterRole(WithOuter, OuterMissing, RootMode) == EOuterRole::TopLevel);
	TestTrue(TEXT("With traced totals, an object outered to a package is still top-level"), GetOuterRole(WithOuter, Package, RootMode) == EOuterRole::TopLevel);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FObjectOwnershipShowOnlyTest, GetTraceInsightsUnitTestBaseName() + TEXT("ObjectOwnershipShowOnly"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FObjectOwnershipShowOnlyTest::RunTest(const FString& Parameters)
{
	using namespace UE::Insights::ObjectProfiler::ObjectOwnership;

	auto TestFlags = [this](const TCHAR* What, const FShowOnlyFilterFlags& Flags, bool bHideExternal, bool bHideNoReferencingActors, bool bHideSubObjects)
	{
		TestEqual(FString(What) + TEXT(": Hide External"), Flags.bHideObjectsExternalToProject, bHideExternal);
		TestEqual(FString(What) + TEXT(": Hide No Referencing Actors"), Flags.bHideObjectsWithZeroReferencingActors, bHideNoReferencingActors);
		TestEqual(FString(What) + TEXT(": Hide Sub-Objects"), Flags.bHideSubObjects, bHideSubObjects);
	};

	// Both filters on, then off in the order they were turned on: the UEFN defaults come back.
	{
		FShowOnlyFilterFlags Flags{ true, true, true };
		FSavedShowOnlyFilterFlags Saved;
		ApplyShowOnlyTransition(true, false, true, true, Flags, Saved);
		TestFlags(TEXT("Persistent on"), Flags, false, false, false);
		ApplyShowOnlyTransition(true, true, true, true, Flags, Saved);
		TestFlags(TEXT("Scene Graph on"), Flags, false, false, false);
		TestTrue(TEXT("The second filter doesn't overwrite the saved values"), Saved.bIsSaved && Saved.bHideObjectsExternalToProject && Saved.bHideObjectsWithZeroReferencingActors);
		ApplyShowOnlyTransition(false, true, true, true, Flags, Saved);
		TestFlags(TEXT("Persistent off, Scene Graph still on"), Flags, false, false, false);
		ApplyShowOnlyTransition(false, true, false, true, Flags, Saved);
		TestFlags(TEXT("Scene Graph off"), Flags, true, true, true);
		TestFalse(TEXT("The saved values are forgotten"), Saved.bIsSaved);
	}

	// The table writes a user's Hide No Referencing Actors change into the saved values while a Show-only filter is on.
	auto UserSetsHideNoReferencingActors = [](bool bHide, FShowOnlyFilterFlags& Flags, FSavedShowOnlyFilterFlags& Saved)
	{
		Flags.bHideObjectsWithZeroReferencingActors = bHide;
		if (Saved.bIsSaved)
		{
			Saved.bHideObjectsWithZeroReferencingActors = bHide;
		}
	};

	// Hide No Referencing Actors was off, the user turns it on while both filters are on: it stays on.
	{
		FShowOnlyFilterFlags Flags{ true, false, true };
		FSavedShowOnlyFilterFlags Saved;
		ApplyShowOnlyTransition(true, false, true, true, Flags, Saved);
		ApplyShowOnlyTransition(true, true, true, true, Flags, Saved);
		UserSetsHideNoReferencingActors(true, Flags, Saved);
		ApplyShowOnlyTransition(false, true, true, true, Flags, Saved);
		TestFlags(TEXT("One of two off keeps the user's choice"), Flags, false, true, false);
		ApplyShowOnlyTransition(false, true, false, false, Flags, Saved);
		TestFlags(TEXT("Last off after switching to a snapshot without total sizes"), Flags, true, true, false);
	}

	// A snapshot with total sizes was selected while a filter was on: sub-objects are hidden again.
	{
		FShowOnlyFilterFlags Flags{ true, true, false };
		FSavedShowOnlyFilterFlags Saved;
		ApplyShowOnlyTransition(true, false, true, false, Flags, Saved);
		ApplyShowOnlyTransition(false, true, false, true, Flags, Saved);
		TestFlags(TEXT("Switching to a snapshot with total sizes"), Flags, true, true, true);
	}

	// Turned back on while the first filter was on, then a second filter clears it: it still comes back at the end.
	{
		FShowOnlyFilterFlags Flags{ true, false, true };
		FSavedShowOnlyFilterFlags Saved;
		ApplyShowOnlyTransition(true, false, true, true, Flags, Saved);
		UserSetsHideNoReferencingActors(true, Flags, Saved);
		ApplyShowOnlyTransition(true, true, true, true, Flags, Saved);
		TestFlags(TEXT("Second filter on clears it for now"), Flags, false, false, false);
		ApplyShowOnlyTransition(false, true, true, true, Flags, Saved);
		ApplyShowOnlyTransition(false, true, false, true, Flags, Saved);
		TestFlags(TEXT("Both off keeps the user's re-enable"), Flags, true, true, true);
	}

	// The user turns Hide No Referencing Actors on and off again while a filter is on: the last choice (off) wins.
	{
		FShowOnlyFilterFlags Flags{ true, true, true };
		FSavedShowOnlyFilterFlags Saved;
		ApplyShowOnlyTransition(true, false, true, true, Flags, Saved);
		UserSetsHideNoReferencingActors(true, Flags, Saved);
		UserSetsHideNoReferencingActors(false, Flags, Saved);
		ApplyShowOnlyTransition(false, true, false, true, Flags, Saved);
		TestFlags(TEXT("Explicit off during the filter"), Flags, true, false, true);
	}

	// Full Insights (no preset rule): the user's own "Hide sub-objects" choice survives.
	{
		FShowOnlyFilterFlags Flags{ false, false, true };
		FSavedShowOnlyFilterFlags Saved;
		ApplyShowOnlyTransition(true, false, true, TOptional<bool>(), Flags, Saved);
		Flags.bHideSubObjects = true;
		ApplyShowOnlyTransition(false, true, false, TOptional<bool>(), Flags, Saved);
		TestFlags(TEXT("Checked while the filter was on"), Flags, false, false, true);

		Flags.bHideSubObjects = false;
		ApplyShowOnlyTransition(true, false, true, TOptional<bool>(), Flags, Saved);
		ApplyShowOnlyTransition(false, true, false, TOptional<bool>(), Flags, Saved);
		TestFlags(TEXT("Unchecked before the filter"), Flags, false, false, false);
	}

	// Nothing was on and nothing is on: no change.
	{
		FShowOnlyFilterFlags Flags{ true, false, false };
		FSavedShowOnlyFilterFlags Saved;
		ApplyShowOnlyTransition(false, false, false, true, Flags, Saved);
		TestFlags(TEXT("Off to off"), Flags, true, false, false);
		TestFalse(TEXT("Off to off saves nothing"), Saved.bIsSaved);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FObjectOwnershipFiltersTest, GetTraceInsightsUnitTestBaseName() + TEXT("ObjectOwnershipFilters"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FObjectOwnershipFiltersTest::RunTest(const FString& Parameters)
{
	using namespace UE::Insights::ObjectProfiler::ObjectOwnership;

	TestTrue(TEXT("Owned objects skip the referencing-actor filter"), IsExemptFromReferencingActorsFilter(true, true));
	TestFalse(TEXT("External objects don't"), IsExemptFromReferencingActorsFilter(true, false));
	TestFalse(TEXT("Without package ownership nothing is exempt"), IsExemptFromReferencingActorsFilter(false, true));
	TestFalse(TEXT("Without package ownership, external objects aren't exempt either"), IsExemptFromReferencingActorsFilter(false, false));

	auto Banner = [](bool bAllRowsFilteredOut, bool bUsePackageOwnership, bool bHideExternal, bool bHideNoReferencingActors, bool bShowOnlySceneGraph, bool bShowOnlyPersistentLevel, int32 NumOwnedObjects)
	{
		FBannerInputs Inputs;
		Inputs.bAllRowsFilteredOut = bAllRowsFilteredOut;
		Inputs.bUsePackageOwnership = bUsePackageOwnership;
		Inputs.bHideObjectsExternalToProject = bHideExternal;
		Inputs.bHideObjectsWithZeroReferencingActors = bHideNoReferencingActors;
		Inputs.bShowOnlySceneGraphObjects = bShowOnlySceneGraph;
		Inputs.bShowOnlyPersistentLevelObjects = bShowOnlyPersistentLevel;
		Inputs.NumOwnedObjects = NumOwnedObjects;
		return int32(ChooseBanner(Inputs));
	};

	TestEqual(TEXT("Rows to show"), Banner(false, true, true, true, false, false, 0), int32(EObjectTableBanner::Default));
	TestEqual(TEXT("Nothing owned"), Banner(true, true, true, true, false, false, 0), int32(EObjectTableBanner::NoProjectObjects));
	TestEqual(TEXT("Owned objects filtered out"), Banner(true, true, true, true, false, false, 9), int32(EObjectTableBanner::ProjectObjectsFilteredOut));
	TestEqual(TEXT("Package ownership off keeps the old banner"), Banner(true, false, true, true, false, false, 0), int32(EObjectTableBanner::ExternalObjectsFilteredOut));
	TestEqual(TEXT("Scene Graph only"), Banner(true, true, false, false, true, false, 9), int32(EObjectTableBanner::NoSceneGraphObjects));
	TestEqual(TEXT("Persistent Level only"), Banner(true, true, false, false, false, true, 9), int32(EObjectTableBanner::NoPersistentLevelObjects));
	TestEqual(TEXT("Referencing actors filter emptied the view"), Banner(true, true, false, true, false, false, 0), int32(EObjectTableBanner::ReferencingActorsFilteredOut));
	TestEqual(TEXT("Owned objects are exempt, so another filter emptied the view"), Banner(true, true, false, true, false, false, 9), int32(EObjectTableBanner::ProjectObjectsFilteredOut));
	TestEqual(TEXT("Package ownership off, referencing actors filter on"), Banner(true, false, false, true, false, false, 0), int32(EObjectTableBanner::Default));

	FBannerInputs LivenessInputs;
	LivenessInputs.bAllRowsFilteredOut = true;
	LivenessInputs.bUsePackageOwnership = true;
	LivenessInputs.bHideObjectsExternalToProject = true;
	LivenessInputs.bHideObjectsWithZeroReferencingActors = true;
	LivenessInputs.LivenessFilter = TraceServices::EObjectLiveness::PendingGC;
	TestEqual(TEXT("A liveness filter overrides the other filters, so it names itself"), int32(ChooseBanner(LivenessInputs)), int32(EObjectTableBanner::LivenessRowsFilteredOut));
	LivenessInputs.bHasFilterConfiguratorConditions = true;
	TestEqual(TEXT("The filter configurator, which the liveness filter doesn't override, may have emptied the table"), int32(ChooseBanner(LivenessInputs)), int32(EObjectTableBanner::Default));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FObjectOwnershipUsedContentTest, GetTraceInsightsUnitTestBaseName() + TEXT("ObjectOwnershipUsedContent"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FObjectOwnershipUsedContentTest::RunTest(const FString& Parameters)
{
	using namespace UE::Insights::ObjectProfiler::ObjectOwnership;

	TestTrue(TEXT("Referenced, in another package"), IsUsedExternalContent(true, 1));
	TestFalse(TEXT("Not in another package: the project's, a temporary or no package"), IsUsedExternalContent(false, 1));
	TestFalse(TEXT("No referencing actors"), IsUsedExternalContent(true, 0));

	TestTrue(TEXT("A native class"), IsInNativeTypePackage(TEXTVIEW("/Script/Engine.StaticMesh")));
	TestTrue(TEXT("A Verse native (VNI) class"), IsInNativeTypePackage(TEXTVIEW("/EntityFramework/_Verse/VNI/Component.mesh_component")));
	TestFalse(TEXT("A Fortnite Blueprint class"), IsInNativeTypePackage(TEXTVIEW("/Game/Props/BP_Chest.BP_Chest_C")));
	TestFalse(TEXT("A project Verse class"), IsInNativeTypePackage(TEXTVIEW("/MyProject/_Verse.my_device")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FObjectOwnershipMaskIdentityTest, GetTraceInsightsUnitTestBaseName() + TEXT("ObjectOwnershipMaskIdentity"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FObjectOwnershipMaskIdentityTest::RunTest(const FString& Parameters)
{
	using namespace UE::Insights::ObjectProfiler::ObjectOwnership;

	int32 NumProviderCalls = 0;
	bool bProviderMasks = false;
	auto ShouldMask = [&NumProviderCalls, &bProviderMasks](bool bIsField, bool bIsInNativeTypePackage, bool bIsOwned, bool bHasMatchedAsset)
	{
		FMaskIdentityInputs Inputs;
		Inputs.bIsField = bIsField;
		Inputs.bIsInNativeTypePackage = bIsInNativeTypePackage;
		Inputs.bIsOwnedByCurrentProject = bIsOwned;
		Inputs.bHasMatchedAsset = bHasMatchedAsset;
		return ShouldMaskIdentity(Inputs, [&NumProviderCalls, &bProviderMasks]()
			{
				++NumProviderCalls;
				return bProviderMasks;
			});
	};

	bProviderMasks = true;
	TestFalse(TEXT("A native type is never masked"), ShouldMask(true, true, false, true));
	TestFalse(TEXT("The project's matched object is never masked"), ShouldMask(false, false, true, true));
	TestFalse(TEXT("The project's unmatched object is never masked"), ShouldMask(false, false, true, false));
	TestFalse(TEXT("The project's Blueprint class is never masked"), ShouldMask(true, false, true, false));
	TestEqual(TEXT("None of them asks the provider"), NumProviderCalls, 0);

	TestTrue(TEXT("A Blueprint class follows the provider for its asset"), ShouldMask(true, false, false, true));
	bProviderMasks = false;
	TestFalse(TEXT("An exposed asset is not masked"), ShouldMask(false, false, false, true));
	TestEqual(TEXT("A matched object asks the provider"), NumProviderCalls, 2);

	TestTrue(TEXT("An unmatched object is masked"), ShouldMask(false, false, false, false));
	TestTrue(TEXT("An unmatched Blueprint class is masked"), ShouldMask(true, false, false, false));
	TestEqual(TEXT("Unmatched objects don't ask the provider"), NumProviderCalls, 2);

	return true;
}

namespace ObjectGroupingTests
{

using namespace UE::Insights::ObjectProfiler;

TSharedRef<FObjectNode> MakeObjectNode(uint32 ObjectId, const TCHAR* Name, bool bIsOwned, int32 NumReferencingActors, bool bIsInTemporaryPackage = false)
{
	TraceServices::FObjectInfo ObjectInfo;
	ObjectInfo.Id = ObjectId;
	ObjectInfo.Name = Name;
	TSharedRef<FObjectNode> Node = MakeShared<FObjectNode>(TWeakPtr<FObjectTable>(), ObjectInfo);
	Node->SetOwnedByCurrentProject(bIsOwned);
	Node->SetIsInOtherPackage(!bIsOwned && !bIsInTemporaryPackage);
	if (NumReferencingActors > 0)
	{
		TSet<FActorInfo> Actors;
		for (int32 ActorIndex = 0; ActorIndex < NumReferencingActors; ++ActorIndex)
		{
			Actors.Add(FActorInfo(FSoftObjectPath(FString::Printf(TEXT("/MyProject/Island.Island:PersistentLevel.Actor_%d"), ActorIndex)), FGuid()));
		}
		Node->SetMatchedActors(MakeShared<FActorSet>(MoveTemp(Actors)));
	}
	return Node;
}

TSharedRef<FCustomTableTreeNode> MakeRoot()
{
	return MakeShared<FCustomTableTreeNode>(TWeakPtr<FTable>(), FText::FromString(TEXT("Root")));
}

const FUsedContentGroupNode* FindUsedContentGroup(const FBaseTreeNode& Parent)
{
	for (const FBaseTreeNodePtr& Child : Parent.GetChildren())
	{
		if (Child->Is<FUsedContentGroupNode>())
		{
			return &Child->As<FUsedContentGroupNode>();
		}
	}
	return nullptr;
}

// A class category group holding one object of SystemMemoryBytes, with its size computed as the grouping does.
TSharedRef<FClassObjectGroupNode> MakeCategory(const TCHAR* Name, uint32 ObjectId, uint64 SystemMemoryBytes)
{
	TraceServices::FObjectInfo ObjectInfo;
	ObjectInfo.Id = ObjectId;
	ObjectInfo.Name = Name;
	ObjectInfo.SystemMemoryBytes = SystemMemoryBytes;
	const TSharedRef<FClassObjectGroupNode> Category = MakeShared<FClassObjectGroupNode>(TWeakPtr<FTable>(), FText::FromString(Name), FObjectNode::InvalidObjectId);
	Category->AddChildAndSetParent(MakeShared<FObjectNode>(TWeakPtr<FObjectTable>(), ObjectInfo));
	Category->UpdateEstimatedMemory(int64(SystemMemoryBytes), false);
	return Category;
}

} // namespace ObjectGroupingTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FObjectGroupingFlatUsedContentTest, GetTraceInsightsUnitTestBaseName() + TEXT("ObjectGroupingFlatUsedContent"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FObjectGroupingFlatUsedContentTest::RunTest(const FString& Parameters)
{
	using namespace ObjectGroupingTests;

	TArray<FTableTreeNodePtr> Nodes;
	Nodes.Add(MakeObjectNode(1, TEXT("Owned"), true, 0));
	Nodes.Add(MakeObjectNode(2, TEXT("Used"), false, 2));
	Nodes.Add(MakeObjectNode(3, TEXT("Unreferenced"), false, 0));
	Nodes.Add(MakeObjectNode(4, TEXT("Temporary"), false, 1, true));
	Nodes.Add(MakeObjectNode(5, TEXT("UsedToo"), false, 1));

	bool bIsGroupEnabled = true;
	bool bIsGroupExpanded = false;
	FUsedContentGroupText GroupText;
	GroupText.Name = FText::FromString(TEXT("Used by the project"));
	GroupText.Description = FText::FromString(TEXT("What the project uses"));
	const FObjectGroupingFlat Grouping(
		[&bIsGroupEnabled]() { return bIsGroupEnabled; },
		[&bIsGroupExpanded]() { return bIsGroupExpanded; },
		[&GroupText]() { return GroupText; });
	FAsyncOperationProgress Progress;

	auto Group = [this, &Grouping, &Progress](const TArray<FTableTreeNodePtr>& InNodes) -> FBaseTreeNodePtr
	{
		const TSharedRef<FCustomTableTreeNode> Root = MakeRoot();
		Grouping.GroupNodes(InNodes, *Root, TWeakPtr<FTable>(), Progress);
		const FBaseTreeNodePtr All = Root->GetChildrenCount() == 1 ? Root->GetChildren()[0] : FBaseTreeNodePtr();
		const FUsedContentGroupNode* UsedContentGroup = All.IsValid() ? FindUsedContentGroup(*All) : nullptr;
		this->TestTrue(TEXT("FindUsedContentGroup finds what the grouping built"), FObjectGroupingFlat::FindUsedContentGroup(*Root).Get() == UsedContentGroup);
		return All;
	};

	{
		const FBaseTreeNodePtr All = Group(Nodes);
		if (!TestTrue(TEXT("One All node"), All.IsValid()))
		{
			return false;
		}
		TestEqual(TEXT("All holds the other rows and the group"), All->GetChildrenCount(), 4);
		TestTrue(TEXT("All records the group"), All->Is<FObjectAllGroupNode>() && All->As<FObjectAllGroupNode>().GetUsedContentGroup().IsValid());
		TestTrue(TEXT("The group is the last child of All"), All->GetChildrenCount() > 0 && All->GetChildren().Last()->Is<FUsedContentGroupNode>());
		const FUsedContentGroupNode* UsedContentGroup = FindUsedContentGroup(*All);
		if (TestNotNull(TEXT("The group is under All"), UsedContentGroup))
		{
			TestEqual(TEXT("The group holds the referenced rows from other packages"), UsedContentGroup->GetChildrenCount(), 2);
			TestFalse(TEXT("The group starts collapsed"), UsedContentGroup->IsExpanded());
			TestTrue(TEXT("The group takes the view's name"), UsedContentGroup->GetDisplayName().EqualTo(GroupText.Name));
			TestTrue(TEXT("The group takes the view's tooltip"), UsedContentGroup->GetTooltipText().EqualTo(GroupText.Description));
			TestTrue(TEXT("Its rows have it as their parent"), UsedContentGroup->GetChildrenCount() > 0 && UsedContentGroup->GetChildren()[0]->GetParent().Get() == UsedContentGroup);
		}
	}

	{
		bIsGroupExpanded = true;
		const FBaseTreeNodePtr All = Group(Nodes);
		const FUsedContentGroupNode* UsedContentGroup = All.IsValid() ? FindUsedContentGroup(*All) : nullptr;
		TestTrue(TEXT("The group starts expanded when it was left expanded"), UsedContentGroup && UsedContentGroup->IsExpanded());
	}

	{
		bIsGroupEnabled = false;
		const FBaseTreeNodePtr All = Group(Nodes);
		TestTrue(TEXT("Disabled: every row is under All"), All.IsValid() && All->GetChildrenCount() == Nodes.Num());
		TestTrue(TEXT("Disabled: no group"), All.IsValid() && !FindUsedContentGroup(*All));
		TestTrue(TEXT("Disabled: the base All node"), All.IsValid() && !All->Is<FObjectAllGroupNode>());
	}

	{
		// Grouped below the Root, as after another grouping.
		bIsGroupEnabled = true;
		const TSharedRef<FCustomTableTreeNode> Root = MakeRoot();
		const TSharedRef<FCustomTableTreeNode> Outer = MakeShared<FCustomTableTreeNode>(TWeakPtr<FTable>(), FText::FromString(TEXT("Outer")));
		Root->AddChildAndSetParent(Outer);
		Grouping.GroupNodes(Nodes, *Outer, TWeakPtr<FTable>(), Progress);
		const FBaseTreeNodePtr All = Outer->GetChildrenCount() == 1 ? Outer->GetChildren()[0] : FBaseTreeNodePtr();
		TestTrue(TEXT("Below the Root: no group"), All.IsValid() && !All->Is<FObjectAllGroupNode>() && !FindUsedContentGroup(*All));
	}

	{
		bIsGroupEnabled = true;
		const TArray<FTableTreeNodePtr> OwnedOnly = { MakeObjectNode(6, TEXT("Owned"), true, 3) };
		const FBaseTreeNodePtr All = Group(OwnedOnly);
		TestTrue(TEXT("Nothing qualifies: no group"), All.IsValid() && All->GetChildrenCount() == 1 && !FindUsedContentGroup(*All));
		TestTrue(TEXT("Nothing qualifies: the base All node keeps its rows"), All.IsValid() && !All->Is<FObjectAllGroupNode>());
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FObjectGroupingByObjectNameMaskedTest, GetTraceInsightsUnitTestBaseName() + TEXT("ObjectGroupingByObjectNameMasked"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FObjectGroupingByObjectNameMaskedTest::RunTest(const FString& Parameters)
{
	using namespace ObjectGroupingTests;

	TArray<TSharedRef<FObjectNode>> MaskedNodes = { MakeObjectNode(1, TEXT("SharedName"), false, 1), MakeObjectNode(2, TEXT("SharedName"), false, 1) };
	for (const TSharedRef<FObjectNode>& Node : MaskedNodes)
	{
		Node->SetIdentityMasked(true);
	}

	TArray<FTableTreeNodePtr> Nodes;
	Nodes.Append(MaskedNodes);
	Nodes.Add(MakeObjectNode(3, TEXT("Rock"), true, 0));
	Nodes.Add(MakeObjectNode(4, TEXT("Rock"), true, 0));

	const FObjectGroupingByObjectName Grouping;
	FAsyncOperationProgress Progress;
	const TSharedRef<FCustomTableTreeNode> Root = MakeRoot();
	Grouping.GroupNodes(Nodes, *Root, TWeakPtr<FTable>(), Progress);

	int32 NumMaskedLeaves = 0;
	int32 NumNameGroups = 0;
	for (const FBaseTreeNodePtr& Child : Root->GetChildren())
	{
		if (Child->Is<FObjectNode>() && Child->As<FObjectNode>().IsIdentityMasked())
		{
			++NumMaskedLeaves;
		}
		else if (Child->IsGroup())
		{
			++NumNameGroups;
			TestEqual(TEXT("The unmasked rows with the same name merge"), Child->GetChildrenCount(), 2);
		}
	}
	TestEqual(TEXT("Masked rows with the same real name stay separate"), NumMaskedLeaves, 2);
	TestEqual(TEXT("One name group"), NumNameGroups, 1);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FObjectGroupingCategoryFilterUsedContentTest, GetTraceInsightsUnitTestBaseName() + TEXT("ObjectGroupingCategoryFilterUsedContent"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FObjectGroupingCategoryFilterUsedContentTest::RunTest(const FString& Parameters)
{
	using namespace ObjectGroupingTests;

	// Without a view there is no asset info provider, so objects go to the "<Invalid>" class group, which the filter folds away.
	FObjectGroupingByClassCategory Grouping{ TWeakPtr<SObjectTableTreeView>() };
	Grouping.SetShouldTryUpdateSegmentedBarGraph(false);
	Grouping.SetCategoryFilter(TArray<FString>{ FString(TEXT("Static Mesh")) });
	FAsyncOperationProgress Progress;

	// The group's rows are grouped first, then All's with the group among them, as GroupNodesRec does.
	const TSharedRef<FUsedContentGroupNode> UsedContentGroup = MakeShared<FUsedContentGroupNode>(TWeakPtr<FTable>(), FUsedContentGroupText::Get(nullptr));
	const TSharedRef<FObjectNode> UsedRow = MakeObjectNode(1, TEXT("Used"), false, 1);
	Grouping.GroupNodes(TArray<FTableTreeNodePtr>{ UsedRow }, *UsedContentGroup, TWeakPtr<FTable>(), Progress);

	const FBaseTreeNode* GroupCategory = UsedContentGroup->GetChildrenCount() == 1 ? UsedContentGroup->GetChildren()[0].Get() : nullptr;
	TestTrue(TEXT("The group's own call leaves its category unfiltered, for the bar"), GroupCategory && GroupCategory->Is<FClassObjectGroupNode>() && UsedRow->GetParent().Get() == GroupCategory);

	TArray<FTableTreeNodePtr> Nodes;
	Nodes.Add(MakeObjectNode(2, TEXT("Owned"), true, 0));
	Nodes.Add(MakeObjectNode(3, TEXT("OwnedToo"), true, 0));
	Nodes.Add(UsedContentGroup);

	const TSharedRef<FCustomTableTreeNode> Root = MakeRoot();
	Grouping.GroupNodes(Nodes, *Root, TWeakPtr<FTable>(), Progress);

	TestTrue(TEXT("The group stays a direct child"), FindUsedContentGroup(*Root) == &UsedContentGroup.Get());
	TestEqual(TEXT("The group and \"Other Categories\""), Root->GetChildrenCount(), 2);
	if (TestEqual(TEXT("The parent's call filters the group's categories"), UsedContentGroup->GetChildrenCount(), 1))
	{
		const FBaseTreeNodePtr& GroupOtherCategories = UsedContentGroup->GetChildren()[0];
		TestTrue(TEXT("The filtered-out category folds into the group's own \"Other Categories\""), GroupOtherCategories.Get() != GroupCategory && GroupOtherCategories->Is<FClassObjectGroupNode>());
		TestTrue(TEXT("The group keeps its row"), UsedRow->GetParent() == GroupOtherCategories);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FObjectGroupingCategoryFilterSubGroupsTest, GetTraceInsightsUnitTestBaseName() + TEXT("ObjectGroupingCategoryFilterSubGroups"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FObjectGroupingCategoryFilterSubGroupsTest::RunTest(const FString& Parameters)
{
	using namespace ObjectGroupingTests;

	FObjectGroupingByClassCategory Grouping{ TWeakPtr<SObjectTableTreeView>() };
	Grouping.SetShouldTryUpdateSegmentedBarGraph(false);
	Grouping.SetCategoryFilter(TArray<FString>{ FString(TEXT("Static Mesh")) });
	FAsyncOperationProgress Progress;

	// Root > { Owned, Group > { SubGroup > { Freed } } }, regrouped deepest first, as GroupNodesRec does.
	const TSharedRef<FUsedContentGroupNode> UsedContentGroup = MakeShared<FUsedContentGroupNode>(TWeakPtr<FTable>(), FUsedContentGroupText::Get(nullptr));
	const TSharedRef<FUsedContentSubGroupNode> SubGroup = MakeShared<FUsedContentSubGroupNode>(TWeakPtr<FTable>(), FText::FromString(TEXT("Freed")), FText::GetEmpty());
	const TSharedRef<FObjectNode> FreedRow = MakeObjectNode(1, TEXT("Freed"), false, 1);
	Grouping.GroupNodes(TArray<FTableTreeNodePtr>{ FreedRow }, *SubGroup, TWeakPtr<FTable>(), Progress);
	const FBaseTreeNode* SubGroupCategory = SubGroup->GetChildrenCount() == 1 ? SubGroup->GetChildren()[0].Get() : nullptr;
	Grouping.GroupNodes(TArray<FTableTreeNodePtr>{ SubGroup }, *UsedContentGroup, TWeakPtr<FTable>(), Progress);

	const TSharedRef<FCustomTableTreeNode> Root = MakeRoot();
	Grouping.GroupNodes(TArray<FTableTreeNodePtr>{ MakeObjectNode(2, TEXT("Owned"), true, 0), UsedContentGroup }, *Root, TWeakPtr<FTable>(), Progress);

	TestTrue(TEXT("The sub-group stays under the group"), UsedContentGroup->GetChildrenCount() == 1 && UsedContentGroup->GetChildren()[0].Get() == &SubGroup.Get());
	if (TestEqual(TEXT("The parent's call filters the sub-group's categories"), SubGroup->GetChildrenCount(), 1))
	{
		const FBaseTreeNodePtr& OtherCategories = SubGroup->GetChildren()[0];
		TestTrue(TEXT("The filtered-out category folds into the sub-group's own \"Other Categories\""), OtherCategories.Get() != SubGroupCategory && OtherCategories->Is<FClassObjectGroupNode>());
		TestTrue(TEXT("The sub-group keeps its row"), FreedRow->GetParent() == OtherCategories);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FObjectGroupingCategoryBreakdownTest, GetTraceInsightsUnitTestBaseName() + TEXT("ObjectGroupingCategoryBreakdown"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FObjectGroupingCategoryBreakdownTest::RunTest(const FString& Parameters)
{
	using namespace ObjectGroupingTests;

	// All > { Texture (100), Actor (40), Group > { Texture (300), Sound Wave (50) } }
	const TSharedRef<FCustomTableTreeNode> All = MakeShared<FCustomTableTreeNode>(TWeakPtr<FTable>(), FText::FromString(TEXT("All")));
	const TSharedRef<FUsedContentGroupNode> UsedContentGroup = MakeShared<FUsedContentGroupNode>(TWeakPtr<FTable>(), FUsedContentGroupText::Get(nullptr));
	All->AddChildAndSetParent(MakeCategory(TEXT("Texture"), 1, 100));
	All->AddChildAndSetParent(MakeCategory(TEXT("Actor"), 2, 40));
	All->AddChildAndSetParent(UsedContentGroup);
	UsedContentGroup->AddChildAndSetParent(MakeCategory(TEXT("Texture"), 3, 300));
	UsedContentGroup->AddChildAndSetParent(MakeCategory(TEXT("Sound Wave"), 4, 50));

	using FCategoryBreakdownEntry = FObjectGroupingByClass::FCategoryBreakdownEntry;
	const TArray<FCategoryBreakdownEntry> Breakdown = FObjectGroupingByClass::GetCategoryBreakdown(*All);
	if (!TestEqual(TEXT("One entry per category name, and none for the group"), Breakdown.Num(), 3))
	{
		return false;
	}

	TestEqual(TEXT("All's categories come first"), Breakdown[0].Category, FString(TEXT("Texture")));
	TestEqual(TEXT("A category in both adds the group's part"), Breakdown[0].MemorySize, int64(400));
	TestEqual(TEXT("A category in both records the group's part"), Breakdown[0].UsedContentMemorySize, int64(300));

	TestEqual(TEXT("A project-only category"), Breakdown[1].Category, FString(TEXT("Actor")));
	TestEqual(TEXT("A project-only category: size"), Breakdown[1].MemorySize, int64(40));
	TestEqual(TEXT("A project-only category: nothing from the group"), Breakdown[1].UsedContentMemorySize, int64(0));

	TestEqual(TEXT("A group-only category"), Breakdown[2].Category, FString(TEXT("Sound Wave")));
	TestEqual(TEXT("A group-only category: size"), Breakdown[2].MemorySize, int64(50));
	TestEqual(TEXT("A group-only category: all from the group"), Breakdown[2].UsedContentMemorySize, int64(50));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FObjectReferencesUsedContentSplitTest, GetTraceInsightsUnitTestBaseName() + TEXT("ObjectReferencesUsedContentSplit"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FObjectReferencesUsedContentSplitTest::RunTest(const FString& Parameters)
{
	using namespace ObjectGroupingTests;
	using TraceServices::EObjectLiveness;

	const auto MakeNode = [](uint32 ObjectId, const TCHAR* Name, bool bIsOwned, int32 NumReferencingActors, EObjectLiveness Liveness)
	{
		TSharedRef<FObjectNode> Node = MakeObjectNode(ObjectId, Name, bIsOwned, NumReferencingActors);
		Node->SetReferenceData(0, Liveness);
		return Node;
	};
	TArray<FTableTreeNodePtr> Nodes;
	Nodes.Add(MakeNode(1, TEXT("Owned"), true, 0, EObjectLiveness::Content));
	Nodes.Add(MakeNode(2, TEXT("FreedWithContent"), false, 1, EObjectLiveness::HeldOnlyByContent));
	Nodes.Add(MakeNode(3, TEXT("StillLoaded"), false, 2, EObjectLiveness::HeldAnyway));
	Nodes.Add(MakeNode(4, TEXT("FreedNotInEditor"), false, 0, EObjectLiveness::HeldOnlyByContent));
	Nodes.Add(MakeNode(5, TEXT("Unrelated"), false, 0, EObjectLiveness::HeldAnyway));
	Nodes.Add(MakeNode(6, TEXT("PendingGC"), false, 1, EObjectLiveness::PendingGC));

	const FObjectGroupingFlat Grouping([]() { return true; }, []() { return false; }, []()
		{
			FUsedContentGroupText Text = FUsedContentGroupText::Get(nullptr);
			Text.ExpandedSubGroups.Add(Text.SubGroupNames[int32(ObjectOwnership::EUsedContentSubGroup::StillLoaded)].ToString());
			return Text;
		});
	FAsyncOperationProgress Progress;
	const TSharedRef<FCustomTableTreeNode> Root = MakeRoot();
	Grouping.GroupNodes(Nodes, *Root, TWeakPtr<FTable>(), Progress);
	const FBaseTreeNodePtr UsedContentGroup = FObjectGroupingFlat::FindUsedContentGroup(*Root);
	if (!TestTrue(TEXT("The used-content group is built"), UsedContentGroup.IsValid()))
	{
		return false;
	}
	const TArray<FBaseTreeNodePtr>& GroupChildren = UsedContentGroup->GetChildren();
	if (!TestEqual(TEXT("Three sub-groups, then the row the runtime references don't split"), GroupChildren.Num(), 4))
	{
		return false;
	}
	TArray<uint32> SubGroupObjects;
	for (int32 Index = 0; Index < 3; ++Index)
	{
		const FBaseTreeNodePtr& SubGroup = GroupChildren[Index];
		TestTrue(TEXT("Each of the first three children is a sub-group"), SubGroup->Is<FUsedContentSubGroupNode>());
		TestEqual(TEXT("Each sub-group holds one object"), SubGroup->GetChildrenCount(), 1);
		if (SubGroup->GetChildrenCount() == 1 && SubGroup->GetChildren()[0]->Is<FObjectNode>())
		{
			SubGroupObjects.Add(SubGroup->GetChildren()[0]->As<FObjectNode>().GetObjectId());
		}
	}
	TestTrue(TEXT("Sub-groups in order: freed with the content, still loaded, not referenced in the editor"), SubGroupObjects == TArray<uint32>({ 2, 3, 4 }));
	TestTrue(TEXT("A row pending GC stays directly in the group, not in \"still loaded\""), GroupChildren[3]->Is<FObjectNode>() && GroupChildren[3]->As<FObjectNode>().GetObjectId() == 6);
	TestTrue(TEXT("Only the sub-group that was expanded before the regroup is expanded"), !GroupChildren[0]->IsExpanded() && GroupChildren[1]->IsExpanded() && !GroupChildren[2]->IsExpanded());
	TestEqual(TEXT("All holds the owned row, the unrelated row and the group"), Root->GetChildren()[0]->GetChildrenCount(), 3);

	// The bar counts the categories inside the sub-groups as the group's.
	const TSharedRef<FCustomTableTreeNode> All = MakeShared<FCustomTableTreeNode>(TWeakPtr<FTable>(), FText::FromString(TEXT("All")));
	const TSharedRef<FUsedContentGroupNode> Group = MakeShared<FUsedContentGroupNode>(TWeakPtr<FTable>(), FUsedContentGroupText::Get(nullptr));
	const TSharedRef<FUsedContentSubGroupNode> SubGroup = MakeShared<FUsedContentSubGroupNode>(TWeakPtr<FTable>(), FText::FromString(TEXT("Freed")), FText::GetEmpty());
	All->AddChildAndSetParent(MakeCategory(TEXT("Texture"), 10, 100));
	All->AddChildAndSetParent(Group);
	Group->AddChildAndSetParent(SubGroup);
	SubGroup->AddChildAndSetParent(MakeCategory(TEXT("Texture"), 11, 300));
	const TArray<FObjectGroupingByClass::FCategoryBreakdownEntry> Breakdown = FObjectGroupingByClass::GetCategoryBreakdown(*All);
	if (TestEqual(TEXT("One Texture entry"), Breakdown.Num(), 1))
	{
		TestEqual(TEXT("The sub-group's part is in the total"), Breakdown[0].MemorySize, int64(400));
		TestEqual(TEXT("The sub-group's part is the group's"), Breakdown[0].UsedContentMemorySize, int64(300));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FObjectReferencesLivenessFilterTest, GetTraceInsightsUnitTestBaseName() + TEXT("ObjectReferencesLivenessFilter"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FObjectReferencesLivenessFilterTest::RunTest(const FString& Parameters)
{
	using namespace UE::Insights::ObjectProfiler;
	using TraceServices::EObjectLiveness;

	TestTrue(TEXT("No filter shows every row"), ObjectOwnership::IsShownByLivenessFilter(false, EObjectLiveness::None, EObjectLiveness::None));
	TestTrue(TEXT("A row of the bucket shows"), ObjectOwnership::IsShownByLivenessFilter(true, EObjectLiveness::PendingGC, EObjectLiveness::PendingGC));
	TestFalse(TEXT("A row of another bucket doesn't"), ObjectOwnership::IsShownByLivenessFilter(true, EObjectLiveness::HeldAnyway, EObjectLiveness::PendingGC));
	TestFalse(TEXT("A row without reference data doesn't"), ObjectOwnership::IsShownByLivenessFilter(false, EObjectLiveness::PendingGC, EObjectLiveness::PendingGC));

	// The used-content group counts what only the content keeps loaded, also without editor references.
	TArray<ObjectOwnership::FObjectOwnershipInput> Inputs;
	Inputs.SetNum(4);
	const bool IsInOtherPackage[] = { false, true, true, true };
	const uint32 NumReferencingActors[] = { 0, 1, 0, 0 };
	for (int32 Index = 0; Index < Inputs.Num(); ++Index)
	{
		Inputs[Index].bIsValid = true;
		Inputs[Index].SummaryBytes = uint64(10) << Index;
		Inputs[Index].NumReferencingActors = NumReferencingActors[Index];
	}
	const EObjectLiveness Liveness[] = { EObjectLiveness::Content, EObjectLiveness::HeldAnyway, EObjectLiveness::HeldOnlyByContent, EObjectLiveness::PendingGC };
	TestEqual(TEXT("Used bytes: referenced in the editor, or held only by content"), int64(ObjectOwnership::ComputeUsedContentSummary(Inputs, IsInOtherPackage, Liveness).GroupBytes), int64(20 + 40));
	TestTrue(TEXT("The asset manager's streaming keeps a neutral name when masked"), GetMaskedExternalReferencerName(TEXT("/Script/Engine.Default__AssetManager.StreamableManager")).ToString() == TEXT("Asset streaming"));
	TestTrue(TEXT("Other FGCObjects read as an engine system when masked"), GetMaskedExternalReferencerName(TEXT("FSecretThing")).ToString() == TEXT("Engine system"));
	TestEqual(TEXT("Used bytes without runtime references"), int64(ObjectOwnership::ComputeUsedContentSummary(Inputs, IsInOtherPackage, TConstArrayView<EObjectLiveness>()).GroupBytes), int64(20));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FObjectOwnershipUsedContentSummaryTest, GetTraceInsightsUnitTestBaseName() + TEXT("ObjectOwnershipUsedContentSummary"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FObjectOwnershipUsedContentSummaryTest::RunTest(const FString& Parameters)
{
	using namespace ObjectGroupingTests;
	using TraceServices::EObjectLiveness;

	// The same rows as summary inputs and as tree nodes, each sized 10 << ObjectId so every sum is unique.
	struct FFixtureObject
	{
		const TCHAR* Name;
		bool bIsOwned;
		bool bIsInTemporaryPackage;
		int32 NumReferencingActors;
		EObjectLiveness Liveness;
	};
	const FFixtureObject Objects[] =
	{
		// A map's World is not content but holds the placed actors, so its total counts as the project's, not as used content.
		{ TEXT("OwnedWorld"), true, false, 0, EObjectLiveness::HeldAnyway },
		{ TEXT("FreedWithContent"), false, false, 1, EObjectLiveness::HeldOnlyByContent },
		{ TEXT("StillLoaded"), false, false, 2, EObjectLiveness::HeldAnyway },
		{ TEXT("FreedNotInEditor"), false, false, 0, EObjectLiveness::HeldOnlyByContent },
		{ TEXT("Unrelated"), false, false, 0, EObjectLiveness::HeldAnyway },
		{ TEXT("UsedPendingGC"), false, false, 1, EObjectLiveness::PendingGC },
		{ TEXT("UsedPermanent"), false, false, 1, EObjectLiveness::Permanent },
		{ TEXT("UsedContent"), false, false, 1, EObjectLiveness::Content },
		{ TEXT("Temporary"), false, true, 1, EObjectLiveness::HeldAnyway },
	};
	const int32 NumObjects = UE_ARRAY_COUNT(Objects);

	TArray<ObjectOwnership::FObjectOwnershipInput> Inputs;
	Inputs.SetNum(NumObjects);
	TArray<bool> IsInOtherPackage;
	TArray<EObjectLiveness> Liveness;
	TArray<FTableTreeNodePtr> Nodes;
	for (int32 ObjectId = 0; ObjectId < NumObjects; ++ObjectId)
	{
		const FFixtureObject& Object = Objects[ObjectId];
		Inputs[ObjectId].bIsValid = true;
		Inputs[ObjectId].SummaryBytes = uint64(10) << ObjectId;
		Inputs[ObjectId].NumReferencingActors = uint32(Object.NumReferencingActors);
		IsInOtherPackage.Add(!Object.bIsOwned && !Object.bIsInTemporaryPackage);
		Liveness.Add(Object.Liveness);
		TSharedRef<FObjectNode> Node = MakeObjectNode(uint32(ObjectId), Object.Name, Object.bIsOwned, Object.NumReferencingActors, Object.bIsInTemporaryPackage);
		Node->SetReferenceData(0, Object.Liveness);
		Nodes.Add(Node);
	}

	const ObjectOwnership::FUsedContentSummary Summary = ObjectOwnership::ComputeUsedContentSummary(Inputs, IsInOtherPackage, Liveness);

	const FObjectGroupingFlat Grouping([]() { return true; }, []() { return false; }, []() { return FUsedContentGroupText::Get(nullptr); });
	FAsyncOperationProgress Progress;
	const TSharedRef<FCustomTableTreeNode> Root = MakeRoot();
	Grouping.GroupNodes(Nodes, *Root, TWeakPtr<FTable>(), Progress);
	const FBaseTreeNodePtr UsedContentGroup = FObjectGroupingFlat::FindUsedContentGroup(*Root);
	if (!TestTrue(TEXT("The used-content group is built"), UsedContentGroup.IsValid()))
	{
		return false;
	}

	const auto SumChildren = [&Inputs](const FBaseTreeNode& Parent)
	{
		uint64 Bytes = 0;
		for (const FBaseTreeNodePtr& Child : Parent.GetChildren())
		{
			if (Child->Is<FObjectNode>())
			{
				Bytes += Inputs[int32(Child->As<FObjectNode>().GetObjectId())].SummaryBytes;
			}
		}
		return Bytes;
	};
	const FUsedContentGroupText Text = FUsedContentGroupText::Get(nullptr);
	uint64 TreeGroupBytes = SumChildren(*UsedContentGroup);
	const uint64 UngroupedBytes = TreeGroupBytes;
	int32 NumSubGroupsCompared = 0;
	for (const FBaseTreeNodePtr& Child : UsedContentGroup->GetChildren())
	{
		if (!Child->Is<FUsedContentSubGroupNode>())
		{
			continue;
		}
		const uint64 SubGroupBytes = SumChildren(*Child);
		TreeGroupBytes += SubGroupBytes;
		for (int32 Index = 0; Index < ObjectOwnership::NumUsedContentSubGroups; ++Index)
		{
			if (Child->GetDisplayName().ToString() == Text.SubGroupNames[Index].ToString())
			{
				TestEqual(*FString::Printf(TEXT("Sub-group %d equals its tree group"), Index), int64(Summary.SubGroupBytes[Index]), int64(SubGroupBytes));
				++NumSubGroupsCompared;
			}
		}
	}
	TestEqual(TEXT("Every sub-group was compared"), NumSubGroupsCompared, ObjectOwnership::NumUsedContentSubGroups);
	TestEqual(TEXT("The group equals its tree group"), int64(Summary.GroupBytes), int64(TreeGroupBytes));
	TestEqual(TEXT("Freed with the content"), int64(Summary.SubGroupBytes[int32(ObjectOwnership::EUsedContentSubGroup::Freed)]), int64(10 << 1));
	TestEqual(TEXT("Still loaded: held anyway, and loaded at engine startup"), int64(Summary.SubGroupBytes[int32(ObjectOwnership::EUsedContentSubGroup::StillLoaded)]), int64((10 << 2) + (10 << 6)));
	TestEqual(TEXT("Freed, not referenced in the editor"), int64(Summary.SubGroupBytes[int32(ObjectOwnership::EUsedContentSubGroup::FreedNotInEditor)]), int64(10 << 3));
	TestEqual(TEXT("The group is its sub-groups and the rows it doesn't split"), int64(Summary.GroupBytes), int64((10 << 1) + (10 << 2) + (10 << 6) + (10 << 3) + UngroupedBytes));
	TestEqual(TEXT("Rows it doesn't split: pending GC and content"), int64(UngroupedBytes), int64((10 << 5) + (10 << 7)));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FObjectSnapshotMetricsRowsTest, GetTraceInsightsUnitTestBaseName() + TEXT("ObjectSnapshotMetricsRows"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FObjectSnapshotMetricsRowsTest::RunTest(const FString& Parameters)
{
	using namespace UE::Insights::ObjectProfiler;
	using TraceServices::EObjectLiveness;
	namespace Names = SnapshotViewMetricNames;

	FSnapshotViewSummary Summary;
	Summary.bHasPackageOwnership = true;
	Summary.OwnedBytes = 1000;
	Summary.OtherBytes = 5000;
	Summary.RuntimeBytes = 300;
	Summary.UsedContent.GroupBytes = 700;
	Summary.UsedContent.SubGroupBytes[int32(ObjectOwnership::EUsedContentSubGroup::Freed)] = 400;
	Summary.UsedContent.SubGroupBytes[int32(ObjectOwnership::EUsedContentSubGroup::StillLoaded)] = 200;
	Summary.PermanentBytes = 9000;
	Summary.bHasReferences = true;
	Summary.bHasContentRule = true;
	Summary.LivenessBytes[int32(EObjectLiveness::Content)] = 11;
	Summary.LivenessBytes[int32(EObjectLiveness::HeldOnlyByContent)] = 22;
	Summary.LivenessBytes[int32(EObjectLiveness::HeldAnyway)] = 33;
	Summary.LivenessBytes[int32(EObjectLiveness::PendingGC)] = 44;

	const auto Find = [](const TArray<Metrics::FExtraMetric>& Metrics, const TCHAR* Name) -> const Metrics::FExtraMetric*
	{
		return Metrics.FindByPredicate([Name](const Metrics::FExtraMetric& Metric) { return Metric.Name == Name; });
	};
	const auto ValueOf = [&Find](const TArray<Metrics::FExtraMetric>& Metrics, const TCHAR* Name) -> int64
	{
		const Metrics::FExtraMetric* Metric = Find(Metrics, Name);
		return Metric ? int64(Metric->Value) : -1;
	};

	// Hide External on: the table's groups, and only the whole-snapshot rows the table can't show.
	TArray<Metrics::FExtraMetric> HiddenMetrics;
	AddSnapshotViewMetrics(Summary, true, nullptr, FText::FromString(TEXT("How")), HiddenMetrics);
	TestEqual(TEXT("Your project is the owned rows and the used-content group"), ValueOf(HiddenMetrics, Names::ProjectTotal), int64(1000 + 700));
	TestEqual(TEXT("The used-content group"), ValueOf(HiddenMetrics, Names::ProjectUsedContent), int64(700));
	TestEqual(TEXT("A non-empty sub-group"), ValueOf(HiddenMetrics, Names::ProjectUsedFreed), int64(400));
	TestNull(TEXT("An empty sub-group isn't listed, as the table doesn't list it"), Find(HiddenMetrics, Names::ProjectUsedFreedNotInEditor));
	TestEqual(TEXT("Hidden other packages leave out the group"), ValueOf(HiddenMetrics, Names::ProjectOther), int64(5000 - 700));
	TestEqual(TEXT("Engine startup is always listed"), ValueOf(HiddenMetrics, Names::LivenessEngineStartup), int64(9000));
	TestEqual(TEXT("Pending GC is listed with references"), ValueOf(HiddenMetrics, Names::LivenessPendingGC), int64(44));
	TestNull(TEXT("The whole snapshot's content buckets follow Hide External"), Find(HiddenMetrics, Names::LivenessHeldAnyway));

	// Hide External off: the package split, and the whole snapshot by liveness.
	TArray<Metrics::FExtraMetric> ShownMetrics;
	AddSnapshotViewMetrics(Summary, false, nullptr, FText::FromString(TEXT("How")), ShownMetrics);
	TestEqual(TEXT("Your project is the owned rows"), ValueOf(ShownMetrics, Names::ProjectTotal), int64(1000));
	TestEqual(TEXT("Other packages, all of them"), ValueOf(ShownMetrics, Names::ProjectOther), int64(5000));
	TestNull(TEXT("No used-content group"), Find(ShownMetrics, Names::ProjectUsedContent));
	TestEqual(TEXT("The whole snapshot's held-anyway bytes"), ValueOf(ShownMetrics, Names::LivenessHeldAnyway), int64(33));

	TestFalse(TEXT("A liveness filter overrides Hide External"), ObjectOwnership::IsHideExternalApplied(true, EObjectLiveness::HeldAnyway));
	TestTrue(TEXT("Hide External applies without a liveness filter"), ObjectOwnership::IsHideExternalApplied(true, EObjectLiveness::None));
	TestTrue(TEXT("Without the content rule, Show Only offers Pending GC and Engine startup"), ObjectOwnership::GetShowOnlyLivenesses(false) == TArray<EObjectLiveness>({ EObjectLiveness::PendingGC, EObjectLiveness::Permanent }));
	TestEqual(TEXT("With it, also the three content buckets"), ObjectOwnership::GetShowOnlyLivenesses(true).Num(), 5);

	// Without references: the hint, and the permanent pool.
	FSnapshotViewSummary NoReferences = Summary;
	NoReferences.bHasReferences = false;
	TArray<Metrics::FExtraMetric> NoReferencesMetrics;
	AddSnapshotViewMetrics(NoReferences, false, nullptr, FText::FromString(TEXT("How")), NoReferencesMetrics);
	const Metrics::FExtraMetric* Hint = Find(NoReferencesMetrics, Names::LivenessReferences);
	TestTrue(TEXT("The not-traced row says how to get references"), Hint && Hint->Format == Metrics::EMetricFormat::Text && Hint->ToolTip.ToString() == TEXT("How"));
	TestNull(TEXT("No pending GC without references"), Find(NoReferencesMetrics, Names::LivenessPendingGC));
	TestEqual(TEXT("Engine startup needs no references"), ValueOf(NoReferencesMetrics, Names::LivenessEngineStartup), int64(9000));

	// The rows carry the runtime wording, and the group's header comes from its first metric.
	TArray<TSharedPtr<Metrics::FMetricRow>> Rows;
	Metrics::BuildMetricRows(nullptr, HiddenMetrics, /*bSimplifiedMode=*/ false, Rows);
	const TSharedPtr<Metrics::FMetricRow>* FreedRow = Rows.FindByPredicate([](const TSharedPtr<Metrics::FMetricRow>& Row) { return Row->Name == Names::ProjectUsedFreed; });
	TestTrue(TEXT("A sub-group row is labelled with the tree's sub-group name"), FreedRow && (*FreedRow)->Label.ToString() == FUsedContentGroupText::Get(nullptr).SubGroupNames[int32(ObjectOwnership::EUsedContentSubGroup::Freed)].ToString());
	TestTrue(TEXT("The Project group's header states its scope"), Rows.ContainsByPredicate([](const TSharedPtr<Metrics::FMetricRow>& Row) { return Row->bIsGroupHeader && Row->Label.ToString() == TEXT("Shown in the Table"); }));
	TestTrue(TEXT("The Liveness group's header states its scope"), Rows.ContainsByPredicate([](const TSharedPtr<Metrics::FMetricRow>& Row) { return Row->bIsGroupHeader && Row->Label.ToString() == TEXT("Whole Snapshot"); }));
	TArray<TSharedPtr<Metrics::FMetricRow>> TextRows;
	Metrics::BuildMetricRows(nullptr, NoReferencesMetrics, /*bSimplifiedMode=*/ false, TextRows);
	TestTrue(TEXT("A text metric shows its text"), TextRows.ContainsByPredicate([](const TSharedPtr<Metrics::FMetricRow>& Row) { return Row->Name == Names::LivenessReferences && Row->ValueText.ToString() == TEXT("Not traced"); }));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FObjectSnapshotMetricsAllowlistTest, GetTraceInsightsUnitTestBaseName() + TEXT("ObjectSnapshotMetricsAllowlist"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FObjectSnapshotMetricsAllowlistTest::RunTest(const FString& Parameters)
{
	using namespace UE::Insights::ObjectProfiler;

	using TraceServices::EObjectLiveness;

	// Simplified mode drops every metric the allowlist doesn't name, without a warning: check every row the view can add.
	FSnapshotViewSummary Summary;
	Summary.bHasPackageOwnership = true;
	Summary.UsedContent.GroupBytes = 3;
	for (uint64& Bytes : Summary.UsedContent.SubGroupBytes)
	{
		Bytes = 1;
	}
	Summary.bHasReferences = true;
	TArray<Metrics::FExtraMetric> ViewMetrics;
	for (const bool bHasContentRule : { true, false })
	{
		Summary.bHasContentRule = bHasContentRule;
		AddSnapshotViewMetrics(Summary, true, nullptr, FText::GetEmpty(), ViewMetrics);
		AddSnapshotViewMetrics(Summary, false, nullptr, FText::GetEmpty(), ViewMetrics);
	}
	FSnapshotViewSummary NoReferences = Summary;
	NoReferences.bHasReferences = false;
	AddSnapshotViewMetrics(NoReferences, false, nullptr, FText::GetEmpty(), ViewMetrics);

	TSet<FString> Names;
	for (const Metrics::FExtraMetric& Metric : ViewMetrics)
	{
		Names.Add(Metric.Name);
	}
	TestEqual(TEXT("Every view metric was produced"), Names.Num(), 14);
	for (const FString& Name : Names)
	{
		TestNotNull(*FString::Printf(TEXT("%s is in [Insights.Metrics.Simplified]"), *Name), Metrics::FMetricsDisplayConfig::Get().FindSimplifiedModeOrder(Name));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FObjectReferencesWhatIfRunnerTest, GetTraceInsightsUnitTestBaseName() + TEXT("ObjectReferencesWhatIfRunner"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FObjectReferencesWhatIfRunnerTest::RunTest(const FString& Parameters)
{
	using namespace UE::Insights::ObjectProfiler;

	struct FLaunched
	{
		TArray<uint32> ObjectIds;
		TFunction<void(TSharedRef<const FObjectWhatIf>)> OnComplete;
	};
	TArray<FLaunched> Launched;
	int32 NumResultChanges = 0;
	const auto MakeRunner = [&Launched, &NumResultChanges]()
	{
		Launched.Reset();
		NumResultChanges = 0;
		return MakeShared<FObjectWhatIfRunner>([&NumResultChanges]() { ++NumResultChanges; },
			[&Launched](TSharedRef<const FObjectReferencesModel> Model, TArray<uint32> ObjectIds, TFunction<void(TSharedRef<const FObjectWhatIf>)> OnComplete)
			{
				Launched.Add({ MoveTemp(ObjectIds), MoveTemp(OnComplete) });
			});
	};
	const auto Complete = [&Launched](int32 Index)
	{
		TSharedRef<FObjectWhatIf> WhatIf = MakeShared<FObjectWhatIf>();
		WhatIf->SelectedObjectIds = Launched[Index].ObjectIds;
		Launched[Index].OnComplete(WhatIf);
	};
	const TSharedPtr<const FObjectReferencesModel> Model = MakeShared<FObjectReferencesModel>();
	const TArray<uint32> X = { 1 };
	const TArray<uint32> Y = { 2 };

	{
		// X runs, Y waits, X again: X is the latest again and lands; Y never runs.
		const TSharedRef<FObjectWhatIfRunner> Runner = MakeRunner();
		Runner->Request(Model, X);
		Runner->Request(Model, Y);
		Runner->Request(Model, X);
		TestTrue(TEXT("Only X was launched"), Launched.Num() == 1 && Launched[0].ObjectIds == X);
		Complete(0);
		TestTrue(TEXT("X's result lands"), Runner->GetResult() && Runner->GetResult()->SelectedObjectIds == X);
		TestEqual(TEXT("Y was dropped"), Launched.Num(), 1);
		TestFalse(TEXT("Nothing is computing"), Runner->IsComputing());

		Runner->Request(Model, X);
		TestEqual(TEXT("A request equal to the result is skipped"), Launched.Num(), 1);
	}
	{
		// X runs, then Y: X's result is dropped and Y runs next.
		const TSharedRef<FObjectWhatIfRunner> Runner = MakeRunner();
		Runner->Request(Model, X);
		Runner->Request(Model, Y);
		Complete(0);
		TestNull(TEXT("X's result doesn't land"), Runner->GetResult());
		TestTrue(TEXT("Y runs after X"), Launched.Num() == 2 && Launched[1].ObjectIds == Y && Runner->IsComputing());
		Complete(1);
		TestTrue(TEXT("Y's result lands"), Runner->GetResult() && Runner->GetResult()->SelectedObjectIds == Y);
		TestEqual(TEXT("One result change"), NumResultChanges, 1);
	}
	{
		// A reset while X runs, as when the selection is emptied and X picked again, with the same model: the running X serves it.
		const TSharedRef<FObjectWhatIfRunner> Runner = MakeRunner();
		Runner->Request(Model, X);
		Runner->Reset();
		TestFalse(TEXT("Nothing is wanted after a reset"), Runner->IsComputing());
		Runner->Request(Model, X);
		TestTrue(TEXT("X waits for the running X"), Runner->IsComputing() && Launched.Num() == 1);
		Complete(0);
		TestTrue(TEXT("The running X's result lands"), Runner->GetResult() && Runner->GetResult()->SelectedObjectIds == X);
		TestEqual(TEXT("X isn't computed twice"), Launched.Num(), 1);
	}
	{
		// Back to the result shown while another request runs: nothing is computing for it, and the other result is dropped.
		const TSharedRef<FObjectWhatIfRunner> Runner = MakeRunner();
		Runner->Request(Model, X);
		Complete(0);
		Runner->Request(Model, Y);
		Runner->Request(Model, X);
		TestFalse(TEXT("X is shown and wanted"), Runner->IsComputing());
		Complete(1);
		TestTrue(TEXT("X stays"), Runner->GetResult() && Runner->GetResult()->SelectedObjectIds == X);
		TestEqual(TEXT("Nothing more runs"), Launched.Num(), 2);
		TestEqual(TEXT("Only X's result changed the view"), NumResultChanges, 1);
	}
	{
		// A new model while X runs: the old model's result is dropped and X runs on the new one.
		const TSharedRef<FObjectWhatIfRunner> Runner = MakeRunner();
		const TSharedPtr<const FObjectReferencesModel> NewModel = MakeShared<FObjectReferencesModel>();
		Runner->Request(Model, X);
		Runner->Reset();
		Runner->Request(NewModel, X);
		Complete(0);
		TestNull(TEXT("The old model's result doesn't land"), Runner->GetResult());
		TestEqual(TEXT("X runs on the new model"), Launched.Num(), 2);
		Complete(1);
		TestTrue(TEXT("The new model's result lands"), Runner->GetResult() && Runner->GetResult()->SelectedObjectIds == X);
	}
	{
		// An empty selection while X runs: nothing lands.
		const TSharedRef<FObjectWhatIfRunner> Runner = MakeRunner();
		Runner->Request(Model, X);
		Runner->Request(Model, TArray<uint32>());
		Complete(0);
		TestNull(TEXT("No result after an empty selection"), Runner->GetResult());
		TestEqual(TEXT("No result change"), NumResultChanges, 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FObjectReferencesWhatIfAggregationTest, GetTraceInsightsUnitTestBaseName() + TEXT("ObjectReferencesWhatIfAggregation"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FObjectReferencesWhatIfAggregationTest::RunTest(const FString& Parameters)
{
	using namespace UE::Insights::ObjectProfiler;
	constexpr uint32 Invalid = TraceServices::FObjectReferenceGraph::InvalidNode;

	TBitArray<> Freed(false, 7);
	for (const int32 ObjectId : { 0, 1, 2, 3, 4, 5 })
	{
		Freed[ObjectId] = true;
	}
	const uint32 ClassIds[] = { 100, 100, 101, 101, 102, Invalid, 100 };
	const uint32 PackageIds[] = { 200, 201, 201, 201, Invalid, 200, 200 };
	const uint64 Bytes[] = { 10, 20, 30, 40, 50, 60, 1000 };
	const FObjectWhatIfAggregation Aggregation = AggregateWhatIf(Freed, ClassIds, PackageIds, [&Bytes](uint32 ObjectId) { return Bytes[ObjectId]; }, 2);

	if (TestEqual(TEXT("The two largest classes"), Aggregation.TopClasses.Num(), 2))
	{
		TestTrue(TEXT("Class 101 first: 70 bytes in 2 objects"), Aggregation.TopClasses[0].ObjectId == 101 && Aggregation.TopClasses[0].Bytes == 70 && Aggregation.TopClasses[0].NumObjects == 2);
		TestTrue(TEXT("Then class 102: 50 bytes"), Aggregation.TopClasses[1].ObjectId == 102 && Aggregation.TopClasses[1].Bytes == 50);
	}
	TestEqual(TEXT("Class 100 is left out of the top rows, and the object with no class isn't counted"), Aggregation.NumOtherClasses, 1);
	if (TestEqual(TEXT("Both packages"), Aggregation.TopPackages.Num(), 2))
	{
		TestTrue(TEXT("Package 201 first: 90 bytes in 3 objects"), Aggregation.TopPackages[0].ObjectId == 201 && Aggregation.TopPackages[0].Bytes == 90 && Aggregation.TopPackages[0].NumObjects == 3);
		TestTrue(TEXT("Package 200 counts only freed objects"), Aggregation.TopPackages[1].ObjectId == 200 && Aggregation.TopPackages[1].Bytes == 70);
	}
	TestEqual(TEXT("No package left out"), Aggregation.NumOtherPackages, 0);
	return true;
}

namespace ObjectGroupingTests
{

// The object table links a node to its class; the masking test links them itself.
struct FTestObjectNode : public FObjectNode
{
	using FObjectNode::FObjectNode;
	using FObjectNode::SetClass;
};

} // namespace ObjectGroupingTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FObjectReferencesMaskingTest, GetTraceInsightsUnitTestBaseName() + TEXT("ObjectReferencesMasking"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FObjectReferencesMaskingTest::RunTest(const FString& Parameters)
{
	using namespace ObjectGroupingTests;
	using TraceServices::FObjectReferenceGraph;

	const auto MakeNode = [](uint32 ObjectId, const TCHAR* Name, bool bIsOwned, bool bIsMasked, const TSharedPtr<FTestObjectNode>& Class = nullptr)
	{
		TraceServices::FObjectInfo ObjectInfo;
		ObjectInfo.Id = ObjectId;
		ObjectInfo.Name = Name;
		TSharedRef<FTestObjectNode> Node = MakeShared<FTestObjectNode>(TWeakPtr<FObjectTable>(), ObjectInfo);
		Node->SetOwnedByCurrentProject(bIsOwned);
		Node->SetIdentityMasked(bIsMasked);
		if (Class.IsValid())
		{
			Node->SetClass(Class);
		}
		return Node;
	};

	const TSharedRef<FTestObjectNode> ProjectClass = MakeNode(1, TEXT("MyDevice_C"), true, false);
	const TSharedRef<FTestObjectNode> InternalClass = MakeNode(2, TEXT("SecretThing_C"), false, true);
	const TSharedRef<FTestObjectNode> ProjectObject = MakeNode(10, TEXT("MyDevice"), true, false, ProjectClass);
	const TSharedRef<FTestObjectNode> MaskedObject = MakeNode(11, TEXT("Secret"), false, true, ProjectClass);
	const TSharedRef<FTestObjectNode> ObjectOfMaskedClass = MakeNode(12, TEXT("Thing"), false, false, InternalClass);

	TestFalse(TEXT("An unmasked object of an unmasked class shows its class"), GetUnmaskedClassName(*ProjectObject).IsEmpty());
	TestTrue(TEXT("A masked object shows no class"), GetUnmaskedClassName(*MaskedObject).IsEmpty());
	TestTrue(TEXT("An object of a masked class shows no class"), GetUnmaskedClassName(*ObjectOfMaskedClass).IsEmpty());
	TestTrue(TEXT("An unmasked object's path can be copied"), CanCopyObjectPath(*ProjectObject));
	TestFalse(TEXT("A masked object's path can't be copied"), CanCopyObjectPath(*MaskedObject));

	TestTrue(TEXT("A member of a project-class referencer is named"), ShouldShowReferenceLabel(1, TEXT("MyMesh"), &*ProjectObject));
	TestFalse(TEXT("A member of a masked referencer isn't, whatever it references"), ShouldShowReferenceLabel(1, TEXT("SecretMember"), &*MaskedObject));
	TestFalse(TEXT("A member of a referencer of another project's class isn't"), ShouldShowReferenceLabel(1, TEXT("InternalMember"), &*ObjectOfMaskedClass));
	TestFalse(TEXT("An FGCObject's member isn't"), ShouldShowReferenceLabel(1, TEXT("InternalMember"), nullptr));
	TestTrue(TEXT("Owner is always named"), ShouldShowReferenceLabel(1, TEXT("Owner"), &*MaskedObject));
	TestTrue(TEXT("The graph's own edges are always named"), ShouldShowReferenceLabel(FObjectReferenceGraph::ClusterLabel, TEXT("Cluster"), nullptr));
	return true;
}

class FCriticalPathTestTasksProvider : public TraceServices::ITasksProvider
{
public:
	TaskTrace::FId AddTask(double StartedTimestamp, double FinishedTimestamp)
	{
		TraceServices::FTaskInfo& Task = Tasks.AddDefaulted_GetRef();
		Task.Id = TaskTrace::FId(Tasks.Num() - 1);
		Task.CreatedTimestamp = StartedTimestamp;
		Task.StartedTimestamp = StartedTimestamp;
		Task.FinishedTimestamp = FinishedTimestamp;
		return Task.Id;
	}

	void AddDependency(TaskTrace::FId PrerequisiteId, TaskTrace::FId SubsequentId)
	{
		Tasks[int32(SubsequentId)].Prerequisites.Emplace(PrerequisiteId, 0.0, 0);
		Tasks[int32(PrerequisiteId)].Subsequents.Emplace(SubsequentId, 0.0, 0);
	}

	const TraceServices::FTaskInfo& GetTask(TaskTrace::FId TaskId) const
	{
		return Tasks[int32(TaskId)];
	}

	int64 GetNumLookups() const
	{
		return NumLookups;
	}

	void ResetNumLookups()
	{
		NumLookups = 0;
	}

	virtual const TraceServices::FTaskInfo* TryGetTask(uint32 ThreadId, double Timestamp) const override
	{
		return nullptr;
	}

	virtual const TraceServices::FTaskInfo* TryGetTask(TaskTrace::FId TaskId) const override
	{
		++NumLookups;
		if (NumLookups > MaxNumLookups || TaskId >= TaskTrace::FId(Tasks.Num()))
		{
			return nullptr;
		}
		return &Tasks[int32(TaskId)];
	}

	virtual const TraceServices::FWaitingForTasks* TryGetWaiting(const TCHAR* TimerName, uint32 ThreadId, double Timestamp) const override
	{
		return nullptr;
	}

	virtual TArray<TaskTrace::FId> TryGetParallelForTasks(const TCHAR* TimerName, uint32 ThreadId, double StartTime, double EndTime) const override
	{
		return TArray<TaskTrace::FId>();
	}

	virtual int64 GetNumTasks() const override
	{
		return Tasks.Num();
	}

	virtual void EnumerateTasks(double StartTime, double EndTime, TraceServices::ETaskEnumerationOption EnumerationOption, TaskCallback Callback) const override
	{
	}

private:
	static constexpr int64 MaxNumLookups = 1000000;

	TArray<TraceServices::FTaskInfo> Tasks;
	mutable int64 NumLookups = 0;
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTaskGraphCriticalPathTest, GetTraceInsightsUnitTestBaseName() + TEXT("TaskGraphCriticalPath"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FTaskGraphCriticalPathTest::RunTest(const FString& Parameters)
{
	using namespace UE::Insights::TaskGraphProfiler;

	auto ChainToString = [](TConstArrayView<const TraceServices::FTaskInfo*> Chain)
	{
		TStringBuilder<256> Result;
		for (const TraceServices::FTaskInfo* Task : Chain)
		{
			if (Result.Len() > 0)
			{
				Result << TEXT(',');
			}
			Result << Task->Id;
		}
		return FString(Result.ToView());
	};

	{
		FCriticalPathTestTasksProvider Provider;
		const TaskTrace::FId A = Provider.AddTask(0.0, 1.0);
		const TaskTrace::FId B = Provider.AddTask(1.0, 6.0);
		const TaskTrace::FId C = Provider.AddTask(1.0, 3.0);
		const TaskTrace::FId D = Provider.AddTask(6.0, 7.0);
		Provider.AddDependency(A, C);
		Provider.AddDependency(A, B);
		Provider.AddDependency(C, D);
		Provider.AddDependency(B, D);

		const TaskTrace::FId TiedFirst = Provider.AddTask(0.0, 1.0);
		const TaskTrace::FId TiedSecond = Provider.AddTask(0.0, 1.0);
		const TaskTrace::FId TiedJoin = Provider.AddTask(1.0, 2.0);
		Provider.AddDependency(TiedFirst, TiedJoin);
		Provider.AddDependency(TiedSecond, TiedJoin);

		const TaskTrace::FId TiedFork = Provider.AddTask(0.0, 1.0);
		const TaskTrace::FId TiedForkFirst = Provider.AddTask(1.0, 2.0);
		const TaskTrace::FId TiedForkSecond = Provider.AddTask(1.0, 2.0);
		Provider.AddDependency(TiedFork, TiedForkFirst);
		Provider.AddDependency(TiedFork, TiedForkSecond);

		TArray<const TraceServices::FTaskInfo*> Chain;
		FTaskGraphProfilerManager::GetCriticalPathPrerequisiteChain(Provider.GetTask(D), Provider, Chain);
		TestEqual(TEXT("The longer prerequisite wins even when listed second"), ChainToString(Chain), FString::Printf(TEXT("%llu,%llu,%llu"), D, B, A));

		Chain.Reset();
		FTaskGraphProfilerManager::GetCriticalPathSubsequentChain(Provider.GetTask(A), Provider, Chain);
		TestEqual(TEXT("The longer subsequent wins even when listed second"), ChainToString(Chain), FString::Printf(TEXT("%llu,%llu,%llu"), A, B, D));

		Chain.Reset();
		FTaskGraphProfilerManager::GetCriticalPathPrerequisiteChain(Provider.GetTask(TiedJoin), Provider, Chain);
		TestEqual(TEXT("The first prerequisite wins a tie"), ChainToString(Chain), FString::Printf(TEXT("%llu,%llu"), TiedJoin, TiedFirst));

		Chain.Reset();
		FTaskGraphProfilerManager::GetCriticalPathSubsequentChain(Provider.GetTask(TiedFork), Provider, Chain);
		TestEqual(TEXT("The first subsequent wins a tie"), ChainToString(Chain), FString::Printf(TEXT("%llu,%llu"), TiedFork, TiedForkFirst));

		Chain.Reset();
		FTaskGraphProfilerManager::GetCriticalPathPrerequisiteChain(Provider.GetTask(A), Provider, Chain);
		TestEqual(TEXT("A task with no prerequisites is its own chain"), ChainToString(Chain), FString::Printf(TEXT("%llu"), A));
	}

	{
		constexpr int32 NumLayers = 40;
		constexpr int32 LayerWidth = 2;

		FCriticalPathTestTasksProvider Provider;
		int32 NumDependencies = 0;
		for (int32 Layer = 0; Layer < NumLayers; ++Layer)
		{
			for (int32 Column = 0; Column < LayerWidth; ++Column)
			{
				const TaskTrace::FId TaskId = Provider.AddTask(double(Layer), double(Layer + 1));
				if (Layer > 0)
				{
					for (int32 PrerequisiteColumn = 0; PrerequisiteColumn < LayerWidth; ++PrerequisiteColumn)
					{
						Provider.AddDependency(TaskTrace::FId((Layer - 1) * LayerWidth + PrerequisiteColumn), TaskId);
						++NumDependencies;
					}
				}
			}
		}

		const int64 MaxExpectedLookups = 4 * (Provider.GetNumTasks() + NumDependencies);

		TArray<const TraceServices::FTaskInfo*> Chain;
		FTaskGraphProfilerManager::GetCriticalPathPrerequisiteChain(Provider.GetTask(TaskTrace::FId((NumLayers - 1) * LayerWidth)), Provider, Chain);
		TestTrue(FString::Printf(TEXT("Prerequisite search on a %d-layer lattice looks up each task a bounded number of times (%lld lookups, at most %lld expected)"), NumLayers, Provider.GetNumLookups(), MaxExpectedLookups), Provider.GetNumLookups() <= MaxExpectedLookups);
		TestEqual(TEXT("Prerequisite chain spans every layer"), Chain.Num(), NumLayers);

		Provider.ResetNumLookups();
		Chain.Reset();
		FTaskGraphProfilerManager::GetCriticalPathSubsequentChain(Provider.GetTask(0), Provider, Chain);
		TestTrue(FString::Printf(TEXT("Subsequent search on a %d-layer lattice looks up each task a bounded number of times (%lld lookups, at most %lld expected)"), NumLayers, Provider.GetNumLookups(), MaxExpectedLookups), Provider.GetNumLookups() <= MaxExpectedLookups);
		TestEqual(TEXT("Subsequent chain spans every layer"), Chain.Num(), NumLayers);
	}

	return true;
}

namespace VerseCallSitesTests
{
	using FNativeCallSite = TraceServices::FVerseNativeCallSite;
	using FSamplePoint = TraceServices::FVerseSamplePoint;

	class FStubProvider : public TraceServices::ITimingProfilerProvider
	{
	public:
		TArray<FNativeCallSite> CallSites;
		TArray<FSamplePoint> SamplePoints; // sorted by time

		void AddNativeSample(double Time, uint32 CallSiteId, uint16 NativeDepth = 1)
		{
			SamplePoints.Add(FSamplePoint{ .Time = Time, .Type = TraceServices::EVerseSampleType::Native, .NativeDepth = NativeDepth, .NativeCallSiteId = CallSiteId });
		}

		void AddBytecodeSample(double Time)
		{
			SamplePoints.Add(FSamplePoint{ .Time = Time, .Type = TraceServices::EVerseSampleType::Bytecode });
		}

		virtual bool ReadTimeline(uint32 Index, TFunctionRef<void(const Timeline&)> Callback) const override { return false; }
		virtual uint32 GetTimelineCount() const override { return 0; }
		virtual void EnumerateTimelines(TFunctionRef<void(const Timeline&)> Callback) const override {}
		virtual bool GetCpuThreadTimelineIndex(uint32 ThreadId, uint32& OutTimelineIndex) const override { return false; }

		virtual void EnumerateVerseSamplePoints(double StartTime, double EndTime, EnumerateVerseSamplePointsCallback Callback) const override
		{
			for (const FSamplePoint& SamplePoint : SamplePoints)
			{
				if (SamplePoint.Time < StartTime)
				{
					continue;
				}
				if (SamplePoint.Time > EndTime || Callback(SamplePoint) == TraceServices::EEnumerateResult::Stop)
				{
					break;
				}
			}
		}

		virtual uint32 GetVerseNativeCallSiteCount() const override { return static_cast<uint32>(CallSites.Num()); }

		virtual const FNativeCallSite* GetVerseNativeCallSite(uint32 CallSiteId) const override
		{
			return CallSiteId < GetVerseNativeCallSiteCount() ? &CallSites[CallSiteId] : nullptr;
		}

		virtual void CountVerseNativeCallSamples(double StartTime, double EndTime, TArray<uint32>& OutCounts) const override
		{
			OutCounts.Init(0, CallSites.Num());
			for (const FSamplePoint& SamplePoint : SamplePoints)
			{
				if (SamplePoint.Time > StartTime && SamplePoint.Time <= EndTime && SamplePoint.NativeCallSiteId < GetVerseNativeCallSiteCount())
				{
					++OutCounts[SamplePoint.NativeCallSiteId];
				}
			}
		}
	};

	constexpr uint32 Native = 10;
	constexpr uint32 OtherNative = 20;
	constexpr uint32 Caller = 1;
	constexpr uint32 OtherCaller = 2;

	TraceServices::FTimingProfilerTimer MakeVerseTimer(const TCHAR* Name)
	{
		TraceServices::FTimingProfilerTimer Timer;
		Timer.Name = Name;
		Timer.Type = TraceServices::ETimingProfilerTimerType::VerseSampling;
		return Timer;
	}

	// Call sites 0 to 4: Native from Caller at 5 and 9 and from OtherCaller at 7, Native alone, OtherNative from Caller at 5.
	void AddCallSites(FStubProvider& Provider)
	{
		Provider.CallSites.Add(FNativeCallSite{ .NativeTimerId = Native, .CallerTimerId = Caller, .Line = 5 });
		Provider.CallSites.Add(FNativeCallSite{ .NativeTimerId = Native, .CallerTimerId = OtherCaller, .Line = 7 });
		Provider.CallSites.Add(FNativeCallSite{ .NativeTimerId = Native, .CallerTimerId = Caller, .Line = 9 });
		Provider.CallSites.Add(FNativeCallSite{ .NativeTimerId = OtherNative, .CallerTimerId = Caller, .Line = 5 });
		Provider.CallSites.Add(FNativeCallSite{ .NativeTimerId = Native });
	}

	class FScopedEnglishCulture
	{
	public:
		FScopedEnglishCulture()
		{
			FInternationalization::Get().BackupCultureState(CultureState);
			FInternationalization::Get().SetCurrentCulture(TEXT("en"));
		}

		~FScopedEnglishCulture()
		{
			FInternationalization::Get().RestoreCultureState(CultureState);
		}

	private:
		FInternationalization::FCultureStateSnapshot CultureState;
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCallSiteTableTest, GetTraceInsightsUnitTestBaseName() + TEXT("VerseCallSiteTable"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FVerseCallSiteTableTest::RunTest(const FString& Parameters)
{
	using namespace VerseCallSitesTests;
	using namespace UE::Insights::TimingProfiler;

	FStubProvider Provider;
	AddCallSites(Provider);
	Provider.AddNativeSample(1.0, 0);
	Provider.AddBytecodeSample(1.5);
	Provider.AddNativeSample(2.0, 0);
	Provider.AddNativeSample(3.0, 2);
	Provider.AddNativeSample(4.0, 0);
	Provider.AddNativeSample(5.0, 1);
	Provider.AddNativeSample(6.0, 2);
	Provider.AddNativeSample(7.0, 3);
	Provider.AddNativeSample(8.0, 4);

	const FVerseCallSiteTable Table = FVerseCallSiteTable::Build(Provider, 0.0, 10.0);
	TArray<uint32> NativeTimerIds = Table.GetNativeTimerIds();
	NativeTimerIds.Sort();
	TestTrue(TEXT("Native timer ids"), NativeTimerIds.Num() == 2 && NativeTimerIds[0] == Native && NativeTimerIds[1] == OtherNative);

	const TConstArrayView<FVerseCallSite> NativeCallSites = Table.GetCallSites(Native);
	if (TestEqual(TEXT("A native's call sites"), NativeCallSites.Num(), 4))
	{
		TestTrue(TEXT("Most samples first"), NativeCallSites[0].Line == 5 && NativeCallSites[0].SampleCount == 3);
		TestTrue(TEXT("Then fewer"), NativeCallSites[1].Line == 9 && NativeCallSites[1].SampleCount == 2);
		TestTrue(TEXT("A tie goes to the lower caller id"), NativeCallSites[2].CallerTimerId == OtherCaller && NativeCallSites[3].CallerTimerId == FNativeCallSite::NoCaller);
	}
	TestEqual(TEXT("Another native's call sites"), Table.GetCallSites(OtherNative).Num(), 1);
	TestEqual(TEXT("A caller has no call sites"), Table.GetCallSites(Caller).Num(), 0);

	const FVerseCallSiteTable Range = FVerseCallSiteTable::Build(Provider, 2.0, 5.0);
	const TConstArrayView<FVerseCallSite> RangeCallSites = Range.GetCallSites(Native);
	if (TestEqual(TEXT("Range: call sites with samples in (2, 5]"), RangeCallSites.Num(), 3))
	{
		TestEqual(TEXT("Range: the sample at the start belongs to the span before"), RangeCallSites[0].SampleCount + RangeCallSites[1].SampleCount + RangeCallSites[2].SampleCount, 3u);
	}
	TestTrue(TEXT("Range: a native without samples in it has no call sites"), Range.GetCallSites(OtherNative).IsEmpty());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCallSitesFromCountsTest, GetTraceInsightsUnitTestBaseName() + TEXT("VerseCallSitesFromCounts"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FVerseCallSitesFromCountsTest::RunTest(const FString& Parameters)
{
	using namespace VerseCallSitesTests;
	using namespace UE::Insights::TimingProfiler;
	using FSampleCount = TraceServices::FVerseNativeCallSiteSampleCount;

	FStubProvider Provider;
	AddCallSites(Provider);

	const FSampleCount Counts[] =
	{
		{ .CallSiteId = 2, .SampleCount = 1 },
		{ .CallSiteId = 4, .SampleCount = 3 },
		{ .CallSiteId = 0, .SampleCount = 3 },
		{ .CallSiteId = 99, .SampleCount = 5 },
	};
	const TArray<FVerseCallSite> CallSites = MakeVerseCallSites(Provider, Counts);
	if (TestEqual(TEXT("Known call sites only"), CallSites.Num(), 3))
	{
		TestTrue(TEXT("Most samples first, a tie to the lower caller id"), CallSites[0].CallerTimerId == Caller && CallSites[0].Line == 5 && CallSites[0].SampleCount == 3);
		TestTrue(TEXT("A native alone on its stack keeps no caller"), CallSites[1].CallerTimerId == FNativeCallSite::NoCaller && CallSites[1].SampleCount == 3);
		TestTrue(TEXT("Then fewer samples"), CallSites[2].CallerTimerId == Caller && CallSites[2].Line == 9 && CallSites[2].SampleCount == 1);
	}
	TestTrue(TEXT("No counts, no call sites"), MakeVerseCallSites(Provider, {}).IsEmpty());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSpanCallSiteTest, GetTraceInsightsUnitTestBaseName() + TEXT("VerseSpanCallSite"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FVerseSpanCallSiteTest::RunTest(const FString& Parameters)
{
	using namespace VerseCallSitesTests;
	using namespace UE::Insights::TimingProfiler;

	{
		FStubProvider Provider;
		AddCallSites(Provider);
		Provider.AddNativeSample(1.0, 0);
		Provider.AddBytecodeSample(2.0);
		Provider.AddNativeSample(3.0, 3);
		Provider.AddNativeSample(4.0, 2);

		TestTrue(TEXT("A native is known"), IsVerseNativeTimer(Provider, Native));
		TestFalse(TEXT("A caller isn't a native"), IsVerseNativeTimer(Provider, Caller));

		const FVerseSpanCallSite First = FindVerseCallSiteInSpan(Provider, 1.0, 4.0, 1);
		TestTrue(TEXT("The first native sample after the start"), First.CallSite.IsSet() && First.CallSite->NativeTimerId == OtherNative);
		const FVerseSpanCallSite AtEnd = FindVerseCallSiteInSpan(Provider, 3.0, 4.0, 1);
		TestTrue(TEXT("The sample at the end is in"), AtEnd.CallSite.IsSet() && AtEnd.CallSite->Line == 9);
		TestFalse(TEXT("No sample limit"), AtEnd.bSampleLimitReached);
	}
	{
		// Caller calls Native at line 5 (call site 0), Native runs Caller as a callback, and that calls Native at line 9 (call site 2):
		// the same native and caller, the outer Native at depth 1 and the inner one at depth 3.
		FStubProvider Provider;
		AddCallSites(Provider);
		Provider.AddNativeSample(1.0, 2, 3);
		Provider.AddNativeSample(2.0, 0, 1);

		const FVerseSpanCallSite Outer = FindVerseCallSiteInSpan(Provider, 0.0, 10.0, 1);
		TestTrue(TEXT("Recursion: the outer call's own sample, not the inner call before it"), Outer.CallSite.IsSet() && Outer.CallSite->Line == 5);
		const FVerseSpanCallSite Inner = FindVerseCallSiteInSpan(Provider, 0.0, 10.0, 3);
		TestTrue(TEXT("Recursion: the inner call at its depth"), Inner.CallSite.IsSet() && Inner.CallSite->Line == 9);
		TestFalse(TEXT("No native at another depth"), FindVerseCallSiteInSpan(Provider, 0.0, 10.0, 2).CallSite.IsSet());
	}
	{
		FStubProvider Provider;
		AddCallSites(Provider);
		for (int32 Index = 0; Index < FVerseSpanCallSite::MaxSamplePoints; ++Index)
		{
			Provider.AddBytecodeSample(1.0 + Index * 0.001);
		}
		Provider.AddNativeSample(10.0, 0);
		const FVerseSpanCallSite Found = FindVerseCallSiteInSpan(Provider, 0.0, 10.0, 1);
		TestFalse(TEXT("At most MaxSamplePoints visited"), Found.CallSite.IsSet());
		TestTrue(TEXT("None in them: the sample limit"), Found.bSampleLimitReached);
	}
	{
		FStubProvider Provider;
		AddCallSites(Provider);
		Provider.AddNativeSample(1.0, 0);
		for (int32 Index = 0; Index < FVerseSpanCallSite::MaxSamplePoints; ++Index)
		{
			Provider.AddBytecodeSample(2.0 + Index * 0.001);
		}
		const FVerseSpanCallSite Found = FindVerseCallSiteInSpan(Provider, 0.0, 10.0, 1);
		TestTrue(TEXT("A long span with an early match: no sample limit"), Found.CallSite.IsSet() && !Found.bSampleLimitReached);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSampleLineTest, GetTraceInsightsUnitTestBaseName() + TEXT("VerseSampleLine"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FVerseSampleLineTest::RunTest(const FString& Parameters)
{
	using namespace VerseCallSitesTests;
	using namespace UE::Insights::TimingProfiler;

	// The metadata FVerseAnalyzer gives a sample leaf.
	TArray<uint8> Metadata;
	{
		FMemoryWriter MemoryWriter(Metadata, false, true);
		FCborWriter CborWriter(&MemoryWriter, ECborEndianness::StandardCompliant);
		CborWriter.WriteContainerStart(ECborCode::Map, 2);
		CborWriter.WriteValue("Offset", 6);
		CborWriter.WriteValue(int64(12));
		CborWriter.WriteValue("Line", 4);
		CborWriter.WriteValue(int64(57));
	}
	TestEqual(TEXT("The sampled line"), ReadVerseSampleLine(Metadata), 57u);
	TestEqual(TEXT("No metadata"), ReadVerseSampleLine(TArrayView<const uint8>()), 0u);
	TestTrue(TEXT("The bytecode leaf"), IsVerseBytecodeLeaf(MakeVerseTimer(TEXT(">bytecode"))));
	TestFalse(TEXT("Not the native leaf"), IsVerseBytecodeLeaf(MakeVerseTimer(TEXT(">native"))));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCallSiteTextTest, GetTraceInsightsUnitTestBaseName() + TEXT("VerseCallSiteText"), EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FVerseCallSiteTextTest::RunTest(const FString& Parameters)
{
	using namespace VerseCallSitesTests;
	using namespace UE::Insights::TimingProfiler;

	const FScopedEnglishCulture EnglishCulture;
	TestEqual(TEXT("Name, file name and line"), MakeVerseSourceName(TEXTVIEW("OnBegin"), TEXTVIEW("Devices/my_device.verse"), 81).ToString(), FString(TEXT("OnBegin - my_device.verse (81)")));
	TestEqual(TEXT("No line"), MakeVerseSourceName(TEXTVIEW("OnBegin"), TEXTVIEW("my_device.verse"), 0).ToString(), FString(TEXT("OnBegin - my_device.verse")));
	TestEqual(TEXT("No file"), MakeVerseSourceName(TEXTVIEW("OnBegin"), FStringView(), 0).ToString(), FString(TEXT("OnBegin")));
	TestEqual(TEXT("One sample"), MakeVerseCallSiteSamplesText(1, 1).ToString(), FString(TEXT("1 sample (100%)")));
	TestEqual(TEXT("A third"), MakeVerseCallSiteSamplesText(1, 3).ToString(), FString(TEXT("1 sample (33.3%)")));

	return true;
}

} //namespace UE::Insights::Automation
