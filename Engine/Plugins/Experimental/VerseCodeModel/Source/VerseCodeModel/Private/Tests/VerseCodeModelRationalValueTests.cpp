// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelSource.h"
#include "Containers/UnrealString.h"
#include "Math/NumericLimits.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelType.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelRationalValueTestsPrivate
{

// A whole number is an integer literal. Any other fraction is a division, which may fail and so is refused as an
// initializer by itself: inside an `or` it is one. See the Spellings test.
const TCHAR* RationalSnippet = TEXT(R"(
	rat_holder<public> := class<concrete>:
	    Q<public>:rational = 1

	rat_subject<public> := class:
	    Three<public>:rational = 3
	    Negative<public>:rational = -3
	    Large<public>:rational = 123456789012
	    Half<public>:rational = 1/2 or 0
	    Reduced<public>:rational = -2/6 or 0
	    Parts<public>:[]rational = array{1/3 or 0, 2}
	    var Mutable<public>:rational = 0
	    Missing<public>:rational
	    Many<public>:[]rational = array{1, 2}
	    Maybe<public>:?rational = option{4}
	    Holder<public>:rat_holder = rat_holder{Q := 2}
	    Plain<public>:rat_holder = rat_holder{}
)");

TSharedPtr<FVerseCodeModelRationalValue> GetRational(const FVerseCodeModelClass& Class, const TCHAR* FieldName)
{
	const TSharedPtr<FVerseCodeModelField> Field = const_cast<FVerseCodeModelClass&>(Class).GetMutableField(FieldName).Pin();
	return Field.IsValid() ? CastNode<FVerseCodeModelRationalValue>(Field->GetMutableValue().Pin()) : nullptr;
}

TSharedPtr<FVerseCodeModelRationalValue> GetNestedRational(const FVerseCodeModelClass& Class, const TCHAR* FieldName, const TCHAR* ElementName)
{
	const TSharedPtr<FVerseCodeModelField> Field = const_cast<FVerseCodeModelClass&>(Class).GetMutableField(FieldName).Pin();
	const TSharedPtr<FVerseCodeModelCompositeValue> Composite = Field.IsValid() ? CastNode<FVerseCodeModelCompositeValue>(Field->GetMutableValue().Pin()) : nullptr;
	return Composite.IsValid() ? CastNode<FVerseCodeModelRationalValue>(Composite->GetMutableElementValueByName(ElementName).Pin()) : nullptr;
}

bool Holds(const TSharedPtr<FVerseCodeModelRationalValue>& Rational, int64 Numerator, int64 Denominator = 1)
{
	return Rational.IsValid() && Rational->GetValue() == FVerseCodeModelRational{ Numerator, Denominator };
}

bool NormalizesTo(int64 Numerator, int64 Denominator, int64 ExpectedNumerator, int64 ExpectedDenominator)
{
	const TOptional<FVerseCodeModelRational> Normalized = FVerseCodeModelRational{ Numerator, Denominator }.GetNormalized();
	return Normalized.IsSet() && *Normalized == FVerseCodeModelRational{ ExpectedNumerator, ExpectedDenominator };
}

} // namespace VerseCodeModelRationalValueTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRationalNormalizeTest, "System.VerseCodeModel.Rational.Normalize", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRationalNormalizeTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelRationalValueTestsPrivate;

	TestTrue(TEXT("2/4 is 1/2"), NormalizesTo(2, 4, 1, 2));
	TestTrue(TEXT("The sign moves to the numerator"), NormalizesTo(1, -2, -1, 2));
	TestTrue(TEXT("Two signs cancel"), NormalizesTo(-3, -6, 1, 2));
	TestTrue(TEXT("A whole number has denominator 1"), NormalizesTo(6, 3, 2, 1));
	TestTrue(TEXT("Zero is 0/1"), NormalizesTo(0, -5, 0, 1));
	TestTrue(TEXT("Lowest terms are left alone"), NormalizesTo(-7, 3, -7, 3));
	TestTrue(TEXT("The lowest int64 is held"), NormalizesTo(MIN_int64, 1, MIN_int64, 1));
	TestTrue(TEXT("And reduces"), NormalizesTo(MIN_int64, 2, MIN_int64 / 2, 1));
	TestTrue(TEXT("The lowest int64 as a denominator reduces"), NormalizesTo(2, MIN_int64, -1, MAX_int64 / 2 + 1));
	TestFalse(TEXT("A zero denominator is no fraction"), FVerseCodeModelRational{ 1, 0 }.GetNormalized().IsSet());
	TestFalse(TEXT("The lowest int64 negated does not fit"), FVerseCodeModelRational{ MIN_int64, -1 }.GetNormalized().IsSet());
	TestFalse(TEXT("Nor does it as a denominator in lowest terms"), FVerseCodeModelRational{ 1, MIN_int64 }.GetNormalized().IsSet());

	const TSharedRef<FVerseCodeModelRationalValue> Half = FVerseCodeModelValue::Make<FVerseCodeModelRationalValue>(FVerseCodeModelRational{ 4, -8 });
	TestTrue(TEXT("A value is normalized when made"), Holds(Half, -1, 2));
	TestTrue(TEXT("Declared as rational"), Half->GetDeclaredType() == FVerseCodeModelType::Rational());
	TestFalse(TEXT("A fraction is no whole number"), Half->IsInteger());
	TestEqual(TEXT("And displays as one"), Half->ToDisplayString(), FString(TEXT("-1/2")));
	TestEqual(TEXT("Spelled as a division inside an or"), Half->ToVerseText().Get(FString()), FString(TEXT("-1/2 or 0")));

	const TSharedRef<FVerseCodeModelRationalValue> Whole = FVerseCodeModelValue::Make<FVerseCodeModelRationalValue>(FVerseCodeModelRational{ -10, 5 });
	TestTrue(TEXT("A whole number"), Whole->IsInteger());
	TestEqual(TEXT("Displays as an integer"), Whole->ToDisplayString(), FString(TEXT("-2")));
	TestEqual(TEXT("Which is its Verse text"), Whole->ToVerseText().Get(FString()), FString(TEXT("-2")));
	TestTrue(TEXT("Equal to the same fraction made another way"), Whole->Equals(*FVerseCodeModelValue::Make<FVerseCodeModelRationalValue>(FVerseCodeModelRational{ 2, -1 })));
	TestFalse(TEXT("And to no int"), Whole->Equals(*FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(-2))));

	const TSharedRef<FVerseCodeModelRationalValue> Malformed = FVerseCodeModelValue::Make<FVerseCodeModelRationalValue>(FVerseCodeModelRational{ 3, 0 });
	TestTrue(TEXT("A zero denominator is held as given"), Holds(Malformed, 3, 0));
	TestFalse(TEXT("With no Verse text"), Malformed->ToVerseText().IsSet());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRationalReadTest, "System.VerseCodeModel.Rational.Read", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRationalReadTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelRationalValueTestsPrivate;

	TestEqual(TEXT("rational displays as rational"), FVerseCodeModelType::Rational().ToDisplayText(), FString(TEXT("rational")));
	TestTrue(TEXT("A rational is supported"), FVerseCodeModelType::Rational().IsSupported());
	TestTrue(TEXT("And is not an int"), FVerseCodeModelType::Rational() != FVerseCodeModelType::Int());

	const FVerseCodeModelTestScope Scope(RationalSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("rat_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelRationalValue> Three = GetRational(*Class, TEXT("Three")); TestNotNull(TEXT("Three holds a rational"), Three.Get()))
	{
		TestTrue(TEXT("Of 3/1"), Holds(Three, 3));
		TestTrue(TEXT("Declared as rational"), Three->GetDeclaredType() == FVerseCodeModelType::Rational());
		TestTrue(TEXT("Which is the field's type"), Class->GetField(TEXT("Three")).Pin()->GetType() == FVerseCodeModelType::Rational());
		TestFalse(TEXT("Not modified by being read"), Three->IsModified());
	}

	TestTrue(TEXT("A negative literal"), Holds(GetRational(*Class, TEXT("Negative")), -3));
	TestTrue(TEXT("A large literal"), Holds(GetRational(*Class, TEXT("Large")), 123456789012));
	TestTrue(TEXT("A fraction, spelled as a division inside an or"), Holds(GetRational(*Class, TEXT("Half")), 1, 2));
	TestTrue(TEXT("A fraction is read in lowest terms, its sign on the numerator"), Holds(GetRational(*Class, TEXT("Reduced")), -1, 3));
	TestTrue(TEXT("A fraction inside an array"), Holds(GetNestedRational(*Class, TEXT("Parts"), TEXT("0")), 1, 3));
	TestTrue(TEXT("Beside a whole number"), Holds(GetNestedRational(*Class, TEXT("Parts"), TEXT("1")), 2));
	TestTrue(TEXT("A var field"), Holds(GetRational(*Class, TEXT("Mutable")), 0));
	if (const TSharedPtr<FVerseCodeModelRationalValue> Missing = GetRational(*Class, TEXT("Missing")); TestNotNull(TEXT("A field with no initializer holds a rational"), Missing.Get()))
	{
		TestTrue(TEXT("Of zero, declared as rational"), Holds(Missing, 0) && Missing->GetDeclaredType() == FVerseCodeModelType::Rational());
	}

	if (const TSharedPtr<FVerseCodeModelRationalValue> Element = GetNestedRational(*Class, TEXT("Many"), TEXT("1")); TestNotNull(TEXT("An array of rationals"), Element.Get()))
	{
		TestTrue(TEXT("Holds rationals declared as rational"), Holds(Element, 2) && Element->GetDeclaredType() == FVerseCodeModelType::Rational());
		TestTrue(TEXT("Declared as []rational"), Class->GetField(TEXT("Many")).Pin()->GetType() == FVerseCodeModelType::ArrayOf(FVerseCodeModelType::Rational()));
	}

	TestTrue(TEXT("Inside an option"), Holds(GetNestedRational(*Class, TEXT("Maybe"), TEXT("Value")), 4));
	TestTrue(TEXT("An archetype member"), Holds(GetNestedRational(*Class, TEXT("Holder"), TEXT("Q")), 2));
	TestTrue(TEXT("An archetype member left to its default"), Holds(GetNestedRational(*Class, TEXT("Plain"), TEXT("Q")), 1));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRationalRoundTripTest, "System.VerseCodeModel.Rational.RoundTrip", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRationalRoundTripTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelRationalValueTestsPrivate;

	const FVerseCodeModelTestScope Scope(RationalSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath SubjectPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rat_subject"));
	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("rat_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	FString Unedited;
	if (Scope.RegenerateSource(*this, TEXT("rat_subject"), Unedited))
	{
		// The compiler's printer puts a negated numerator in parentheses, edited or not: a file printed whole has `-2/6` come back as `(-2)/6`.
		TestEqual(TEXT("With no edit the source is written back as it was, up to the printer's parentheses"), StripWhitespace(Unedited).Replace(TEXT("=(-2)/6or0"), TEXT("=-2/6or0")), StripWhitespace(CodeModel.Source().GetSourceText(Class->GetVersePath())));
	}

	const TSharedPtr<FVerseCodeModelRationalValue> Three = GetRational(*Class, TEXT("Three"));
	const TSharedPtr<FVerseCodeModelRationalValue> Negative = GetRational(*Class, TEXT("Negative"));
	const TSharedPtr<FVerseCodeModelRationalValue> Mutable = GetRational(*Class, TEXT("Mutable"));
	const TSharedPtr<FVerseCodeModelRationalValue> Missing = GetRational(*Class, TEXT("Missing"));
	const TSharedPtr<FVerseCodeModelRationalValue> Held = GetNestedRational(*Class, TEXT("Maybe"), TEXT("Value"));
	const TSharedPtr<FVerseCodeModelRationalValue> Member = GetNestedRational(*Class, TEXT("Holder"), TEXT("Q"));
	if (!TestTrue(TEXT("Every rational resolved"), Three.IsValid() && Negative.IsValid() && Mutable.IsValid() && Missing.IsValid() && Held.IsValid() && Member.IsValid()))
	{
		return false;
	}

	TestTrue(TEXT("A whole number is set"), Three->SetValue({ 7, 1 }).bOk);
	TestTrue(TEXT("A whole number given as a fraction is set"), Negative->SetValue({ 10, 2 }).bOk);
	TestTrue(TEXT("And held in lowest terms"), Holds(Negative, 5));
	Mutable->SetValue({ -2, 1 });
	Missing->SetValue({ 9, 1 });
	Held->SetValue({ 40, 1 });
	Member->SetValue({ 20, 1 });

	const TSharedPtr<FVerseCodeModelField> ManyField = Class->GetMutableField(TEXT("Many")).Pin();
	const TSharedPtr<FVerseCodeModelArrayValue> Many = ManyField.IsValid() ? CastNode<FVerseCodeModelArrayValue>(ManyField->GetMutableValue().Pin()) : nullptr;
	if (TestNotNull(TEXT("Many"), Many.Get()))
	{
		const TSharedPtr<FVerseCodeModelRationalValue> Added = CastNode<FVerseCodeModelRationalValue>(Many->AddElement().Pin());
		if (TestTrue(TEXT("An added element is a rational"), Added.IsValid() && Added->GetDeclaredType() == FVerseCodeModelType::Rational()))
		{
			Added->SetValue({ 3, 1 });
		}
	}

	FString Source;
	if (!Scope.RegenerateSource(*this, TEXT("rat_subject"), Source))
	{
		return false;
	}

	const FString Stripped = StripWhitespace(Source);
	TestTrue(*FString::Printf(TEXT("An edit is written as an integer literal: %s"), *Source), Stripped.Contains(TEXT("Three<public>:rational=7")));
	TestTrue(TEXT("A sign removed"), Stripped.Contains(TEXT("Negative<public>:rational=5")));
	TestTrue(TEXT("A sign added on a var field"), Stripped.Contains(TEXT("varMutable<public>:rational=-2")));
	TestTrue(TEXT("A field with no initializer is given one"), Stripped.Contains(TEXT("Missing<public>:rational=9")));
	TestTrue(TEXT("Inside an option"), Stripped.Contains(TEXT("Maybe<public>:?rational=option{40}")));
	TestTrue(TEXT("An archetype member"), Stripped.Contains(TEXT("Holder<public>:rat_holder=rat_holder{Q:=20}")));
	TestTrue(TEXT("An array element added"), Stripped.Contains(TEXT("Many<public>:[]rational=array{1,2,3}")));

	if (!TestTrue(TEXT("The regenerated source compiles"), Scope.RecompileWithTexts(Source)))
	{
		return false;
	}

	TestFalse(TEXT("Nothing is left to write"), Class->IsModified());
	TestTrue(TEXT("Three reads back"), Holds(GetRational(*Class, TEXT("Three")), 7));
	TestTrue(TEXT("Mutable reads back"), Holds(GetRational(*Class, TEXT("Mutable")), -2));
	TestTrue(TEXT("Missing reads back"), Holds(GetRational(*Class, TEXT("Missing")), 9));

	const TOptional<FVerseCodeModelType> Parsed = CodeModel.Text().ParseType(TEXT("[]rational"), SubjectPath);
	TestTrue(TEXT("[]rational parses"), Parsed.IsSet() && *Parsed == FVerseCodeModelType::ArrayOf(FVerseCodeModelType::Rational()));
	const TSharedPtr<FVerseCodeModelRationalValue> Unauthored = CastNode<FVerseCodeModelRationalValue>(CodeModel.MakeUnauthoredValue(FVerseCodeModelType::Rational()));
	TestTrue(TEXT("An unauthored rational is 0/1, declared as rational"), Holds(Unauthored, 0) && Unauthored->GetDeclaredType() == FVerseCodeModelType::Rational());

	if (const TSharedPtr<FVerseCodeModelField> MissingField = Class->GetMutableField(TEXT("Missing")).Pin())
	{
		TestTrue(TEXT("Retyped to int and back"), MissingField->ChangeType(CodeModel.MakeUnauthoredValue(FVerseCodeModelType::Int()).ToSharedRef()) && MissingField->ChangeType(CodeModel.MakeUnauthoredValue(FVerseCodeModelType::Rational()).ToSharedRef()));
		TestTrue(TEXT("Declared as rational again"), MissingField->GetType() == FVerseCodeModelType::Rational());
	}

	const TSharedPtr<FVerseCodeModelField> Extra = Class->ImportFieldVerseText(TEXT("Extra<public>:rational = -12")).Pin();
	if (TestNotNull(TEXT("A rational field imports"), Extra.Get()))
	{
		const TSharedPtr<FVerseCodeModelRationalValue> Rational = Extra.IsValid() ? CastNode<FVerseCodeModelRationalValue>(Extra->GetMutableValue().Pin()) : nullptr;
		TestTrue(TEXT("Holding -12/1, declared as rational"), Holds(Rational, -12) && Rational->GetDeclaredType() == FVerseCodeModelType::Rational());
	}

	FString Retyped;
	if (Scope.RegenerateSource(*this, TEXT("rat_subject"), Retyped))
	{
		TestTrue(*FString::Printf(TEXT("The imported field is written as a rational: %s"), *Retyped), StripWhitespace(Retyped).Contains(TEXT("Extra<public>:rational=-12")));
		TestTrue(TEXT("The retyped field writes its type"), StripWhitespace(Retyped).Contains(TEXT("Missing<public>:rational=0")));
		TestTrue(TEXT("And compiles"), Scope.RecompileWithTexts(Retyped));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRationalFractionTest, "System.VerseCodeModel.Rational.Fraction", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRationalFractionTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelRationalValueTestsPrivate;

	const FVerseCodeModelTestScope Scope(RationalSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const UE::Core::FVersePath SubjectPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rat_subject"));
	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("rat_subject"));
	const TSharedPtr<FVerseCodeModelRationalValue> Three = Class.IsValid() ? GetRational(*Class, TEXT("Three")) : nullptr;
	if (!TestNotNull(TEXT("Three"), Three.Get()))
	{
		return false;
	}

	TestFalse(TEXT("A zero denominator is refused"), Three->SetValue({ 1, 0 }).bOk);
	TestTrue(TEXT("And the value is left as it was"), Holds(Three, 3));
	TestFalse(TEXT("Not modified by a refusal"), Three->IsModified());

	TestTrue(TEXT("The same value given as a fraction is no change"), Three->SetValue({ 6, 2 }).bOk);
	TestFalse(TEXT("So nothing is modified"), Three->IsModified());

	TestTrue(TEXT("A fraction is held"), Three->SetValue({ 2, 4 }).bOk);
	TestTrue(TEXT("In lowest terms"), Holds(Three, 1, 2));
	TestTrue(TEXT("And is an edit"), Three->IsModified());

	const TSharedPtr<FVerseCodeModelRationalValue> Half = GetRational(*Class, TEXT("Half"));
	const TSharedPtr<FVerseCodeModelRationalValue> Mutable = GetRational(*Class, TEXT("Mutable"));
	const TSharedPtr<FVerseCodeModelRationalValue> Part = GetNestedRational(*Class, TEXT("Parts"), TEXT("1"));
	if (!TestTrue(TEXT("The other rationals resolved"), Half.IsValid() && Mutable.IsValid() && Part.IsValid()))
	{
		return false;
	}

	Half->SetValue({ 3, 1 });
	Mutable->SetValue({ -3, 4 });
	Part->SetValue({ 5, 7 });

	FString Source;
	if (!Scope.RegenerateSource(*this, TEXT("rat_subject"), Source))
	{
		return false;
	}

	const FString Stripped = StripWhitespace(Source);
	TestTrue(*FString::Printf(TEXT("An integer literal becomes a division inside an or: %s"), *Source), Stripped.Contains(TEXT("Three<public>:rational=1/2or0")));
	TestTrue(TEXT("A division becomes an integer literal"), Stripped.Contains(TEXT("Half<public>:rational=3")) && !Stripped.Contains(TEXT("Half<public>:rational=3or")));
	TestTrue(TEXT("A fraction left alone keeps its terms, in the printer's parentheses when the file is printed whole"), Stripped.Replace(TEXT("=(-2)/6or0"), TEXT("=-2/6or0")).Contains(TEXT("Reduced<public>:rational=-2/6or0")));
	TestTrue(TEXT("An array element becomes a fraction"), Stripped.Contains(TEXT("Parts<public>:[]rational=array{1/3or0,5/7or0}")));

	if (!TestTrue(TEXT("The regenerated source compiles"), Scope.RecompileWithTexts(Source)))
	{
		return false;
	}

	TestFalse(TEXT("Nothing is left to write"), Class->IsModified());
	TestTrue(TEXT("The fraction reads back"), Holds(GetRational(*Class, TEXT("Three")), 1, 2));
	TestTrue(TEXT("The whole number reads back"), Holds(GetRational(*Class, TEXT("Half")), 3));
	TestTrue(TEXT("A negative fraction reads back"), Holds(GetRational(*Class, TEXT("Mutable")), -3, 4));
	TestTrue(TEXT("The array element reads back"), Holds(GetNestedRational(*Class, TEXT("Parts"), TEXT("1")), 5, 7));

	const TSharedPtr<FVerseCodeModelField> Extra = Class->ImportFieldVerseText(TEXT("Extra<public>:rational = 4/6 or 0")).Pin();
	if (TestNotNull(TEXT("A fraction field imports"), Extra.Get()))
	{
		TestTrue(TEXT("Holding 2/3"), Extra.IsValid() && Holds(CastNode<FVerseCodeModelRationalValue>(Extra->GetMutableValue().Pin()), 2, 3));
	}

	const TSharedPtr<FVerseCodeModelRationalValue> Reread = GetRational(*Class, TEXT("Three"));
	if (TestNotNull(TEXT("Three, after the build"), Reread.Get()))
	{
		TestTrue(TEXT("A bare division typed for a value is taken"), Reread->ImportVerseText(TEXT("-8/2")).bOk);
		TestTrue(TEXT("As the whole number it is"), Holds(Reread, -4));
	}

	FString Final;
	if (Scope.RegenerateSource(*this, TEXT("rat_subject"), Final))
	{
		TestTrue(*FString::Printf(TEXT("A division becomes a negative integer literal: %s"), *Final), StripWhitespace(Final).Contains(TEXT("Three<public>:rational=-4")));
		TestTrue(TEXT("The imported fraction is written in lowest terms"), StripWhitespace(Final).Contains(TEXT("Extra<public>:rational=2/3or0")));
		TestTrue(TEXT("And compiles"), Scope.RecompileWithTexts(Final));
	}

	return true;
}

// What the compiler takes as a rational's initializer, which is what the reader and the writer are built on.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRationalSpellingsTest, "System.VerseCodeModel.Rational.Spellings", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRationalSpellingsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const auto Compiles = [](const TCHAR* Initializer)
	{
		const FVerseCodeModelTestScope Scope(FString::Printf(TEXT("\n\trat_spelling<public> := class:\n\t    Value<public>:rational = %s\n"), Initializer));
		return Scope.IsValid();
	};

	TestTrue(TEXT("An integer literal"), Compiles(TEXT("3")));
	TestTrue(TEXT("A division inside an or"), Compiles(TEXT("2/3 or 0")));
	TestTrue(TEXT("A negative division inside an or"), Compiles(TEXT("-2/3 or 0")));
	TestFalse(TEXT("A bare division may fail, so it is no initializer"), Compiles(TEXT("2/3")));
	TestFalse(TEXT("Nor is it in parentheses"), Compiles(TEXT("(2/3)")));
	TestFalse(TEXT("A float is another type"), Compiles(TEXT("1.5")));

	return true;
}

#endif // WITH_AUTOMATION_TESTS
