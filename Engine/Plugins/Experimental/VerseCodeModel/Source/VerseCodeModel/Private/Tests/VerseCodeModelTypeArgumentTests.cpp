// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelText.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelAccess.h"
#include "Types/VerseCodeModelType.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelTypeArgumentTestsPrivate
{

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

/**
 * Two parametric classes, one of one parameter and one of two, and the places a declaration gives them arguments: a
 * super list, a field, under a former, and as the argument of another.
 */
const TCHAR* TypeArgumentSnippet = TEXT(R"(
	ta_box<public>(t:type) := class:
	    Held<public>:?t = false

	ta_pair<public>(k:type, v:type) := class:
	    Key<public>:?k = false
	    Other<public>:?v = false

	ta_item<public> := class {}

	ta_int_box<public> := class(ta_box(int)):
	    Count<public>:int = 1

	ta_plain<public> := class:
	    Count<public>:int = 2

	ta_subject<public> := class:
	    Box<public>:ta_box(int) = ta_box(int){}
	    Boxes<public>:[]ta_box(ta_item) = array{}
	    Pair<public>:?ta_pair(int, string) = false
	    Nested<public>:?ta_box(ta_box(float)) = false
)");

/** The parametric class alone, unindented so a printed declaration can follow it in the same file. */
const TCHAR* BoxSnippet = TEXT("ta_box<public>(t:type) := class:\n    Held<public>:?t = false\n");

FVerseCodeModelType MakeBoxOf(FVerseCodeModelType TypeArgument)
{
	return FVerseCodeModelType::Named(FTestScope::MakeTestVersePath(TEXT("ta_box")), { MoveTemp(TypeArgument) });
}

void TestFieldType(FAutomationTestBase& Test, const FVerseCodeModelClass& Class, const TCHAR* FieldName, const FVerseCodeModelType& Expected)
{
	const TSharedPtr<const FVerseCodeModelField> Field = Class.GetField(FieldName).Pin();
	if (Test.TestNotNull(*FString::Printf(TEXT("%s field"), FieldName), Field.Get()))
	{
		Test.TestEqual(*FString::Printf(TEXT("%s declared type, as text"), FieldName), Field->GetType().ToDisplayText(), Expected.ToDisplayText());
		Test.TestTrue(*FString::Printf(TEXT("%s declared type, structurally"), FieldName), Field->GetType() == Expected);
	}
}

} // namespace VerseCodeModelTypeArgumentTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTypeArgumentStructureTest, "System.VerseCodeModel.TypeArguments.Structure", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTypeArgumentStructureTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelTypeArgumentTestsPrivate;

	const UE::Core::FVersePath BoxPath = FTestScope::MakeTestVersePath(TEXT("ta_box"));
	const UE::Core::FVersePath PairPath = FTestScope::MakeTestVersePath(TEXT("ta_pair"));

	const FVerseCodeModelType IntBox = MakeBoxOf(FVerseCodeModelType::Int());
	TestTrue(TEXT("Still a Named type"), IntBox.GetKind() == EVerseCodeModelTypeKind::Named);
	TestTrue(TEXT("The path is the parametric class's"), IntBox.GetVersePath() == BoxPath);
	TestEqual(TEXT("One argument"), IntBox.GetTypeArguments().Num(), 1);
	TestTrue(TEXT("The argument is kept as given"), IntBox.GetTypeArguments().Num() == 1 && IntBox.GetTypeArguments()[0] == FVerseCodeModelType::Int());
	TestEqual(TEXT("name(argument)"), IntBox.ToDisplayText(), FString(TEXT("ta_box(int)")));
	TestTrue(TEXT("Valid"), IntBox.IsValid());
	TestTrue(TEXT("Supported"), IntBox.IsSupported());

	TestTrue(TEXT("A Named type has no argument unless given one"), FVerseCodeModelType::Named(BoxPath).GetTypeArguments().IsEmpty());
	TestTrue(TEXT("The arguments count in equality"), IntBox != FVerseCodeModelType::Named(BoxPath));
	TestTrue(TEXT("Each argument counts in equality"), IntBox != MakeBoxOf(FVerseCodeModelType::Float()));
	TestTrue(TEXT("Equal arguments are equal types"), IntBox == MakeBoxOf(FVerseCodeModelType::Int()));

	const FVerseCodeModelType Pair = FVerseCodeModelType::Named(PairPath, { FVerseCodeModelType::Int(), FVerseCodeModelType::String() });
	TestEqual(TEXT("Arguments in parameter order"), Pair.ToDisplayText(), FString(TEXT("ta_pair(int, string)")));

	const FVerseCodeModelType Formed = FVerseCodeModelType::ArrayOf(FVerseCodeModelType::OptionOf(IntBox));
	TestEqual(TEXT("Formers apply over the whole terminal"), Formed.ToDisplayText(), FString(TEXT("[]?ta_box(int)")));
	TestEqual(TEXT("The terminal spells its arguments"), Formed.GetTerminalDisplayText(), FString(TEXT("ta_box(int)")));
	TestEqual(TEXT("The arguments are the terminal's, under any former"), Formed.GetTypeArguments().Num(), 1);

	const FVerseCodeModelType Nested = MakeBoxOf(FVerseCodeModelType::ArrayOf(MakeBoxOf(FVerseCodeModelType::Float())));
	TestEqual(TEXT("An argument is any type"), Nested.ToDisplayText(), FString(TEXT("ta_box([]ta_box(float))")));

	TestFalse(TEXT("An invalid argument makes the type invalid"), MakeBoxOf(FVerseCodeModelType()).IsValid());
	TestTrue(TEXT("An unsupported argument is still valid"), MakeBoxOf(FVerseCodeModelType::Unsupported(TEXT("any"))).IsValid());
	TestFalse(TEXT("An unsupported argument makes the type unsupported"), MakeBoxOf(FVerseCodeModelType::Unsupported(TEXT("any"))).IsSupported());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTypeArgumentExtractTest, "System.VerseCodeModel.TypeArguments.Extract", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTypeArgumentExtractTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelTypeArgumentTestsPrivate;

	const FTestScope Scope(TypeArgumentSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const UE::Core::FVersePath BoxPath = FTestScope::MakeTestVersePath(TEXT("ta_box"));
	const UE::Core::FVersePath PairPath = FTestScope::MakeTestVersePath(TEXT("ta_pair"));
	const FVerseCodeModelType Item = FVerseCodeModelType::Named(FTestScope::MakeTestVersePath(TEXT("ta_item")));

	if (const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("ta_subject")))
	{
		TestFieldType(*this, *Subject, TEXT("Box"), MakeBoxOf(FVerseCodeModelType::Int()));
		TestFieldType(*this, *Subject, TEXT("Boxes"), FVerseCodeModelType::ArrayOf(MakeBoxOf(Item)));
		TestFieldType(*this, *Subject, TEXT("Pair"), FVerseCodeModelType::OptionOf(FVerseCodeModelType::Named(PairPath, { FVerseCodeModelType::Int(), FVerseCodeModelType::String() })));
		TestFieldType(*this, *Subject, TEXT("Nested"), FVerseCodeModelType::OptionOf(MakeBoxOf(MakeBoxOf(FVerseCodeModelType::Float()))));

		// The same types read from text, as the toolset and the details panel give them.
		const TOptional<FVerseCodeModelType> ParsedBox = Scope.GetCodeModel().Text().ParseType(TEXT("ta_box(int)"), Subject->GetVersePath());
		TestTrue(TEXT("`ta_box(int)` parses with its argument"), ParsedBox.IsSet() && *ParsedBox == MakeBoxOf(FVerseCodeModelType::Int()));
		const TOptional<FVerseCodeModelType> ParsedPair = Scope.GetCodeModel().Text().ParseType(TEXT("[]ta_pair(int, ta_item)"), Subject->GetVersePath());
		TestTrue(TEXT("`[]ta_pair(int, ta_item)` parses with both arguments, under its former"),
			ParsedPair.IsSet() && *ParsedPair == FVerseCodeModelType::ArrayOf(FVerseCodeModelType::Named(PairPath, { FVerseCodeModelType::Int(), Item })));
	}

	if (const TSharedPtr<FVerseCodeModelClass> IntBox = Scope.FindSubjectClass(*this, TEXT("ta_int_box")))
	{
		if (TestEqual(TEXT("One supertype"), IntBox->GetSupertypes().Num(), 1))
		{
			const FVerseCodeModelSupertype& Supertype = IntBox->GetSupertypes()[0];
			TestTrue(TEXT("Found by the parametric class's path"), Supertype.GetVersePath() == BoxPath);
			TestEqual(TEXT("Spelled with its argument"), Supertype.Type.ToDisplayText(), FString(TEXT("ta_box(int)")));
			TestTrue(TEXT("Holding its argument"), Supertype.Type == MakeBoxOf(FVerseCodeModelType::Int()));
		}

		TestTrue(TEXT("A subtype of the parametric class, whatever the argument"), IntBox->IsSubtypeOf(BoxPath));
		TestTrue(TEXT("Inherits the parametric class's member"), IntBox->GetField(TEXT("Held")).IsValid());
	}

	// The parametric class itself still reads as a class, its members declared with its type parameters.
	if (const TSharedPtr<FVerseCodeModelClass> Box = Scope.FindSubjectClass(*this, TEXT("ta_box")))
	{
		const TSharedPtr<const FVerseCodeModelField> Held = Box->GetField(TEXT("Held")).Pin();
		if (TestNotNull(TEXT("The parametric class's own member"), Held.Get()))
		{
			TestEqual(TEXT("Declared with the type parameter"), Held->GetType().ToDisplayText(), FString(TEXT("?t")));
			TestFalse(TEXT("Which the model does not support yet"), Held->GetType().IsSupported());
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTypeArgumentSupertypeWriteTest, "System.VerseCodeModel.TypeArguments.WriteSupertype", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTypeArgumentSupertypeWriteTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelTypeArgumentTestsPrivate;
	using UE::VerseCodeModel::Tests::StripWhitespace;

	const UE::Core::FVersePath BoxPath = FTestScope::MakeTestVersePath(TEXT("ta_box"));
	const FVerseCodeModelType StringBox = MakeBoxOf(FVerseCodeModelType::String());

	FString UpdatedSourceText;
	{
		const FTestScope Scope(TypeArgumentSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Plain = Scope.FindSubjectClass(*this, TEXT("ta_plain"));
		if (!Plain.IsValid())
		{
			return false;
		}

		TestFalse(TEXT("An array cannot be inherited"), Plain->CanAddSupertype(FVerseCodeModelType::ArrayOf(StringBox)).bOk);
		TestFalse(TEXT("Nor can a type with an argument the model cannot write"), Plain->CanAddSupertype(MakeBoxOf(FVerseCodeModelType::Unsupported(TEXT("any")))).bOk);
		TestTrue(TEXT("Nothing was added by asking"), Plain->GetSupertypes().IsEmpty());

		if (!TestTrue(TEXT("Adds the parametric class with its argument"), Plain->AddSupertype(StringBox).bOk))
		{
			return false;
		}
		TestFalse(TEXT("Not twice, whatever the argument"), Plain->AddSupertype(MakeBoxOf(FVerseCodeModelType::Int())).bOk);
		TestTrue(TEXT("Held with its argument before any save"), Plain->GetSupertypes().Num() == 1 && Plain->GetSupertypes()[0].Type == StringBox);

		if (!Scope.RegenerateSource(*this, TEXT("ta_plain"), UpdatedSourceText))
		{
			return false;
		}
	}

	TestTrue(*FString::Printf(TEXT("The super list spells the argument: %s"), *UpdatedSourceText), StripWhitespace(UpdatedSourceText).Contains(TEXT("class(ta_box(string))")));

	// Reparsed rather than only string-matched: a super written with the wrong bracketing either fails to compile or
	// comes back as something other than inheritance.
	const FTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Plain = Reparsed.FindSubjectClass(*this, TEXT("ta_plain"));
	if (!Plain.IsValid())
	{
		return false;
	}

	if (TestEqual(TEXT("One supertype after the build"), Plain->GetSupertypes().Num(), 1))
	{
		TestTrue(TEXT("Read back as it was added"), Plain->GetSupertypes()[0].Type == StringBox);
	}
	TestTrue(TEXT("Inherits the parametric class's member"), Plain->GetField(TEXT("Held")).IsValid());
	TestTrue(TEXT("Keeps its own member"), Plain->GetField(TEXT("Count")).IsValid());

	// Taken out and put back by path alone, as the details panel does: the argument the source spells comes back with it.
	TestTrue(TEXT("Removed by path"), Plain->RemoveSupertype(BoxPath).bOk);
	TestFalse(TEXT("Not put back with another argument before a save"), Plain->AddSupertype(MakeBoxOf(FVerseCodeModelType::Int())).bOk);
	TestTrue(TEXT("Put back by path"), Plain->AddSupertype(BoxPath).bOk);
	TestTrue(TEXT("With the argument it had"), Plain->GetSupertypes().Num() == 1 && !Plain->GetSupertypes()[0].IsRemoved() && Plain->GetSupertypes()[0].Type == StringBox);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTypeArgumentGeneratedClassTest, "System.VerseCodeModel.TypeArguments.GeneratedClassPrintsSupertype", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTypeArgumentGeneratedClassTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelTypeArgumentTestsPrivate;
	using UE::VerseCodeModel::Tests::StripWhitespace;

	const UE::Core::FVersePath GeneratedPath = FTestScope::MakeTestVersePath(TEXT("ta_generated"));

	FString GeneratedText;
	{
		const FTestScope Scope(BoxSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		// As VerseAssetReflection declares the class of an asset whose Verse type is parametric.
		FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
		if (!TestTrue(TEXT("Generated"), CodeModel.AddGeneratedClass(GeneratedPath).IsValid()))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Generated = CodeModel.FindClass(GeneratedPath).Pin();
		if (!TestNotNull(TEXT("The generated class opens"), Generated.Get())
			|| !TestTrue(TEXT("Supertype with its argument"), Generated->AddSupertype(MakeBoxOf(FVerseCodeModelType::Logic())).bOk)
			|| !TestTrue(TEXT("The declaration prints"), CodeModel.Text().BuildClassDeclarationText(GeneratedPath, GeneratedText)))
		{
			return false;
		}
	}

	TestTrue(*FString::Printf(TEXT("The super list spells the argument: %s"), *GeneratedText), StripWhitespace(GeneratedText).Contains(TEXT("(ta_box(logic))")));

	const FTestScope Reparsed(FString(BoxSnippet) + TEXT("\n") + GeneratedText + TEXT("\n"));
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Compiled = Reparsed.FindSubjectClass(*this, TEXT("ta_generated")))
	{
		TestTrue(TEXT("The compiled class names the same supertype"), Compiled->GetSupertypes().Num() == 1 && Compiled->GetSupertypes()[0].Type == MakeBoxOf(FVerseCodeModelType::Logic()));
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
