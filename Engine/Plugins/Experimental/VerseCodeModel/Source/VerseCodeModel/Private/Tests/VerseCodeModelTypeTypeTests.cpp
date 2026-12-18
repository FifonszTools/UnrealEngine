// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelType.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelTypeTypeTestsPrivate
{

const TCHAR* TypeTypeSnippet = TEXT(R"(
	tt_base<public> := class {}
	tt_sub<public> := class(tt_base) {}
	tt_castable<public> := class<castable> {}
	tt_castable_sub<public> := class(tt_castable) {}
	tt_concrete<public> := class<concrete> {}
	tt_both<public> := class<castable><concrete> {}

	tt_holder<public> := class<concrete>:
	    Kind<public>:castable_subtype(tt_castable) = tt_castable_sub

	tt_subject<public> := class:
	    Sub<public>:subtype(tt_base) = tt_sub
	    AnyType<public>:type = tt_sub
	    NoInitType<public>:type
	    Castable<public>:castable_subtype(tt_castable) = tt_castable_sub
	    Concrete<public>:concrete_subtype(tt_concrete) = tt_concrete
	    Both<public>:castable_concrete_subtype(tt_both) = tt_both
	    NoInitCastable<public>:castable_subtype(tt_castable)
	    Subs<public>:[]subtype(tt_base) = array{tt_sub}
	    Castables<public>:[]castable_subtype(tt_castable) = array{tt_castable_sub}
	    Holder<public>:tt_holder = tt_holder{}
	    Count<public>:int = 1
)");

} // namespace VerseCodeModelTypeTypeTestsPrivate

// -----------------------------------------------------------------------------------------------------
// Each spelling of a type of types: the declared type and the value agree on whether a class is held by name.
// `subtype(t)` and its constrained spellings have a form; `type` is an unsupported type, and its initializer no
// reference: it is held as the expression it spells, and a declaration without one holds an unsupported value.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTypeTypeSpellingsTest, "System.VerseCodeModel.TypeType.Spellings", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTypeTypeSpellingsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelTypeTypeTestsPrivate;

	const FVerseCodeModelTestScope Scope(TypeTypeSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("tt_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	const UE::Core::FVersePath BasePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("tt_base"));

	// The one spelling with a form: a class picked by name under the bound.
	if (const TSharedPtr<const FVerseCodeModelField> Sub = Class->GetField(TEXT("Sub")).Pin(); TestNotNull(TEXT("Sub"), Sub.Get()))
	{
		TestTrue(TEXT("subtype(t) is a Subtype"), Sub->GetType() == FVerseCodeModelType::SubtypeOf(FVerseCodeModelType::Named(BasePath)));
		const TSharedPtr<const FVerseCodeModelReferenceValue> Reference = CastNode<FVerseCodeModelReferenceValue>(Sub->GetValue().Pin());
		TestTrue(TEXT("Holding a reference to the class"), Reference.IsValid() && Reference->GetReferencedVersePath() == FVerseCodeModelTestScope::MakeTestVersePath(TEXT("tt_sub")));
	}

	if (const TSharedPtr<const FVerseCodeModelField> Subs = Class->GetField(TEXT("Subs")).Pin(); TestNotNull(TEXT("Subs"), Subs.Get()))
	{
		const TSharedPtr<const FVerseCodeModelArrayValue> Array = CastNode<FVerseCodeModelArrayValue>(Subs->GetValue().Pin());
		TestTrue(TEXT("[]subtype(t) is an array of references"), Array.IsValid() && Array->GetElementNum() == 1 && Array->GetElementValue(0).Pin()->IsA<FVerseCodeModelReferenceValue>());
	}

	// Every other spelling: the compiler's text for the type, and never a reference under it: the initializer's text
	// (ExpectedValueText) held as an expression, or an unsupported value where the declaration has no initializer.
	const auto TestUnsupported = [this, &Class](const TCHAR* FieldName, const TCHAR* ExpectedText, const TCHAR* ExpectedValueText = nullptr)
	{
		const TSharedPtr<const FVerseCodeModelField> Field = Class->GetField(FieldName).Pin();
		if (!TestNotNull(FieldName, Field.Get()))
		{
			return;
		}

		TestTrue(FString::Printf(TEXT("%s's type is unsupported"), FieldName), Field->GetType().GetKind() == EVerseCodeModelTypeKind::Unsupported);
		TestEqual(FString::Printf(TEXT("%s keeps the compiler's spelling"), FieldName), StripWhitespace(Field->GetType().ToDisplayText()), FString(ExpectedText));
		const TSharedPtr<const FVerseCodeModelValue> Value = Field->GetValue().Pin();
		if (ExpectedValueText == nullptr)
		{
			TestTrue(FString::Printf(TEXT("%s's value is unsupported too"), FieldName), Value->IsA<FVerseCodeModelUnsupportedValue>());
			return;
		}

		TestTrue(FString::Printf(TEXT("%s's value is no reference: the expression it spells"), FieldName), Value->IsA<FVerseCodeModelExpressionValue>());
		TestEqual(FString::Printf(TEXT("%s's value holds its text"), FieldName), Value->ToDisplayString(), FString(ExpectedValueText));
	};
	TestUnsupported(TEXT("AnyType"), TEXT("type"), TEXT("tt_sub"));
	TestUnsupported(TEXT("NoInitType"), TEXT("type"));

	// The constrained spellings: a subtype with its constraint, holding a reference to the class.
	const auto TestConstrained = [this, &Class](const TCHAR* FieldName, const TCHAR* BoundName, EVerseCodeModelSubtypeConstraint Constraint, const TCHAR* ExpectedText, const TCHAR* ReferencedName)
	{
		const TSharedPtr<const FVerseCodeModelField> Field = Class->GetField(FieldName).Pin();
		if (!TestNotNull(FieldName, Field.Get()))
		{
			return;
		}

		TestTrue(FString::Printf(TEXT("%s is a subtype with its constraint"), FieldName),
			Field->GetType() == FVerseCodeModelType::SubtypeOf(FVerseCodeModelType::Named(FVerseCodeModelTestScope::MakeTestVersePath(BoundName)), Constraint));
		TestEqual(FString::Printf(TEXT("%s is shown as spelled"), FieldName), Field->GetType().ToDisplayText(), FString(ExpectedText));
		const TSharedPtr<const FVerseCodeModelReferenceValue> Reference = CastNode<FVerseCodeModelReferenceValue>(Field->GetValue().Pin());
		TestTrue(FString::Printf(TEXT("%s holds a reference to the class"), FieldName),
			ReferencedName == nullptr || (Reference.IsValid() && Reference->GetReferencedVersePath() == FVerseCodeModelTestScope::MakeTestVersePath(ReferencedName)));
	};
	TestConstrained(TEXT("Castable"), TEXT("tt_castable"), EVerseCodeModelSubtypeConstraint::Castable, TEXT("castable_subtype(tt_castable)"), TEXT("tt_castable_sub"));
	TestConstrained(TEXT("Concrete"), TEXT("tt_concrete"), EVerseCodeModelSubtypeConstraint::Concrete, TEXT("concrete_subtype(tt_concrete)"), TEXT("tt_concrete"));
	TestConstrained(TEXT("Both"), TEXT("tt_both"), EVerseCodeModelSubtypeConstraint::CastableConcrete, TEXT("castable_concrete_subtype(tt_both)"), TEXT("tt_both"));
	TestConstrained(TEXT("NoInitCastable"), TEXT("tt_castable"), EVerseCodeModelSubtypeConstraint::Castable, TEXT("castable_subtype(tt_castable)"), nullptr);

	if (const TSharedPtr<const FVerseCodeModelField> Castables = Class->GetField(TEXT("Castables")).Pin(); TestNotNull(TEXT("Castables"), Castables.Get()))
	{
		TestTrue(TEXT("An array of a constrained subtype is supported"), Castables->GetType().IsSupported());
		const TSharedPtr<const FVerseCodeModelArrayValue> Array = CastNode<FVerseCodeModelArrayValue>(Castables->GetValue().Pin());
		TestTrue(TEXT("And holds an array of references"), Array.IsValid() && Array->GetElementNum() == 1 && Array->GetElementValue(0).Pin()->IsA<FVerseCodeModelReferenceValue>());
	}

	if (const TSharedPtr<const FVerseCodeModelField> Holder = Class->GetField(TEXT("Holder")).Pin())
	{
		const TSharedPtr<const FVerseCodeModelArchetypeValue> Archetype = CastNode<FVerseCodeModelArchetypeValue>(Holder->GetValue().Pin());
		const TSharedPtr<const FVerseCodeModelValue> Kind = Archetype.IsValid() ? Archetype->GetElementValueByName(TEXT("Kind")).Pin() : nullptr;
		TestTrue(TEXT("An archetype member of a constrained subtype holds a reference too"), Kind.IsValid() && Kind->IsA<FVerseCodeModelReferenceValue>());
	}

	AddWarning(TEXT("Known gap: supertype(t) and type(a, b) cannot be written in source in this Verse version (unknown identifier), so no test reads them; ExtractType and GetTypeKind give them the same unsupported answer as type."));

	// The constrained spellings are written back as they were: an edit elsewhere does not respell them `subtype(t)`.
	if (const TSharedPtr<FVerseCodeModelField> Count = Class->GetMutableField(TEXT("Count")).Pin())
	{
		CastNode<FVerseCodeModelIntValue>(Count->GetMutableValue().Pin())->SetValue(2);
	}

	FString Source;
	if (Scope.RegenerateSource(*this, TEXT("tt_subject"), Source))
	{
		const FString Stripped = StripWhitespace(Source);
		TestTrue(*FString::Printf(TEXT("The edit is written: %s"), *Source), Stripped.Contains(TEXT("Count<public>:int=2")));
		TestTrue(TEXT("castable_subtype stays as written"), Stripped.Contains(TEXT("Castable<public>:castable_subtype(tt_castable)=tt_castable_sub")));
		TestTrue(TEXT("concrete_subtype stays as written"), Stripped.Contains(TEXT("Concrete<public>:concrete_subtype(tt_concrete)=tt_concrete")));
		TestTrue(TEXT("castable_concrete_subtype stays as written"), Stripped.Contains(TEXT("Both<public>:castable_concrete_subtype(tt_both)=tt_both")));
		TestTrue(TEXT("type stays as written"), Stripped.Contains(TEXT("AnyType<public>:type=tt_sub")));
		TestTrue(TEXT("The regenerated source compiles"), Scope.RecompileWithTexts(Source));
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
