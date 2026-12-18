// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// `castable_subtype(t)`, `concrete_subtype(t)`, `castable_concrete_subtype(t)`: the subtype form with its constraint,
// read, written back as spelled, holding a reference whose candidates the constraint limits.

namespace UE::VerseCodeModel::ConstrainedSubtypeTests
{

using UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;
using UE::VerseCodeModel::Tests::StripWhitespace;

static const TCHAR* const ConstrainedSnippet = TEXT(R"(
	cs_castable<public> := class<castable> {}
	cs_castable_sub<public> := class(cs_castable) {}
	cs_concrete<public> := class<concrete> {}
	cs_concrete_sub<public> := class<concrete>(cs_concrete) {}
	cs_concrete_plain<public> := class(cs_concrete) {}

	cs_subject<public> := class:
	    Pick<public>:castable_subtype(cs_castable) = cs_castable
	    Made<public>:concrete_subtype(cs_concrete) = cs_concrete
)");

static UE::Core::FVersePath MakePath(const TCHAR* Name)
{
	return FVerseCodeModelTestScope::MakeTestVersePath(Name);
}

static FString JoinPaths(const TArray<UE::Core::FVersePath>& Paths)
{
	TArray<FString> Texts;
	for (const UE::Core::FVersePath& Path : Paths)
	{
		Texts.Add(GetVersePathLeaf(Path));
	}
	return FString::Join(Texts, TEXT(", "));
}

} // namespace UE::VerseCodeModel::ConstrainedSubtypeTests

/** The candidates a constrained subtype admits, and picking another, written back with the constraint and compiled. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelConstrainedSubtypePickTest, "System.VerseCodeModel.ConstrainedSubtype.Pick", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelConstrainedSubtypePickTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::ConstrainedSubtypeTests;

	const FVerseCodeModelTestScope Scope(ConstrainedSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("cs_subject"));
	const TSharedPtr<FVerseCodeModelReferenceValue> Pick = Class.IsValid() ? ResolveMutableValueAs<FVerseCodeModelReferenceValue>(Class->GetMutableField(TEXT("Pick"))) : nullptr;
	const TSharedPtr<FVerseCodeModelReferenceValue> Made = Class.IsValid() ? ResolveMutableValueAs<FVerseCodeModelReferenceValue>(Class->GetMutableField(TEXT("Made"))) : nullptr;
	if (!TestNotNull(TEXT("Pick holds a reference"), Pick.Get()) || !TestNotNull(TEXT("Made holds a reference"), Made.Get()))
	{
		return false;
	}

	TestTrue(TEXT("Declared castable"), Pick->GetDeclaredType().GetSubtypeConstraint() == EVerseCodeModelSubtypeConstraint::Castable);

	TArray<UE::Core::FVersePath> Castables;
	CodeModel.Query().GatherReferenceCandidates(Pick->GetDeclaredType(), Castables);
	AddInfo(FString::Printf(TEXT("castable_subtype(cs_castable) admits: %s"), *JoinPaths(Castables)));
	TestTrue(TEXT("The castable bound and its subclass"), Castables.Contains(MakePath(TEXT("cs_castable"))) && Castables.Contains(MakePath(TEXT("cs_castable_sub"))));

	TArray<UE::Core::FVersePath> Concretes;
	CodeModel.Query().GatherReferenceCandidates(Made->GetDeclaredType(), Concretes);
	AddInfo(FString::Printf(TEXT("concrete_subtype(cs_concrete) admits: %s"), *JoinPaths(Concretes)));
	TestTrue(TEXT("The concrete classes"), Concretes.Contains(MakePath(TEXT("cs_concrete"))) && Concretes.Contains(MakePath(TEXT("cs_concrete_sub"))));

	TArray<UE::Core::FVersePath> Unconstrained;
	CodeModel.Query().GatherReferenceCandidates(FVerseCodeModelType::SubtypeOf(FVerseCodeModelType::Named(MakePath(TEXT("cs_concrete")))), Unconstrained);
	TestTrue(TEXT("subtype(t) admits every subclass"), Unconstrained.Contains(MakePath(TEXT("cs_concrete_plain"))));
	TestTrue(TEXT("A constraint admits no more than subtype(t)"), Concretes.Num() <= Unconstrained.Num());

	TestTrue(TEXT("Another castable class is picked"), Pick->SetReferencedVersePath(MakePath(TEXT("cs_castable_sub"))).bOk);
	TestTrue(TEXT("Another concrete class is picked"), Made->SetReferencedVersePath(MakePath(TEXT("cs_concrete_sub"))).bOk);

	FString Source;
	if (Scope.RegenerateSource(*this, TEXT("cs_subject"), Source))
	{
		const FString Stripped = StripWhitespace(Source);
		TestTrue(TEXT("The pick is written under its constraint"), Stripped.Contains(TEXT("Pick<public>:castable_subtype(cs_castable)=cs_castable_sub")));
		TestTrue(TEXT("So is the other"), Stripped.Contains(TEXT("Made<public>:concrete_subtype(cs_concrete)=cs_concrete_sub")));
		if (TestTrue(TEXT("The regenerated source compiles"), Scope.RecompileWithTexts(Source)))
		{
			const TSharedPtr<const FVerseCodeModelReferenceValue> Reread = ResolveMutableValueAs<FVerseCodeModelReferenceValue>(Class->GetMutableField(TEXT("Pick")));
			TestTrue(TEXT("Read back as picked"), Reread.IsValid() && Reread->GetReferencedVersePath() == MakePath(TEXT("cs_castable_sub")));
			TestTrue(TEXT("Under its constraint"), Reread.IsValid() && Reread->GetDeclaredType().GetSubtypeConstraint() == EVerseCodeModelSubtypeConstraint::Castable);
			TestFalse(TEXT("Nothing is left to write"), Class->IsModified());
		}
	}

	return true;
}

/** A constrained type parsed from text and declared on a new field: written with the constraint and compiled. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelConstrainedSubtypeDeclareTest, "System.VerseCodeModel.ConstrainedSubtype.Declare", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelConstrainedSubtypeDeclareTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::ConstrainedSubtypeTests;

	const FVerseCodeModelTestScope Scope(ConstrainedSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("cs_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	for (const EVerseCodeModelSubtypeConstraint Constraint : { EVerseCodeModelSubtypeConstraint::Castable, EVerseCodeModelSubtypeConstraint::Concrete, EVerseCodeModelSubtypeConstraint::CastableConcrete })
	{
		const FString Text = FString::Printf(TEXT("%s(cs_castable)"), FVerseCodeModelType::GetSubtypeMacroName(Constraint));
		const TOptional<FVerseCodeModelType> Parsed = CodeModel.Text().ParseType(Text, Class->GetVersePath());
		TestTrue(*FString::Printf(TEXT("%s parses with its constraint"), *Text),
			Parsed.IsSet() && *Parsed == FVerseCodeModelType::SubtypeOf(FVerseCodeModelType::Named(MakePath(TEXT("cs_castable"))), Constraint));
	}

	const FVerseCodeModelType Castable = FVerseCodeModelType::SubtypeOf(FVerseCodeModelType::Named(MakePath(TEXT("cs_castable"))), EVerseCodeModelSubtypeConstraint::Castable);
	TestEqual(TEXT("Displayed as spelled"), Castable.ToDisplayText(), FString(TEXT("castable_subtype(cs_castable)")));
	TestTrue(TEXT("Not equal to the plain subtype"), Castable != FVerseCodeModelType::SubtypeOf(FVerseCodeModelType::Named(MakePath(TEXT("cs_castable")))));

	const TSharedPtr<FVerseCodeModelValue> Value = CodeModel.MakeUnauthoredValue(Castable);
	if (!TestTrue(TEXT("A value of it is a reference"), Value.IsValid() && Value->IsA<FVerseCodeModelReferenceValue>()))
	{
		return false;
	}

	StaticCastSharedPtr<FVerseCodeModelReferenceValue>(Value)->SetReferencedVersePath(MakePath(TEXT("cs_castable_sub")));
	TestTrue(TEXT("Declared on a new field"), Class->AddField(TEXT("Added"), Value.ToSharedRef()).IsValid());

	FString Source;
	if (Scope.RegenerateSource(*this, TEXT("cs_subject"), Source))
	{
		TestTrue(*FString::Printf(TEXT("Written with its constraint: %s"), *Source), StripWhitespace(Source).Contains(TEXT("Added<public>:castable_subtype(cs_castable)=cs_castable_sub")));
		TestTrue(TEXT("And compiles"), Scope.RecompileWithTexts(Source));
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
