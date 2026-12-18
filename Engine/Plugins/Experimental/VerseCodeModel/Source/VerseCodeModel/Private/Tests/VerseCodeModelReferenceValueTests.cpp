// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Types/VerseCodeModelType.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

namespace UE::VerseCodeModel::Tests::ReferenceValue
{

const TCHAR* FixtureText = TEXT(R"(
	rv_kind<public> := enum:
	    Red
	    Green
	    Blue
	rv_state<public> := class<abstract> {}
	rv_idle<public> := class(rv_state) {}
	rv_move<public> := class(rv_state) {}
	rv_unrelated<public> := class {}
	rv_subject<public> := class:
	    Kind<public>:rv_kind = rv_kind.Red
	    Kinds<public>:[]rv_kind = array{rv_kind.Green}
	    Child<public>:subtype(rv_state) = rv_idle
	    Children<public>:[]subtype(rv_state) = array{rv_idle, rv_move}
)");

/** The reference a field holds, with the failure reported; null when it is not one. */
TSharedPtr<const FVerseCodeModelReferenceValue> GetReference(FAutomationTestBase& Test, const FVerseCodeModelClass& Class, const TCHAR* FieldName)
{
	const TSharedPtr<const FVerseCodeModelField> Field = Class.GetField(FieldName).Pin();
	const TSharedPtr<const FVerseCodeModelReferenceValue> Reference = Field.IsValid() ? CastNode<FVerseCodeModelReferenceValue>(Field->GetValue().Pin()) : nullptr;
	Test.TestNotNull(*FString::Printf(TEXT("%s holds a reference"), FieldName), Reference.Get());
	return Reference;
}

} // namespace UE::VerseCodeModel::Tests::ReferenceValue

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelReferenceValueExtractTest, "System.VerseCodeModel.ReferenceValue.Extract", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelReferenceValueExtractTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(ReferenceValue::FixtureText);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("rv_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	const FVerseCodeModelType KindType = FVerseCodeModelType::Named(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rv_kind")));
	const FVerseCodeModelType StateType = FVerseCodeModelType::SubtypeOf(FVerseCodeModelType::Named(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rv_state"))));

	if (const TSharedPtr<const FVerseCodeModelReferenceValue> Kind = ReferenceValue::GetReference(*this, *Class, TEXT("Kind")))
	{
		TestTrue(TEXT("Kind names the enumerator"), Kind->GetReferencedVersePath() == FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rv_kind/Red")));
		TestTrue(TEXT("Kind is declared as the enumeration"), Kind->GetDeclaredType() == KindType);
		TestEqual(TEXT("Kind displays the enumerator"), Kind->ToDisplayString(), FString(TEXT("Red")));
	}

	if (const TSharedPtr<const FVerseCodeModelReferenceValue> Child = ReferenceValue::GetReference(*this, *Class, TEXT("Child")))
	{
		TestTrue(TEXT("Child names the class"), Child->GetReferencedVersePath() == FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rv_idle")));
		TestTrue(TEXT("Child is declared as the subtype"), Child->GetDeclaredType() == StateType);
		TestEqual(TEXT("The type displays as subtype(t)"), Child->GetDeclaredType().ToDisplayText(), FString(TEXT("subtype(rv_state)")));
	}

	if (const TSharedPtr<const FVerseCodeModelField> Children = Class->GetField(TEXT("Children")).Pin())
	{
		TestTrue(TEXT("Children is an array of subtypes"), Children->GetType() == FVerseCodeModelType::ArrayOf(StateType));
		const TSharedPtr<const FVerseCodeModelArrayValue> Array = CastNode<FVerseCodeModelArrayValue>(Children->GetValue().Pin());
		if (TestNotNull(TEXT("Children is an array value"), Array.Get()) && TestEqual(TEXT("Two children"), Array->GetElementNum(), 2))
		{
			const TSharedPtr<const FVerseCodeModelReferenceValue> Second = CastNode<FVerseCodeModelReferenceValue>(Array->GetElementValue(1).Pin());
			if (TestNotNull(TEXT("The element is a reference"), Second.Get()))
			{
				TestTrue(TEXT("Naming the second class"), Second->GetReferencedVersePath() == FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rv_move")));
			}
		}
	}

	TestTrue(TEXT("A class whose reference members have defaults can be instantiated"), Class->CanInstantiate());
	TestFalse(TEXT("Reading modifies nothing"), Class->IsModified());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelReferenceValueCandidatesTest, "System.VerseCodeModel.ReferenceValue.Candidates", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelReferenceValueCandidatesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(ReferenceValue::FixtureText);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();

	TArray<UE::Core::FVersePath> Enumerators;
	CodeModel.Query().GatherReferenceCandidates(FVerseCodeModelType::Named(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rv_kind"))), Enumerators);
	TestEqual(TEXT("Three enumerators"), Enumerators.Num(), 3);
	TestTrue(TEXT("Green among them"), Enumerators.Contains(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rv_kind/Green"))));

	TArray<UE::Core::FVersePath> States;
	CodeModel.Query().GatherReferenceCandidates(FVerseCodeModelType::SubtypeOf(FVerseCodeModelType::Named(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rv_state")))), States);
	TestTrue(TEXT("The bound itself"), States.Contains(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rv_state"))));
	TestTrue(TEXT("A subclass"), States.Contains(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rv_move"))));
	TestFalse(TEXT("Not an unrelated class"), States.Contains(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rv_unrelated"))));
	TestFalse(TEXT("Not the subject"), States.Contains(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rv_subject"))));

	TArray<UE::Core::FVersePath> None;
	CodeModel.Query().GatherReferenceCandidates(FVerseCodeModelType::Int(), None);
	CodeModel.Query().GatherReferenceCandidates(FVerseCodeModelType::Named(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rv_state"))), None);
	TestTrue(TEXT("A literal or a plain class type holds no reference"), None.IsEmpty());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The classes a subtype(t) reference may name are the model's, not the last build's: a class added under the bound
// is among them before any build, and one RemoveClass took out is not.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelReferenceValueCandidatesModelEditsTest, "System.VerseCodeModel.ReferenceValue.CandidatesModelEdits", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelReferenceValueCandidatesModelEditsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(ReferenceValue::FixtureText);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath StatePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rv_state"));
	const UE::Core::FVersePath AddedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rv_added"));
	const UE::Core::FVersePath MovePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rv_move"));
	const FVerseCodeModelType StateBound = FVerseCodeModelType::SubtypeOf(FVerseCodeModelType::Named(StatePath));

	const TSharedPtr<FVerseCodeModelClass> Added = CodeModel.AddClass(AddedPath).Pin();
	if (!TestNotNull(TEXT("Adds rv_added"), Added.Get()) || !TestTrue(TEXT("rv_added derives from rv_state"), Added->AddSupertype(StatePath).bOk))
	{
		return false;
	}
	TestTrue(TEXT("Removes the built rv_move"), CodeModel.RemoveClass(MovePath).bOk);

	TArray<UE::Core::FVersePath> States;
	CodeModel.Query().GatherReferenceCandidates(StateBound, States);
	TestTrue(TEXT("The bound itself"), States.Contains(StatePath));
	TestTrue(TEXT("A built subclass"), States.Contains(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rv_idle"))));
	TestTrue(TEXT("The added subclass, before any build"), States.Contains(AddedPath));
	TestFalse(TEXT("Not the removed subclass"), States.Contains(MovePath));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelReferenceValueRegenerateTest, "System.VerseCodeModel.ReferenceValue.Regenerate", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelReferenceValueRegenerateTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(ReferenceValue::FixtureText);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("rv_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelField> Kind = Class->GetMutableField(TEXT("Kind")).Pin();
		const TSharedPtr<FVerseCodeModelField> Child = Class->GetMutableField(TEXT("Child")).Pin();
		const TSharedPtr<FVerseCodeModelReferenceValue> KindValue = Kind.IsValid() ? CastNode<FVerseCodeModelReferenceValue>(Kind->GetMutableValue().Pin()) : nullptr;
		const TSharedPtr<FVerseCodeModelReferenceValue> ChildValue = Child.IsValid() ? CastNode<FVerseCodeModelReferenceValue>(Child->GetMutableValue().Pin()) : nullptr;
		if (!TestNotNull(TEXT("Kind reference"), KindValue.Get()) || !TestNotNull(TEXT("Child reference"), ChildValue.Get()))
		{
			return false;
		}

		KindValue->SetReferencedVersePath(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rv_kind/Green")));
		ChildValue->SetReferencedVersePath(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rv_move")));
		TestTrue(TEXT("A changed reference is modified"), KindValue->IsModified() && Class->IsModified());

		// A new declaration from a reference: the type names the bound, the value names a class under it.
		TestTrue(TEXT("Extra added"), Class->AddField(TEXT("Extra"), FVerseCodeModelValue::Make<FVerseCodeModelReferenceValue>(
			FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rv_idle")),
			FVerseCodeModelType::SubtypeOf(FVerseCodeModelType::Named(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rv_state")))))).IsValid());

		if (!Scope.RegenerateSource(*this, TEXT("rv_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	const FString Stripped = StripWhitespace(UpdatedSourceText);
	TestTrue(*FString::Printf(TEXT("The enumerator is written through its enumeration: %s"), *UpdatedSourceText), Stripped.Contains(TEXT("Kind<public>:rv_kind=rv_kind.Green")));
	TestTrue(TEXT("The class is written by name"), Stripped.Contains(TEXT("Child<public>:subtype(rv_state)=rv_move")));
	TestTrue(TEXT("The added declaration spells type and value"), Stripped.Contains(TEXT("Extra<public>:subtype(rv_state)=rv_idle")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("rv_subject")))
	{
		if (const TSharedPtr<const FVerseCodeModelReferenceValue> Kind = ReferenceValue::GetReference(*this, *Class, TEXT("Kind")))
		{
			TestTrue(TEXT("Reparsed Kind"), Kind->GetReferencedVersePath() == FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rv_kind/Green")));
		}

		if (const TSharedPtr<const FVerseCodeModelReferenceValue> Extra = ReferenceValue::GetReference(*this, *Class, TEXT("Extra")))
		{
			TestTrue(TEXT("Reparsed Extra"), Extra->GetReferencedVersePath() == FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rv_idle")));
		}
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
