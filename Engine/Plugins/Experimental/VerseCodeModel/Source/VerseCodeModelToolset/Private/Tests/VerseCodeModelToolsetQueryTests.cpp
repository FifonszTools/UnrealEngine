// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "VerseCodeModelTools.h"
#include "VerseCodeModelToolsetTestUtilities.h"
#include "VerseCodeModelToolsetTypes.h"

namespace UE::VerseCodeModel::Toolset::QueryTests
{

using namespace UE::VerseCodeModel::Toolset::TestUtilities;

/** A small hierarchy, module-level constants and an enumeration, in one file. */
const TCHAR* QuerySnippet = TEXT(R"(
	vq_limit<public>:float = 3.5

	vq_count<public>:int = 4

	vq_kind<public> := enum:
	    Red
	    Green

	vq_state<public> := class<abstract> {}

	vq_idle<public> := class(vq_state) {}

	vq_contract<public> := interface {}

	vq_worker<public> := class(vq_idle, vq_contract):
	    Limit<public>:float = 1.0

	vq_unrelated<public> := class:
	    Count<public>:int = 1
)");

/** Attribute classes, which only code under an Epic root may declare. */
const TCHAR* AttributeSnippet = TEXT(R"(
	@attribscope_class
	vqa_class_marker<public> := class<computes>(attribute) {}

	@attribscope_data
	vqa_data_marker<public> := class<computes>(attribute) {}

	vqa_target<public> := class {}
)");

} // namespace UE::VerseCodeModel::Toolset::QueryTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetHierarchyQueriesTest, "System.VerseCodeModelToolset.HierarchyQueries", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetHierarchyQueriesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::QueryTests;

	IgnoreCapturedScriptErrors(*this);
	const FToolsetTestScope Scope(QuerySnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FString State = Scope.Path(TEXT("vq_state"));
	const FString Idle = Scope.Path(TEXT("vq_idle"));
	const FString Contract = Scope.Path(TEXT("vq_contract"));
	const FString Worker = Scope.Path(TEXT("vq_worker"));
	const FString Unrelated = Scope.Path(TEXT("vq_unrelated"));
	const FString Added = Scope.Path(TEXT("vq_added"));

	const FString Errors = CaptureRaisedErrors([this, &State, &Idle, &Contract, &Worker, &Unrelated, &Added]()
	{
		const TArray<FString> Supertypes = UVerseCodeModelTools::GetSupertypes(Worker);
		TestTrue(TEXT("Every supertype, however far up"), Supertypes.Contains(Idle) && Supertypes.Contains(State) && Supertypes.Contains(Contract));
		TestFalse(TEXT("Not the class itself"), Supertypes.Contains(Worker));

		const TArray<FString> Implementors = UVerseCodeModelTools::GetImplementors(State);
		TestTrue(TEXT("Every class deriving, however far down"), Implementors.Contains(Idle) && Implementors.Contains(Worker));
		TestFalse(TEXT("Not an unrelated class"), Implementors.Contains(Unrelated));
		TestTrue(TEXT("An interface's implementors"), UVerseCodeModelTools::GetImplementors(Contract).Contains(Worker));

		// The edits are followed before any build.
		UVerseCodeModelTools::RemoveSupertype(Worker, Contract);
		TestFalse(TEXT("A supertype taken off is gone"), UVerseCodeModelTools::GetSupertypes(Worker).Contains(Contract));
		TestFalse(TEXT("And the class no longer implements it"), UVerseCodeModelTools::GetImplementors(Contract).Contains(Worker));
		UVerseCodeModelTools::AddClass(Added);
		UVerseCodeModelTools::AddSupertype(Added, Idle);
		TestTrue(TEXT("A class added under the hierarchy is among the implementors"), UVerseCodeModelTools::GetImplementors(State).Contains(Added));
		TestTrue(TEXT("And has its supertypes"), UVerseCodeModelTools::GetSupertypes(Added).Contains(State));

		// Saved together: the class, and every other modified class of its file.
		TestEqual(TEXT("The worker alone is modified, so its save writes it alone"), UVerseCodeModelTools::GetSavedWith(Worker), TArray<FString>({ Worker }));
		UVerseCodeModelTools::SetValue(Unrelated, TEXT("Count"), TEXT("2"));
		const TArray<FString> Saved = UVerseCodeModelTools::GetSavedWith(Worker);
		TestTrue(TEXT("A modified class of the same file is saved with it"), Saved.Contains(Worker) && Saved.Contains(Unrelated));
		TestFalse(TEXT("An unmodified one is not"), Saved.Contains(Idle));
		TestFalse(TEXT("Nor a class of a file of its own"), Saved.Contains(Added));
	});
	TestEqual(TEXT("Nothing was raised"), Errors, FString());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetCandidateQueriesTest, "System.VerseCodeModelToolset.CandidateQueries", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetCandidateQueriesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::QueryTests;

	IgnoreCapturedScriptErrors(*this);
	{
		const FToolsetTestScope Scope(QuerySnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const FString Worker = Scope.Path(TEXT("vq_worker"));
		const FString Errors = CaptureRaisedErrors([this, &Scope, &Worker]()
		{
			const TArray<FString> States = UVerseCodeModelTools::GetReferenceCandidates(Worker, TEXT("subtype(vq_state)"));
			TestTrue(TEXT("The bound and the classes deriving from it"), States.Contains(Scope.Path(TEXT("vq_state"))) && States.Contains(Scope.Path(TEXT("vq_idle"))) && States.Contains(Worker));
			TestFalse(TEXT("Not an unrelated class"), States.Contains(Scope.Path(TEXT("vq_unrelated"))));
			TestEqual(TEXT("An enumeration's enumerators"), UVerseCodeModelTools::GetReferenceCandidates(Worker, TEXT("vq_kind")),
				TArray<FString>({ Scope.Path(TEXT("vq_kind/Red")), Scope.Path(TEXT("vq_kind/Green")) }));
			TestTrue(TEXT("A literal type holds no reference"), UVerseCodeModelTools::GetReferenceCandidates(Worker, TEXT("int")).IsEmpty());

			const FString Added = Scope.Path(TEXT("vq_added"));
			UVerseCodeModelTools::AddClass(Added);
			UVerseCodeModelTools::AddSupertype(Added, Scope.Path(TEXT("vq_state")));
			TestTrue(TEXT("A class added under the bound is a candidate before any build"), UVerseCodeModelTools::GetReferenceCandidates(Worker, TEXT("subtype(vq_state)")).Contains(Added));

			const TArray<FString> Floats = UVerseCodeModelTools::GetConstantCandidates(Worker, TEXT("float"));
			TestTrue(TEXT("A float constant of the module"), Floats.Contains(Scope.Path(TEXT("vq_limit"))));
			TestFalse(TEXT("Not an int one"), Floats.Contains(Scope.Path(TEXT("vq_count"))));
			TestFalse(TEXT("Not a field of a class"), Floats.Contains(Scope.Path(TEXT("vq_worker/Limit"))));
			TestTrue(TEXT("The int constant for an int"), UVerseCodeModelTools::GetConstantCandidates(Worker, TEXT("int")).Contains(Scope.Path(TEXT("vq_count"))));
		});
		TestEqual(TEXT("Nothing was raised"), Errors, FString());

		const FString BadType = CaptureRaisedErrors([&Worker]()
		{
			UVerseCodeModelTools::GetReferenceCandidates(Worker, TEXT("/Nowhere.com/Nothing/nothing"));
			UVerseCodeModelTools::GetConstantCandidates(Worker, TEXT("not a type"));
		});
		TestTrue(TEXT("Text that is no type raises, for each"), BadType.Contains(TEXT("'/Nowhere.com/Nothing/nothing' is not a type")) && BadType.Contains(TEXT("'not a type' is not a type")));
	}

	const FToolsetTestScope AttributeScope(AttributeSnippet, UE::VerseCodeModel::Tests::EVerseCodeModelTestRoot::Epic);
	if (!AttributeScope.ReportCompiled(*this))
	{
		return false;
	}

	TArray<FString> Attributes;
	TestEqual(TEXT("The attribute candidates read"), CaptureRaisedErrors([&Attributes, &AttributeScope]()
	{
		Attributes = UVerseCodeModelTools::GetAttributeCandidates(AttributeScope.Path(TEXT("vqa_target")));
	}), FString());
	TestTrue(TEXT("An attribute a class may carry"), Attributes.Contains(AttributeScope.Path(TEXT("vqa_class_marker"))));
	TestFalse(TEXT("Not one only data members take"), Attributes.Contains(AttributeScope.Path(TEXT("vqa_data_marker"))));
	TestTrue(TEXT("A path that names no class raises"), CaptureRaisedErrors([&AttributeScope]() { UVerseCodeModelTools::GetAttributeCandidates(AttributeScope.Path(TEXT("vqa_missing"))); }).Contains(TEXT("No class at Verse path")));
	return true;
}

#endif // WITH_AUTOMATION_TESTS
