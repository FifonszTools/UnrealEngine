// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelEvent.h"
#include "Api/VerseCodeModelListing.h"
#include "Api/VerseCodeModelQuery.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Templates/UniquePtr.h"
#include "Types/VerseCodeModelClassHeader.h"
#include "Types/VerseCodeModelListingRequest.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelListingTestsPrivate
{

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

/**
 * One of each kind a listing shows, two depths of inheritance, and a class under a module whose name sorts last
 * while its path does not, so that the two sort orders differ.
 */
const TCHAR* ListingSnippet = TEXT(R"(
	lst_contract<public> := interface:
	    Label<public>:string = "unnamed"

	lst_beta<public> := class<concrete>(lst_contract):
	    Own<public>:int = 1

	lst_alpha<public> := class<concrete>(lst_beta) {}

	lst_plain<public> := class<concrete>:
	    Value<public>:int = 0

	lst_record<public> := struct:
	    Count:int = 2

	lst_inner<public> := module:
	    lst_zeta<public> := class<concrete>:
	        Value<public>:int = 3
)");

/** The snippet's own module: the scope's program may declare more than the snippet. */
UE::Core::FVersePath GetSnippetRoot()
{
	return GetVersePathParent(FTestScope::MakeTestVersePath(TEXT("lst_plain")));
}

FVerseCodeModelListingRequest MakeRequest(EVerseCodeModelListingKinds Kinds)
{
	FVerseCodeModelListingRequest Request;
	Request.Kinds = Kinds;
	Request.RootVersePaths.Add(GetSnippetRoot());
	return Request;
}

/** Choice: how long a test advances the listings for one read. By the clock and not by a count of advances: a worker walks the index. */
static constexpr double ReadTimeoutSeconds = 30.0;

/** Advances the model's listings until Listing is Ready. Bounded, so that a listing that never ends fails the test. */
bool ReadToEnd(FAutomationTestBase& Test, const FVerseCodeModel& CodeModel, const FVerseCodeModelListing& Listing)
{
	for (const double DeadlineSeconds = FPlatformTime::Seconds() + ReadTimeoutSeconds; Listing.GetState() != EVerseCodeModelListingState::Ready && FPlatformTime::Seconds() < DeadlineSeconds; FPlatformProcess::YieldThread())
	{
		CodeModel.Listings().Advance(0.0);
	}

	return Test.TestTrue(TEXT("The listing ends its read"), Listing.GetState() == EVerseCodeModelListingState::Ready);
}

/** The rows' last path steps, in row order. */
FString JoinRowNames(const FVerseCodeModelListing& Listing)
{
	TArray<FString> Names;
	Names.Reserve(Listing.Num());
	for (int32 RowIndex = 0; RowIndex < Listing.Num(); ++RowIndex)
	{
		Names.Add(GetVersePathLeaf(Listing.GetVersePath(RowIndex)));
	}

	return FString::Join(Names, TEXT(", "));
}

/** Sets vce.CodeModel.EnableListingCache for the life of the scope. */
class FListingCacheScope
{
public:
	explicit FListingCacheScope(bool bEnabled)
		: Variable(IConsoleManager::Get().FindConsoleVariable(TEXT("vce.CodeModel.EnableListingCache")))
	{
		if (Variable != nullptr)
		{
			bWasEnabled = Variable->GetBool();
			Set(bEnabled);
		}
	}

	~FListingCacheScope()
	{
		if (Variable != nullptr)
		{
			Variable->Set(bWasEnabled, GetPriority());
		}
	}

	bool IsFound() const
	{
		return Variable != nullptr;
	}

	void Set(bool bEnabled)
	{
		Variable->Set(bEnabled, GetPriority());
	}

private:
	/** The priority the variable was last set with: a set at it is always taken, and leaves it as it was. */
	EConsoleVariableFlags GetPriority() const
	{
		return static_cast<EConsoleVariableFlags>(Variable->GetFlags() & ECVF_SetByMask);
	}

	IConsoleVariable* Variable = nullptr;

	bool bWasEnabled = false;
};

/** The rows of a new listing for Request, read to the end: each row's path and kind, in row order. */
FString ReadRowsText(FAutomationTestBase& Test, const FVerseCodeModel& CodeModel, const FVerseCodeModelListingRequest& Request)
{
	const TUniquePtr<FVerseCodeModelListing> Listing = CodeModel.Listings().Open(Request);
	if (!ReadToEnd(Test, CodeModel, *Listing))
	{
		return FString();
	}

	TArray<FString> Rows;
	Rows.Reserve(Listing->Num());
	for (int32 RowIndex = 0; RowIndex < Listing->Num(); ++RowIndex)
	{
		Rows.Add(FString::Printf(TEXT("%s:%d"), *Listing->GetVersePath(RowIndex).ToString(), static_cast<int32>(Listing->GetVersePathKind(RowIndex))));
	}

	return FString::Join(Rows, TEXT(", "));
}

} // namespace VerseCodeModelListingTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelListingRowsTest, "System.VerseCodeModel.Listing.Rows", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelListingRowsTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelListingTestsPrivate;

	const FTestScope Scope(ListingSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	const TUniquePtr<FVerseCodeModelListing> Listing = CodeModel.Listings().Open(MakeRequest(EVerseCodeModelListingKinds::Class));
	TestTrue(TEXT("A new listing is Reading"), Listing->GetState() == EVerseCodeModelListingState::Reading);
	TestEqual(TEXT("A new listing has no row"), Listing->Num(), 0);
	TestEqual(TEXT("A new listing is at generation zero"), Listing->GetGeneration(), 0);

	if (!ReadToEnd(*this, CodeModel, *Listing))
	{
		return false;
	}

	TestEqual(TEXT("The classes, by name"), JoinRowNames(*Listing), FString(TEXT("lst_alpha, lst_beta, lst_plain, lst_zeta")));
	TestEqual(TEXT("The first read is generation one"), Listing->GetGeneration(), 1);

	const UE::Core::FVersePath AlphaPath = FTestScope::MakeTestVersePath(TEXT("lst_alpha"));
	const int32 AlphaRow = Listing->FindRow(AlphaPath);
	if (!TestEqual(TEXT("lst_alpha is the first row"), AlphaRow, 0))
	{
		return false;
	}

	TestTrue(TEXT("lst_alpha's row is a class"), Listing->GetVersePathKind(AlphaRow) == EVersePathKind::Class);
	TestEqual(TEXT("lst_zeta is found under its module"), Listing->FindRow(FTestScope::MakeTestVersePath(TEXT("lst_inner/lst_zeta"))), 3);
	TestEqual(TEXT("An interface is no row of a class listing"), Listing->FindRow(FTestScope::MakeTestVersePath(TEXT("lst_contract"))), static_cast<int32>(INDEX_NONE));

	const FVerseCodeModelClassHeader AlphaHeader = Listing->GetClassHeader(AlphaRow);
	TestTrue(TEXT("A row's header is its class's"), AlphaHeader.VersePath == AlphaPath);
	TestTrue(TEXT("A row's header names the supertype"), AlphaHeader.Supertypes.Contains(FTestScope::MakeTestVersePath(TEXT("lst_beta"))));

	FVerseCodeModelListingRequest ByPath = MakeRequest(EVerseCodeModelListingKinds::Class);
	ByPath.Sort = EVerseCodeModelListingSort::VersePath;
	Listing->SetRequest(ByPath);
	TestTrue(TEXT("A changed request is Reading at once"), Listing->GetState() == EVerseCodeModelListingState::Reading);
	TestEqual(TEXT("The rows stay until the new ones are read"), Listing->Num(), 4);
	if (!ReadToEnd(*this, CodeModel, *Listing))
	{
		return false;
	}

	TestEqual(TEXT("The classes, by path"), JoinRowNames(*Listing), FString(TEXT("lst_alpha, lst_beta, lst_zeta, lst_plain")));
	TestEqual(TEXT("The second read is generation two"), Listing->GetGeneration(), 2);
	TestEqual(TEXT("FindRow follows the order the rows are in"), Listing->FindRow(FTestScope::MakeTestVersePath(TEXT("lst_plain"))), 3);

	Listing->SetRequest(MakeRequest(EVerseCodeModelListingKinds::Interface | EVerseCodeModelListingKinds::Struct));
	if (!ReadToEnd(*this, CodeModel, *Listing))
	{
		return false;
	}

	TestEqual(TEXT("The interface and the struct"), JoinRowNames(*Listing), FString(TEXT("lst_contract, lst_record")));
	if (Listing->Num() == 2)
	{
		TestTrue(TEXT("lst_contract's row is an interface"), Listing->GetVersePathKind(0) == EVersePathKind::Interface);
		TestTrue(TEXT("lst_record's row is a struct"), Listing->GetVersePathKind(1) == EVersePathKind::Struct);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelListingFiltersTest, "System.VerseCodeModel.Listing.Filters", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelListingFiltersTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelListingTestsPrivate;

	const FTestScope Scope(ListingSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();

	FVerseCodeModelListingRequest TextRequest = MakeRequest(EVerseCodeModelListingKinds::Class);
	TextRequest.TextFilter = TEXT("PLAIN");
	const TUniquePtr<FVerseCodeModelListing> Listing = CodeModel.Listings().Open(TextRequest);

	int32 ChangedNum = 0;
	Listing->OnChanged().AddLambda([&ChangedNum]()
		{
			++ChangedNum;
		});

	if (!ReadToEnd(*this, CodeModel, *Listing))
	{
		return false;
	}

	TestEqual(TEXT("The text filter ignores case"), JoinRowNames(*Listing), FString(TEXT("lst_plain")));
	TestTrue(TEXT("OnChanged is raised when the rows are read"), ChangedNum > 0);

	const int32 GenerationBefore = Listing->GetGeneration();
	Listing->SetRequest(TextRequest);
	TestTrue(TEXT("An equal request reads nothing"), Listing->GetState() == EVerseCodeModelListingState::Ready);
	TestEqual(TEXT("An equal request keeps the generation"), Listing->GetGeneration(), GenerationBefore);

	FVerseCodeModelListingRequest InnerRequest = MakeRequest(EVerseCodeModelListingKinds::Class | EVerseCodeModelListingKinds::Module);
	InnerRequest.TextFilter = TEXT("INNER");
	Listing->SetRequest(InnerRequest);
	if (!ReadToEnd(*this, CodeModel, *Listing))
	{
		return false;
	}

	TestEqual(TEXT("A text matched in the path finds what is under a module of that name"), JoinRowNames(*Listing), FString(TEXT("lst_inner, lst_zeta")));

	InnerRequest.TextMatch = EVerseCodeModelListingTextMatch::Name;
	Listing->SetRequest(InnerRequest);
	TestTrue(TEXT("A request that differs by its text match reads again"), Listing->GetState() == EVerseCodeModelListingState::Reading);
	if (!ReadToEnd(*this, CodeModel, *Listing))
	{
		return false;
	}

	TestEqual(TEXT("A text matched in the name finds the module alone"), JoinRowNames(*Listing), FString(TEXT("lst_inner")));

	FVerseCodeModelListingRequest BoundRequest = MakeRequest(EVerseCodeModelListingKinds::Class | EVerseCodeModelListingKinds::Module);
	BoundRequest.SubtypeOfVersePath = FTestScope::MakeTestVersePath(TEXT("lst_contract"));
	Listing->SetRequest(BoundRequest);
	if (!ReadToEnd(*this, CodeModel, *Listing))
	{
		return false;
	}

	TestEqual(TEXT("The classes under the bound, however far down, and no module"), JoinRowNames(*Listing), FString(TEXT("lst_alpha, lst_beta")));

	const UE::Core::FVersePath BetaPath = FTestScope::MakeTestVersePath(TEXT("lst_beta"));
	Listing->SetRowFilter([BetaPath](const UE::Core::FVersePath& VersePath)
		{
			return VersePath != BetaPath;
		});
	TestTrue(TEXT("A row filter reads the rows again"), Listing->GetState() == EVerseCodeModelListingState::Reading);
	if (!ReadToEnd(*this, CodeModel, *Listing))
	{
		return false;
	}

	TestEqual(TEXT("The row filter drops what it refuses"), JoinRowNames(*Listing), FString(TEXT("lst_alpha")));

	Listing->SetRowFilter(nullptr);
	if (!ReadToEnd(*this, CodeModel, *Listing))
	{
		return false;
	}

	TestEqual(TEXT("With no row filter the rows are back"), JoinRowNames(*Listing), FString(TEXT("lst_alpha, lst_beta")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelListingModulesTest, "System.VerseCodeModel.Listing.Modules", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelListingModulesTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelListingTestsPrivate;

	const FTestScope Scope(ListingSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	const TUniquePtr<FVerseCodeModelListing> Listing =
		CodeModel.Listings().Open(MakeRequest(EVerseCodeModelListingKinds::Class | EVerseCodeModelListingKinds::Module));
	if (!ReadToEnd(*this, CodeModel, *Listing))
	{
		return false;
	}

	const int32 InnerRow = Listing->FindRow(FTestScope::MakeTestVersePath(TEXT("lst_inner")));
	if (!TestTrue(TEXT("The module is a row"), InnerRow != INDEX_NONE))
	{
		return false;
	}

	TestTrue(TEXT("The module's row is a module"), Listing->GetVersePathKind(InnerRow) == EVersePathKind::Module);
	TestFalse(TEXT("A module's row has no class header"), Listing->GetClassHeader(InnerRow).VersePath.IsValid());
	TestTrue(TEXT("The class under the module is a row too"), Listing->FindRow(FTestScope::MakeTestVersePath(TEXT("lst_inner/lst_zeta"))) != INDEX_NONE);

	// The modules a page at a time are the modules of one call, for a caller that reads them over several frames.
	TArray<UE::Core::FVersePath> AllModulePaths;
	CodeModel.Query().GatherAllModuleVersePaths(AllModulePaths);
	TArray<UE::Core::FVersePath> PagedModulePaths;
	int32 PageNum = 0;
	for (int32 Cursor = 0; Cursor != INDEX_NONE && PageNum < 100000; ++PageNum)
	{
		Cursor = CodeModel.Query().GatherModuleVersePathsPage(Cursor, 1, PagedModulePaths);
	}
	AllModulePaths.Sort(FVersePathLess());
	PagedModulePaths.Sort(FVersePathLess());
	TestTrue(TEXT("The module pages end, and there are several"), PageNum > 1 && PageNum < 100000);
	TestEqual(TEXT("The pages give every module once"), PagedModulePaths, AllModulePaths);
	TestTrue(TEXT("The snippet's module is among them"), PagedModulePaths.Contains(FTestScope::MakeTestVersePath(TEXT("lst_inner"))));

	Listing->SetRequest(MakeRequest(EVerseCodeModelListingKinds::Module));
	if (!ReadToEnd(*this, CodeModel, *Listing))
	{
		return false;
	}

	TestTrue(TEXT("The module is a row of a module listing"), Listing->FindRow(FTestScope::MakeTestVersePath(TEXT("lst_inner"))) != INDEX_NONE);
	for (int32 RowIndex = 0; RowIndex < Listing->Num(); ++RowIndex)
	{
		TestTrue(TEXT("Every row of a module listing is a module"), Listing->GetVersePathKind(RowIndex) == EVersePathKind::Module);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelListingFollowsModelTest, "System.VerseCodeModel.Listing.FollowsModel", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelListingFollowsModelTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelListingTestsPrivate;

	const FTestScope Scope(ListingSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TUniquePtr<FVerseCodeModelListing> Listing = CodeModel.Listings().Open(MakeRequest(EVerseCodeModelListingKinds::Class));
	if (!ReadToEnd(*this, CodeModel, *Listing))
	{
		return false;
	}

	const UE::Core::FVersePath AddedPath = FTestScope::MakeTestVersePath(TEXT("lst_added"));
	if (!TestTrue(TEXT("Adds lst_added"), CodeModel.AddClass(AddedPath).IsValid()))
	{
		return false;
	}

	TestTrue(TEXT("An edit of the model reads the rows again"), Listing->GetState() == EVerseCodeModelListingState::Reading);
	TestEqual(TEXT("The rows stay until the new ones are read"), Listing->Num(), 4);
	if (!ReadToEnd(*this, CodeModel, *Listing))
	{
		return false;
	}

	TestEqual(TEXT("The added class is a row before any build"), JoinRowNames(*Listing), FString(TEXT("lst_added, lst_alpha, lst_beta, lst_plain, lst_zeta")));

	if (!TestTrue(TEXT("Removes lst_plain"), CodeModel.RemoveClass(FTestScope::MakeTestVersePath(TEXT("lst_plain"))).bOk))
	{
		return false;
	}

	if (!ReadToEnd(*this, CodeModel, *Listing))
	{
		return false;
	}

	TestEqual(TEXT("The removed class is no row before any build"), JoinRowNames(*Listing), FString(TEXT("lst_added, lst_alpha, lst_beta, lst_zeta")));

	if (!TestTrue(TEXT("The snippet compiles again"), Scope.Recompile()))
	{
		return false;
	}

	TestTrue(TEXT("A build reads the rows again"), Listing->GetState() == EVerseCodeModelListingState::Reading);
	if (!ReadToEnd(*this, CodeModel, *Listing))
	{
		return false;
	}

	TestTrue(TEXT("The built classes are rows after the build"), Listing->FindRow(FTestScope::MakeTestVersePath(TEXT("lst_alpha"))) != INDEX_NONE);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelListingLifetimeTest, "System.VerseCodeModel.Listing.Lifetime", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelListingLifetimeTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelListingTestsPrivate;

	TUniquePtr<FVerseCodeModelListing> Outliving;
	int32 ChangedNum = 0;
	{
		const FTestScope Scope(ListingSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const FVerseCodeModel& CodeModel = Scope.GetCodeModel();

		// A listener that destroys its listing as the rows arrive.
		TUniquePtr<FVerseCodeModelListing> Doomed = CodeModel.Listings().Open(MakeRequest(EVerseCodeModelListingKinds::Class));
		Doomed->OnChanged().AddLambda([&Doomed]()
			{
				Doomed.Reset();
			});

		Outliving = CodeModel.Listings().Open(MakeRequest(EVerseCodeModelListingKinds::Class));
		if (!ReadToEnd(*this, CodeModel, *Outliving))
		{
			return false;
		}

		TestFalse(TEXT("A listing may be destroyed from its own OnChanged"), Doomed.IsValid());
		TestEqual(TEXT("The other listing has its rows all the same"), Outliving->Num(), 4);

		Outliving->OnChanged().AddLambda([&ChangedNum]()
			{
				++ChangedNum;
			});
	}

	TestEqual(TEXT("A listing that outlives its model has no row"), Outliving->Num(), 0);
	TestTrue(TEXT("A listing that outlives its model is Ready"), Outliving->GetState() == EVerseCodeModelListingState::Ready);
	TestEqual(TEXT("OnChanged is raised as the model goes"), ChangedNum, 1);

	Outliving->SetRequest(MakeRequest(EVerseCodeModelListingKinds::Module));
	TestTrue(TEXT("With no model a new request reads nothing"), Outliving->GetState() == EVerseCodeModelListingState::Ready);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelListingCacheTest, "System.VerseCodeModel.Listing.Cache", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelListingCacheTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelListingTestsPrivate;

	const FTestScope Scope(ListingSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();

	const EVerseCodeModelListingKinds AllKinds = EVerseCodeModelListingKinds::Module | EVerseCodeModelListingKinds::Class
		| EVerseCodeModelListingKinds::Interface | EVerseCodeModelListingKinds::Struct;

	TArray<FVerseCodeModelListingRequest> Requests;
	Requests.Add(MakeRequest(EVerseCodeModelListingKinds::Class));
	Requests.Add(MakeRequest(AllKinds));
	Requests.Add_GetRef(MakeRequest(AllKinds)).Sort = EVerseCodeModelListingSort::VersePath;
	Requests.Add_GetRef(MakeRequest(AllKinds)).TextFilter = TEXT("LST_INNER");
	FVerseCodeModelListingRequest& NameTextRequest = Requests.Add_GetRef(MakeRequest(AllKinds));
	NameTextRequest.TextFilter = TEXT("LST_INNER");
	NameTextRequest.TextMatch = EVerseCodeModelListingTextMatch::Name;
	Requests.Add(MakeRequest(EVerseCodeModelListingKinds::Module));
	Requests.Add(MakeRequest(EVerseCodeModelListingKinds::Interface | EVerseCodeModelListingKinds::Struct));
	Requests.Add_GetRef(MakeRequest(EVerseCodeModelListingKinds::Class)).SubtypeOfVersePath = FTestScope::MakeTestVersePath(TEXT("lst_contract"));

	// The whole program, the engine's Verse API included: more rows than one step reads.
	FVerseCodeModelListingRequest WholeProgram;
	WholeProgram.Kinds = AllKinds;
	Requests.Add(WholeProgram);

	FListingCacheScope CacheScope(false);
	if (!TestTrue(TEXT("vce.CodeModel.EnableListingCache is registered"), CacheScope.IsFound()))
	{
		return false;
	}

	TArray<FString> RowsRead;
	for (const FVerseCodeModelListingRequest& Request : Requests)
	{
		RowsRead.Add(ReadRowsText(*this, CodeModel, Request));
	}

	CacheScope.Set(true);

	for (int32 RequestIndex = 0; RequestIndex < Requests.Num(); ++RequestIndex)
	{
		TestEqual(*FString::Printf(TEXT("Request %d has the same rows from the index as read"), RequestIndex),
			ReadRowsText(*this, CodeModel, Requests[RequestIndex]), RowsRead[RequestIndex]);
	}

	const TUniquePtr<FVerseCodeModelListing> ByName = CodeModel.Listings().Open(MakeRequest(EVerseCodeModelListingKinds::Class));
	FVerseCodeModelListingRequest ByPathRequest = MakeRequest(EVerseCodeModelListingKinds::Class);
	ByPathRequest.Sort = EVerseCodeModelListingSort::VersePath;
	const TUniquePtr<FVerseCodeModelListing> ByPath = CodeModel.Listings().Open(ByPathRequest);
	if (!ReadToEnd(*this, CodeModel, *ByName) || !ReadToEnd(*this, CodeModel, *ByPath))
	{
		return false;
	}

	TestEqual(TEXT("Two listings of one index, by name"), JoinRowNames(*ByName), FString(TEXT("lst_alpha, lst_beta, lst_plain, lst_zeta")));
	TestEqual(TEXT("Two listings of one index, by path"), JoinRowNames(*ByPath), FString(TEXT("lst_alpha, lst_beta, lst_zeta, lst_plain")));
	TestEqual(TEXT("FindRow by name"), ByName->FindRow(FTestScope::MakeTestVersePath(TEXT("lst_inner/lst_zeta"))), 3);
	TestEqual(TEXT("FindRow by path"), ByPath->FindRow(FTestScope::MakeTestVersePath(TEXT("lst_inner/lst_zeta"))), 2);
	TestEqual(TEXT("FindRow of what the request leaves out"), ByName->FindRow(FTestScope::MakeTestVersePath(TEXT("lst_contract"))), static_cast<int32>(INDEX_NONE));
	TestTrue(TEXT("A row's header is its class's"), ByName->GetClassHeader(0).VersePath == FTestScope::MakeTestVersePath(TEXT("lst_alpha")));

	const UE::Core::FVersePath BetaPath = FTestScope::MakeTestVersePath(TEXT("lst_beta"));
	ByName->SetRowFilter([BetaPath](const UE::Core::FVersePath& VersePath)
		{
			return VersePath != BetaPath;
		});
	if (!ReadToEnd(*this, CodeModel, *ByName))
	{
		return false;
	}

	TestEqual(TEXT("The row filter drops what it refuses"), JoinRowNames(*ByName), FString(TEXT("lst_alpha, lst_plain, lst_zeta")));
	TestEqual(TEXT("The other listing keeps its rows"), ByPath->Num(), 4);

	if (!TestTrue(TEXT("Adds lst_added"), CodeModel.AddClass(FTestScope::MakeTestVersePath(TEXT("lst_added"))).IsValid()))
	{
		return false;
	}

	TestTrue(TEXT("An edit of the model reads the rows again"), ByPath->GetState() == EVerseCodeModelListingState::Reading);
	if (!ReadToEnd(*this, CodeModel, *ByName) || !ReadToEnd(*this, CodeModel, *ByPath))
	{
		return false;
	}

	TestEqual(TEXT("The added class is a row of the new index, by name"), JoinRowNames(*ByName), FString(TEXT("lst_added, lst_alpha, lst_plain, lst_zeta")));
	TestEqual(TEXT("The added class is a row of the new index, by path"), JoinRowNames(*ByPath), FString(TEXT("lst_added, lst_alpha, lst_beta, lst_zeta, lst_plain")));

	if (!TestTrue(TEXT("The snippet compiles again"), Scope.Recompile()))
	{
		return false;
	}

	if (!ReadToEnd(*this, CodeModel, *ByPath))
	{
		return false;
	}

	TestTrue(TEXT("The built classes are rows after the build"), ByPath->FindRow(FTestScope::MakeTestVersePath(TEXT("lst_alpha"))) != INDEX_NONE);

	// Turned off while a listing waits for the index: it reads by itself.
	ByPath->SetRequest(MakeRequest(AllKinds));
	CodeModel.Listings().Advance(0.0);
	TestTrue(TEXT("One step does not end the index's read"), ByPath->GetState() == EVerseCodeModelListingState::Reading);
	CacheScope.Set(false);
	if (!ReadToEnd(*this, CodeModel, *ByPath))
	{
		return false;
	}

	TestTrue(TEXT("With the index turned off the listing still has its rows"), ByPath->FindRow(FTestScope::MakeTestVersePath(TEXT("lst_inner"))) != INDEX_NONE);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelListingFirstRowsTest, "System.VerseCodeModel.Listing.FirstRows", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelListingFirstRowsTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelListingTestsPrivate;

	const FTestScope Scope(ListingSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();

	FListingCacheScope CacheScope(false);
	if (!TestTrue(TEXT("vce.CodeModel.EnableListingCache is registered"), CacheScope.IsFound()))
	{
		return false;
	}

	const UE::Core::FVersePath AlphaPath = FTestScope::MakeTestVersePath(TEXT("lst_alpha"));

	// A listing that reads by itself has every row at once; one that filters the index may have its first rows early.
	for (const bool bCacheEnabled : { false, true })
	{
		CacheScope.Set(bCacheEnabled);
		const TCHAR* const ModeText = bCacheEnabled ? TEXT("from the index") : TEXT("read");

		for (const bool bWithRowFilter : { false, true })
		{
			FVerseCodeModelListingRequest Request = MakeRequest(EVerseCodeModelListingKinds::Class);
			Request.FirstRowNum = 2;
			const TUniquePtr<FVerseCodeModelListing> Listing = CodeModel.Listings().Open(Request);
			if (bWithRowFilter)
			{
				Listing->SetRowFilter([AlphaPath](const UE::Core::FVersePath& VersePath)
					{
						return VersePath != AlphaPath;
					});
			}

			const int32 GenerationBefore = Listing->GetGeneration();
			for (const double DeadlineSeconds = FPlatformTime::Seconds() + ReadTimeoutSeconds; Listing->GetState() == EVerseCodeModelListingState::Reading && FPlatformTime::Seconds() < DeadlineSeconds; FPlatformProcess::YieldThread())
			{
				CodeModel.Listings().Advance(0.0);
			}

			const bool bSawReadingMore = Listing->GetState() == EVerseCodeModelListingState::ReadingMore;
			AddInfo(FString::Printf(TEXT("First rows (%s%s): %d row(s), %s."), ModeText, bWithRowFilter ? TEXT(", row filter") : TEXT(""),
				Listing->Num(), bSawReadingMore ? TEXT("ReadingMore") : TEXT("Ready at once")));

			const TCHAR* const FirstNames = bWithRowFilter ? TEXT("lst_beta, lst_plain") : TEXT("lst_alpha, lst_beta");
			TestTrue(*FString::Printf(TEXT("The first rows are the first by name (%s)"), ModeText), JoinRowNames(*Listing).StartsWith(FirstNames));
			TestEqual(*FString::Printf(TEXT("The first rows replace the rows once (%s)"), ModeText), Listing->GetGeneration(), GenerationBefore + 1);
			TestFalse(*FString::Printf(TEXT("A listing that reads by itself is never ReadingMore (%s)"), ModeText), !bCacheEnabled && bSawReadingMore);

			if (!ReadToEnd(*this, CodeModel, *Listing))
			{
				return false;
			}

			TestEqual(*FString::Printf(TEXT("Every row is there at the end (%s)"), ModeText),
				JoinRowNames(*Listing), FString(bWithRowFilter ? TEXT("lst_beta, lst_plain, lst_zeta") : TEXT("lst_alpha, lst_beta, lst_plain, lst_zeta")));
			TestEqual(*FString::Printf(TEXT("Rows added behind the first leave the generation alone (%s)"), ModeText), Listing->GetGeneration(), GenerationBefore + 1);
			TestTrue(*FString::Printf(TEXT("A row added behind the first is found (%s)"), ModeText),
				Listing->FindRow(Listing->GetVersePath(Listing->Num() - 1)) == Listing->Num() - 1);
		}
	}

	// The whole program by path, in steps of a few paths: the rows grow while ReadingMore.
	CacheScope.Set(true);
	IConsoleVariable* const StepVariable = IConsoleManager::Get().FindConsoleVariable(TEXT("vce.CodeModel.ListingStepNum"));
	if (!TestNotNull(TEXT("vce.CodeModel.ListingStepNum is registered"), StepVariable))
	{
		return false;
	}

	const int32 StepNumBefore = StepVariable->GetInt();
	StepVariable->Set(8);
	ON_SCOPE_EXIT
	{
		StepVariable->Set(StepNumBefore);
	};

	FVerseCodeModelListingRequest WholeProgram;
	WholeProgram.Kinds = EVerseCodeModelListingKinds::Module | EVerseCodeModelListingKinds::Class
		| EVerseCodeModelListingKinds::Interface | EVerseCodeModelListingKinds::Struct;
	WholeProgram.Sort = EVerseCodeModelListingSort::VersePath;
	WholeProgram.FirstRowNum = 1;
	const TUniquePtr<FVerseCodeModelListing> Whole = CodeModel.Listings().Open(WholeProgram);
	for (const double DeadlineSeconds = FPlatformTime::Seconds() + ReadTimeoutSeconds; Whole->GetState() == EVerseCodeModelListingState::Reading && FPlatformTime::Seconds() < DeadlineSeconds; FPlatformProcess::YieldThread())
	{
		CodeModel.Listings().Advance(0.0);
	}

	const int32 FirstNum = Whole->Num();
	const bool bWholeSawReadingMore = Whole->GetState() == EVerseCodeModelListingState::ReadingMore;
	const UE::Core::FVersePath FirstPath = FirstNum > 0 ? Whole->GetVersePath(0) : UE::Core::FVersePath();
	if (!ReadToEnd(*this, CodeModel, *Whole))
	{
		return false;
	}

	AddInfo(FString::Printf(TEXT("Whole program: %d row(s) first, %d at the end, %s."), FirstNum, Whole->Num(),
		bWholeSawReadingMore ? TEXT("ReadingMore") : TEXT("Ready at once")));
	TestTrue(TEXT("The whole program has first rows"), FirstNum > 0);
	TestTrue(TEXT("The first row stays the first"), Whole->Num() > 0 && Whole->GetVersePath(0) == FirstPath);
	TestTrue(TEXT("A listing with more paths than a step is ReadingMore after its first rows"), bWholeSawReadingMore);
	TestTrue(TEXT("Rows are added while ReadingMore"), Whole->Num() > FirstNum);

	// The same request with every row at once has the same rows.
	WholeProgram.FirstRowNum = 0;
	const TUniquePtr<FVerseCodeModelListing> AtOnce = CodeModel.Listings().Open(WholeProgram);
	if (!ReadToEnd(*this, CodeModel, *AtOnce))
	{
		return false;
	}

	bool bSameRows = AtOnce->Num() == Whole->Num();
	for (int32 RowIndex = 0; bSameRows && RowIndex < AtOnce->Num(); ++RowIndex)
	{
		bSameRows = AtOnce->GetVersePath(RowIndex) == Whole->GetVersePath(RowIndex);
	}
	TestTrue(TEXT("Rows handed over in steps are those handed over at once"), bSameRows);

	// And as a listing that reads by itself has them: the steps are small enough for the index to be walked in stretches.
	CacheScope.Set(false);
	const TUniquePtr<FVerseCodeModelListing> ByItself = CodeModel.Listings().Open(WholeProgram);
	if (!ReadToEnd(*this, CodeModel, *ByItself))
	{
		return false;
	}

	bool bSameRowsAsRead = ByItself->Num() == Whole->Num();
	for (int32 RowIndex = 0; bSameRowsAsRead && RowIndex < ByItself->Num(); ++RowIndex)
	{
		bSameRowsAsRead = ByItself->GetVersePath(RowIndex) == Whole->GetVersePath(RowIndex);
	}
	TestTrue(TEXT("Rows walked in stretches are in the order of a listing that reads by itself"), bSameRowsAsRead);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelListingKeepsIndexTest, "System.VerseCodeModel.Listing.KeepsIndex", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelListingKeepsIndexTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelListingTestsPrivate;

	const FTestScope Scope(ListingSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();

	FListingCacheScope CacheScope(true);
	if (!TestTrue(TEXT("vce.CodeModel.EnableListingCache is registered"), CacheScope.IsFound()))
	{
		return false;
	}

	const UE::Core::FVersePath AlphaPath = FTestScope::MakeTestVersePath(TEXT("lst_alpha"));

	const TUniquePtr<FVerseCodeModelListing> Plain = CodeModel.Listings().Open(MakeRequest(EVerseCodeModelListingKinds::Class));

	const TUniquePtr<FVerseCodeModelListing> Filtered = CodeModel.Listings().Open(MakeRequest(EVerseCodeModelListingKinds::Class));
	Filtered->SetRowFilter([AlphaPath](const UE::Core::FVersePath& VersePath)
		{
			return VersePath != AlphaPath;
		});

	FVerseCodeModelListingRequest BoundRequest = MakeRequest(EVerseCodeModelListingKinds::Class);
	BoundRequest.SubtypeOfVersePath = FTestScope::MakeTestVersePath(TEXT("lst_contract"));
	const TUniquePtr<FVerseCodeModelListing> Bound = CodeModel.Listings().Open(BoundRequest);

	if (!ReadToEnd(*this, CodeModel, *Plain) || !ReadToEnd(*this, CodeModel, *Filtered) || !ReadToEnd(*this, CodeModel, *Bound))
	{
		return false;
	}

	// An edit inside a class: the class is where the index has it, with the kind the index has.
	const int32 PlainGeneration = Plain->GetGeneration();
	CodeModel.Event().NotifyModelEdited(AlphaPath);
	TestTrue(TEXT("An edit inside a class leaves a listing of the index's rows Ready"), Plain->GetState() == EVerseCodeModelListingState::Ready);
	TestTrue(TEXT("An edit inside a class reads a row filter's rows again"), Filtered->GetState() == EVerseCodeModelListingState::Reading);
	TestTrue(TEXT("An edit inside a class reads a bound's rows again"), Bound->GetState() == EVerseCodeModelListingState::Reading);

	if (!ReadToEnd(*this, CodeModel, *Filtered) || !ReadToEnd(*this, CodeModel, *Bound))
	{
		return false;
	}

	TestEqual(TEXT("The listing left Ready has the rows it had"), Plain->GetGeneration(), PlainGeneration);
	TestEqual(TEXT("The row filter's rows are read from the index that was kept"), JoinRowNames(*Filtered), FString(TEXT("lst_beta, lst_plain, lst_zeta")));

	// A class that comes makes the index again.
	if (!TestTrue(TEXT("Adds lst_added"), CodeModel.AddClass(FTestScope::MakeTestVersePath(TEXT("lst_added"))).IsValid()))
	{
		return false;
	}

	TestTrue(TEXT("A class added reads every listing again"), Plain->GetState() == EVerseCodeModelListingState::Reading);
	if (!ReadToEnd(*this, CodeModel, *Plain))
	{
		return false;
	}

	TestEqual(TEXT("The class added is listed"), JoinRowNames(*Plain), FString(TEXT("lst_added, lst_alpha, lst_beta, lst_plain, lst_zeta")));

	// With no index every listing reads again, whatever the edit.
	CacheScope.Set(false);
	Plain->SetRequest(MakeRequest(EVerseCodeModelListingKinds::Class | EVerseCodeModelListingKinds::Interface));
	if (!ReadToEnd(*this, CodeModel, *Plain))
	{
		return false;
	}

	CodeModel.Event().NotifyModelEdited(AlphaPath);
	TestTrue(TEXT("With no index an edit inside a class reads the rows again"), Plain->GetState() == EVerseCodeModelListingState::Reading);

	return ReadToEnd(*this, CodeModel, *Plain);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelListingProgressTest, "System.VerseCodeModel.Listing.Progress", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelListingProgressTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelListingTestsPrivate;

	const FTestScope Scope(ListingSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();

	FListingCacheScope CacheScope(false);
	if (!TestTrue(TEXT("vce.CodeModel.EnableListingCache is registered"), CacheScope.IsFound()))
	{
		return false;
	}

	FVerseCodeModelListingRequest WholeProgram;
	WholeProgram.Kinds = EVerseCodeModelListingKinds::Module | EVerseCodeModelListingKinds::Class
		| EVerseCodeModelListingKinds::Interface | EVerseCodeModelListingKinds::Struct;

	for (const bool bCacheEnabled : { false, true })
	{
		CacheScope.Set(bCacheEnabled);
		const TCHAR* Mode = bCacheEnabled ? TEXT("cache on") : TEXT("cache off");

		const TUniquePtr<FVerseCodeModelListing> Listing = CodeModel.Listings().Open(WholeProgram);
		TestEqual(FString::Printf(TEXT("Nothing is counted before the first step (%s)"), Mode), Listing->GetProgress().TotalNum, 0);

		bool bInBounds = true;
		bool bGoesForward = true;
		bool bTotalHolds = true;
		int32 LastReadNum = 0;
		int32 TotalNum = 0;
		for (const double DeadlineSeconds = FPlatformTime::Seconds() + ReadTimeoutSeconds; Listing->GetState() == EVerseCodeModelListingState::Reading && FPlatformTime::Seconds() < DeadlineSeconds; FPlatformProcess::YieldThread())
		{
			CodeModel.Listings().Advance(0.0);
			if (Listing->GetState() != EVerseCodeModelListingState::Reading)
			{
				break;
			}

			const FVerseCodeModelListingProgress Progress = Listing->GetProgress();
			bInBounds &= Progress.ReadNum >= 0 && Progress.ReadNum <= Progress.TotalNum;
			if (Progress.TotalNum == 0)
			{
				continue;
			}

			// With the cache the count starts again once, from the index's read to the listing's pass over the index.
			if (!bCacheEnabled)
			{
				bGoesForward &= Progress.ReadNum >= LastReadNum;
				bTotalHolds &= TotalNum == 0 || Progress.TotalNum == TotalNum;
			}
			LastReadNum = Progress.ReadNum;
			TotalNum = Progress.TotalNum;
		}

		TestTrue(FString::Printf(TEXT("The read is never past its total (%s)"), Mode), bInBounds);
		TestTrue(FString::Printf(TEXT("The read only goes forward (%s)"), Mode), bGoesForward);
		TestTrue(FString::Printf(TEXT("The total holds through the read (%s)"), Mode), bTotalHolds);
		TestTrue(FString::Printf(TEXT("A total was seen while reading (%s)"), Mode), TotalNum > 0);
		TestTrue(FString::Printf(TEXT("The total covers the rows (%s)"), Mode), TotalNum >= Listing->Num());
		TestTrue(FString::Printf(TEXT("The listing ends its read (%s)"), Mode), Listing->GetState() == EVerseCodeModelListingState::Ready);
		TestEqual(FString::Printf(TEXT("Nothing is counted once Ready (%s)"), Mode), Listing->GetProgress().TotalNum, 0);
	}

	// A bound's total is its implementors.
	CacheScope.Set(false);
	FVerseCodeModelListingRequest Bound = MakeRequest(EVerseCodeModelListingKinds::Class);
	Bound.SubtypeOfVersePath = FTestScope::MakeTestVersePath(TEXT("lst_contract"));
	const TUniquePtr<FVerseCodeModelListing> BoundListing = CodeModel.Listings().Open(Bound);
	CodeModel.Listings().Advance(0.0);
	CodeModel.Listings().Advance(0.0);
	if (BoundListing->GetState() == EVerseCodeModelListingState::Reading)
	{
		TArray<UE::Core::FVersePath> Implementors;
		CodeModel.Query().GatherImplementors(Bound.SubtypeOfVersePath, Implementors);
		TestEqual(TEXT("A bound's total is its implementors"), BoundListing->GetProgress().TotalNum, Implementors.Num());
	}

	return ReadToEnd(*this, CodeModel, *BoundListing);
}

#endif // WITH_AUTOMATION_TESTS
