// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Api/VerseCodeModelQuery.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Types/VerseCodeModelClassHeader.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelImplementorsTestsPrivate
{

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

/**
 * Three depths of inheritance and two kinds of super edge, so that a walk that only follows one of
 * them, or only follows it one step, is visibly wrong.
 *
 * Every interface member carries a default, which is what lets the implementing classes leave it
 * alone: an interface member with no initializer must be declared <override> by a concrete class,
 * and that rule has nothing to do with the relation under test.
 */
const TCHAR* ContractSnippet = TEXT(R"(
	contract<public> := interface:
	    Label<public>:string = "unnamed"

	sub_contract<public> := interface(contract):
	    Extra<public>:int = 7

	implements_contract<public> := class<concrete>(contract):
	    Own<public>:int = 1

	implements_sub<public> := class<concrete>(sub_contract):
	    Own<public>:int = 2

	extends_implementor<public> := class<concrete>(implements_contract) {}

	unrelated<public> := class<concrete>:
	    Value<public>:int = 0
)");

/**
 * Checks a whole gathered set at once, as one sorted string.
 *
 * One assertion rather than a count plus a lookup each: the gathers answer in no defined order, so the
 * comparison has to sort anyway, and a mismatch then reports both sets instead of a number.
 */
FString JoinPaths(const TArray<UE::Core::FVersePath>& Paths)
{
	TArray<FString> Texts;
	Texts.Reserve(Paths.Num());
	for (const UE::Core::FVersePath& Path : Paths)
	{
		Texts.Add(Path.ToString());
	}

	return FString::Join(Texts, TEXT(", "));
}

void TestGatheredPaths(
	FAutomationTestBase& Test,
	const FString& What,
	TArray<UE::Core::FVersePath>& Gathered,
	const TArray<FString>& ExpectedNames)
{
	TArray<UE::Core::FVersePath> Expected;
	Expected.Reserve(ExpectedNames.Num());
	for (const FString& ExpectedName : ExpectedNames)
	{
		Expected.Add(FTestScope::MakeTestVersePath(ExpectedName));
	}

	Gathered.Sort(FVersePathLess());
	Expected.Sort(FVersePathLess());

	Test.TestEqual(*What, JoinPaths(Gathered), JoinPaths(Expected));
}

void TestSupertypes(
	FAutomationTestBase& Test,
	const FTestScope& Scope,
	const FString& ClassName,
	const TArray<FString>& ExpectedNames)
{

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();

	TArray<UE::Core::FVersePath> Supertypes;
	CodeModel.Query().GatherSupertypes(FTestScope::MakeTestVersePath(ClassName), Supertypes);

	TestGatheredPaths(Test, FString::Printf(TEXT("'%s' supertypes"), *ClassName), Supertypes, ExpectedNames);
}

void TestImplementors(
	FAutomationTestBase& Test,
	const FTestScope& Scope,
	const FString& ClassName,
	const TArray<FString>& ExpectedNames)
{

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();

	TArray<UE::Core::FVersePath> Implementors;
	CodeModel.Query().GatherImplementors(FTestScope::MakeTestVersePath(ClassName), Implementors);

	TestGatheredPaths(Test, FString::Printf(TEXT("'%s' implementors"), *ClassName), Implementors, ExpectedNames);
}

} // namespace VerseCodeModelImplementorsTestsPrivate

// -----------------------------------------------------------------------------------------------------
// An interface reports everything below it, however far below and whichever edge it came through.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelInterfaceImplementorsTest, "System.VerseCodeModel.Implementors.Interface", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelInterfaceImplementorsTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelImplementorsTestsPrivate;

	const FTestScope Scope(ContractSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	// extends_implementor is three edges away and names nothing in this list, which is the case a
	// direct-edges-only answer would miss.
	TestImplementors(*this, Scope, TEXT("contract"),
		{ TEXT("sub_contract"), TEXT("implements_contract"), TEXT("implements_sub"), TEXT("extends_implementor") });

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The walk goes down only. A sub-interface does not report its parent's other implementors.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSubInterfaceImplementorsTest, "System.VerseCodeModel.Implementors.SubInterface", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSubInterfaceImplementorsTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelImplementorsTestsPrivate;

	const FTestScope Scope(ContractSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	TestImplementors(*this, Scope, TEXT("sub_contract"), { TEXT("implements_sub") });

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A class answers the same question with its subclasses.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassImplementorsTest, "System.VerseCodeModel.Implementors.Subclasses", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassImplementorsTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelImplementorsTestsPrivate;

	const FTestScope Scope(ContractSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	TestImplementors(*this, Scope, TEXT("implements_contract"), { TEXT("extends_implementor") });

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A leaf reports nothing, and so does a path that is not a class at all.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelNoImplementorsTest, "System.VerseCodeModel.Implementors.None", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelNoImplementorsTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelImplementorsTestsPrivate;

	const FTestScope Scope(ContractSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	TestImplementors(*this, Scope, TEXT("unrelated"), {});
	TestImplementors(*this, Scope, TEXT("extends_implementor"), {});
	TestImplementors(*this, Scope, TEXT("no_such_class"), {});

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The same edges read upwards: a class reports its superclass chain and the interfaces along it.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassSupertypesTest, "System.VerseCodeModel.Supertypes.Class", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassSupertypesTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelImplementorsTestsPrivate;

	const FTestScope Scope(ContractSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	// contract is named by neither of these, so both answers need the walk to keep going past the one
	// edge the class declares.
	TestSupertypes(*this, Scope, TEXT("extends_implementor"), { TEXT("implements_contract"), TEXT("contract") });
	TestSupertypes(*this, Scope, TEXT("implements_sub"), { TEXT("sub_contract"), TEXT("contract") });

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An interface has supertypes too, and a root has none.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelInterfaceSupertypesTest, "System.VerseCodeModel.Supertypes.Interface", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelInterfaceSupertypesTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelImplementorsTestsPrivate;

	const FTestScope Scope(ContractSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	TestSupertypes(*this, Scope, TEXT("sub_contract"), { TEXT("contract") });

	// Nothing stands above a class that declares no superclass: uLang leaves _Superclass null rather
	// than pointing it at a universal base.
	TestSupertypes(*this, Scope, TEXT("contract"), {});
	TestSupertypes(*this, Scope, TEXT("unrelated"), {});
	TestSupertypes(*this, Scope, TEXT("no_such_class"), {});

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The gathers answer as the model has it before any build: an added class is listed, and a supertype added or
// removed is followed, down to the subclasses the model never extracted, which inherit the edit.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelModelEditsImplementorsTest, "System.VerseCodeModel.Implementors.ModelEdits", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelModelEditsImplementorsTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelImplementorsTestsPrivate;

	// The two below_ classes are never extracted here: they reach the edits only through what they inherit.
	const FTestScope Scope(TEXT(R"(
		me_contract<public> := interface:
		    Label<public>:string = "unnamed"

		me_implementor<public> := class<concrete>(me_contract):
		    Own<public>:int = 1

		me_below_implementor<public> := class<concrete>(me_implementor) {}

		me_plain<public> := class<concrete>:
		    Value<public>:int = 0

		me_below_plain<public> := class<concrete>(me_plain) {}
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath ContractPath = FTestScope::MakeTestVersePath(TEXT("me_contract"));
	TestImplementors(*this, Scope, TEXT("me_contract"), { TEXT("me_implementor"), TEXT("me_below_implementor") });

	// An added class, given the interface.
	const UE::Core::FVersePath AddedPath = FTestScope::MakeTestVersePath(TEXT("me_added"));
	const TSharedPtr<FVerseCodeModelClass> Added = CodeModel.AddClass(AddedPath).Pin();
	if (!TestNotNull(TEXT("Adds me_added"), Added.Get()) || !TestTrue(TEXT("me_added takes the interface"), Added->AddSupertype(ContractPath).bOk))
	{
		return false;
	}

	TArray<UE::Core::FVersePath> AllPaths;
	CodeModel.Query().GatherAllClassVersePaths(AllPaths);
	TestTrue(TEXT("The added class is among all classes"), AllPaths.Contains(AddedPath));

	// The same classes a page at a time, for a caller that reads them over several frames.
	TArray<UE::Core::FVersePath> PagedPaths;
	int32 PageNum = 0;
	for (int32 Cursor = 0; Cursor != INDEX_NONE && PageNum < 100000; ++PageNum)
	{
		Cursor = CodeModel.Query().GatherClassVersePathsPage(Cursor, 3, PagedPaths);
	}
	auto IsPathBefore = [](const UE::Core::FVersePath& Left, const UE::Core::FVersePath& Right)
	{
		return Left.ToString().Compare(Right.ToString(), ESearchCase::CaseSensitive) < 0;
	};
	AllPaths.Sort(IsPathBefore);
	PagedPaths.Sort(IsPathBefore);
	TestTrue(TEXT("The pages end, and there are several"), PageNum > 1 && PageNum < 100000);
	TestEqual(TEXT("The pages give every class once, the added one included"), PagedPaths, AllPaths);

	// A header is read without extracting the class: the held class answers as edited, the others as built.
	TArray<FVerseCodeModelClassHeader> Headers;
	CodeModel.Query().GatherClassHeaders(AllPaths, Headers);
	TestEqual(TEXT("Every class has a header"), Headers.Num(), AllPaths.Num());
	const FVerseCodeModelClassHeader* AddedHeader = Headers.FindByPredicate([&AddedPath](const FVerseCodeModelClassHeader& Header)
	{
		return Header.VersePath == AddedPath;
	});
	TestTrue(TEXT("The added class's header has the interface it was given"), AddedHeader && AddedHeader->Supertypes.Contains(ContractPath));

	TArray<UE::Core::FVersePath> UnderRoot;
	CodeModel.Query().GatherClassVersePaths(GetVersePathParent(AddedPath), UnderRoot);
	TestTrue(TEXT("The added class is under its module"), UnderRoot.Contains(AddedPath));

	TestSupertypes(*this, Scope, TEXT("me_added"), { TEXT("me_contract") });
	TestImplementors(*this, Scope, TEXT("me_contract"), { TEXT("me_implementor"), TEXT("me_below_implementor"), TEXT("me_added") });

	// A built class given the interface in the model: its subclass inherits it without being extracted.
	const TSharedPtr<FVerseCodeModelClass> Plain = Scope.FindSubjectClass(*this, TEXT("me_plain"));
	if (!Plain.IsValid() || !TestTrue(TEXT("me_plain takes the interface"), Plain->AddSupertype(ContractPath).bOk))
	{
		return false;
	}

	TestSupertypes(*this, Scope, TEXT("me_below_plain"), { TEXT("me_plain"), TEXT("me_contract") });
	TestImplementors(*this, Scope, TEXT("me_contract"),
		{ TEXT("me_implementor"), TEXT("me_below_implementor"), TEXT("me_added"), TEXT("me_plain"), TEXT("me_below_plain") });

	// A built class losing the interface in the model: its subclass loses it too.
	const TSharedPtr<FVerseCodeModelClass> Implementor = Scope.FindSubjectClass(*this, TEXT("me_implementor"));
	if (!Implementor.IsValid() || !TestTrue(TEXT("me_implementor drops the interface"), Implementor->RemoveSupertype(ContractPath).bOk))
	{
		return false;
	}

	TestSupertypes(*this, Scope, TEXT("me_below_implementor"), { TEXT("me_implementor") });
	TestImplementors(*this, Scope, TEXT("me_contract"), { TEXT("me_added"), TEXT("me_plain"), TEXT("me_below_plain") });

	// Taken out again before a build, the added class is gone from every answer.
	TestTrue(TEXT("Removes me_added"), CodeModel.RemoveClass(AddedPath).bOk);
	AllPaths.Reset();
	CodeModel.Query().GatherAllClassVersePaths(AllPaths);
	TestFalse(TEXT("The removed added class is no longer among all classes"), AllPaths.Contains(AddedPath));
	TestImplementors(*this, Scope, TEXT("me_contract"), { TEXT("me_plain"), TEXT("me_below_plain") });

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A class RemoveClass took out is gone from every answer before its save, built or not. A subclass still names it as
// a supertype, as its source does until someone fixes it, but reaches nothing above it.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRemovedClassImplementorsTest, "System.VerseCodeModel.Implementors.RemovedClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRemovedClassImplementorsTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelImplementorsTestsPrivate;

	// rm_leaf is never extracted here: it reaches the removal only through what it inherits.
	const FTestScope Scope(TEXT(R"(
		rm_contract<public> := interface:
		    Label<public>:string = "unnamed"

		rm_middle<public> := class<concrete>(rm_contract):
		    Own<public>:int = 1

		rm_leaf<public> := class<concrete>(rm_middle) {}
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath MiddlePath = FTestScope::MakeTestVersePath(TEXT("rm_middle"));
	const UE::Core::FVersePath LeafPath = FTestScope::MakeTestVersePath(TEXT("rm_leaf"));
	TestImplementors(*this, Scope, TEXT("rm_contract"), { TEXT("rm_middle"), TEXT("rm_leaf") });

	if (!TestTrue(TEXT("Removes the built rm_middle"), CodeModel.RemoveClass(MiddlePath).bOk))
	{
		return false;
	}

	TestFalse(TEXT("HasVersePath reads rm_middle as gone"), CodeModel.Query().HasVersePath(MiddlePath));
	TestFalse(TEXT("FindClass no longer hands rm_middle out"), CodeModel.FindClass(MiddlePath).IsValid());

	TArray<UE::Core::FVersePath> AllPaths;
	CodeModel.Query().GatherAllClassVersePaths(AllPaths);
	TestFalse(TEXT("rm_middle is not among all classes"), AllPaths.Contains(MiddlePath));
	TestTrue(TEXT("rm_leaf still is"), AllPaths.Contains(LeafPath));

	TestSupertypes(*this, Scope, TEXT("rm_leaf"), { TEXT("rm_middle") });
	TestSupertypes(*this, Scope, TEXT("rm_middle"), {});
	TestImplementors(*this, Scope, TEXT("rm_contract"), {});
	TestImplementors(*this, Scope, TEXT("rm_middle"), { TEXT("rm_leaf") });

	return true;
}

#endif // WITH_AUTOMATION_TESTS
