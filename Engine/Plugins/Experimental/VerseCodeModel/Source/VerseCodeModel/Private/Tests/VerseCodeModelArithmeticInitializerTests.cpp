// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// Arithmetic and `or` as initializers: read with their operator and operands, edited operand by operand. A rational's
// division inside an `or` keeps its reading as a fraction.

namespace UE::VerseCodeModel::ArithmeticInitializerTests
{

using UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;
using UE::VerseCodeModel::Tests::StripWhitespace;

static const TCHAR* const ArithmeticSnippet = TEXT(R"(
	ai_limit<public>:float = 3.5

	ai_numerator<public>:int = 2

	ai_subject<public> := class:
	    Scaled<public>:float = 0.01 * (ai_limit / 180.0)
	    Negated<public>:float = -ai_limit
	    Computed<public>:int = 1 + 2
	    Fallback<public>:int = option{1}? or 0
	    Ratio<public>:rational = ai_numerator / 3 or 0
	    Fraction<public>:rational = 2 / 3 or 0
)");

static FVerseCodeModelTestScope MakeScope()
{
	return FVerseCodeModelTestScope::MakeWithNativePaths(ArithmeticSnippet, { TEXT("/Verse.org/Verse") });
}

static TSharedPtr<FVerseCodeModelOperatorExpr> FindOperator(FAutomationTestBase& Test, FVerseCodeModelClass& Class, const TCHAR* FieldName)
{
	const TSharedPtr<FVerseCodeModelExpressionValue> Value = ResolveMutableValueAs<FVerseCodeModelExpressionValue>(Class.GetMutableField(FieldName));
	const TSharedPtr<FVerseCodeModelOperatorExpr> Operator = Value.IsValid() ? CastNode<FVerseCodeModelOperatorExpr>(Value->GetMutableExpression().Pin()) : nullptr;
	Test.TestNotNull(*FString::Printf(TEXT("'%s' holds an operator"), FieldName), Operator.Get());
	return Operator;
}

} // namespace UE::VerseCodeModel::ArithmeticInitializerTests

/** Each operator with its operands; `1 + 2` unfolded; a rational's `N/D or X` still a fraction. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelArithmeticInitializerReadTest, "System.VerseCodeModel.ArithmeticInitializer.Read", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelArithmeticInitializerReadTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::ArithmeticInitializerTests;

	const FVerseCodeModelTestScope Scope = MakeScope();
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("ai_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelOperatorExpr> Scaled = FindOperator(*this, *Class, TEXT("Scaled")))
	{
		TestEqual(TEXT("A product"), Scaled->GetOperator(), FString(TEXT("*")));
		const TArray<TWeakPtr<const FVerseCodeModelExpr>> Operands = Scaled->GetOperands();
		const TSharedPtr<const FVerseCodeModelOperatorExpr> Quotient = Operands.Num() == 2 ? CastNode<FVerseCodeModelOperatorExpr>(Operands[1].Pin()) : nullptr;
		TestTrue(TEXT("Whose second operand is a quotient"), Quotient.IsValid() && Quotient->GetOperator() == TEXT("/"));
		const TSharedPtr<const FVerseCodeModelIdentifierExpr> Constant = Quotient.IsValid() ? CastNode<FVerseCodeModelIdentifierExpr>(Quotient->GetOperands()[0].Pin()) : nullptr;
		TestTrue(TEXT("Of the constant"), Constant.IsValid() && Constant->GetReferentKind() == EVerseCodeModelReferentKind::Data);
	}

	if (const TSharedPtr<FVerseCodeModelOperatorExpr> Negated = FindOperator(*this, *Class, TEXT("Negated")))
	{
		TestEqual(TEXT("A negation"), Negated->GetOperator(), FString(TEXT("-")));
		TestEqual(TEXT("Of one operand"), Negated->GetOperands().Num(), 1);
	}

	if (const TSharedPtr<FVerseCodeModelOperatorExpr> Computed = FindOperator(*this, *Class, TEXT("Computed")))
	{
		TestEqual(TEXT("1 + 2 is a sum, not folded"), Computed->GetOperator(), FString(TEXT("+")));
		TestEqual(TEXT("Of two operands"), Computed->GetOperands().Num(), 2);
	}

	if (const TSharedPtr<FVerseCodeModelOperatorExpr> Fallback = FindOperator(*this, *Class, TEXT("Fallback")))
	{
		TestEqual(TEXT("An or"), Fallback->GetOperator(), FString(TEXT("or")));
		TestEqual(TEXT("Of its two sides"), Fallback->GetOperands().Num(), 2);
	}

	if (const TSharedPtr<FVerseCodeModelOperatorExpr> Ratio = FindOperator(*this, *Class, TEXT("Ratio")))
	{
		TestEqual(TEXT("A rational's division of a constant is an or, not a fraction"), Ratio->GetOperator(), FString(TEXT("or")));
	}

	const TSharedPtr<const FVerseCodeModelRationalValue> Fraction = CastNode<FVerseCodeModelRationalValue>(Class->GetField(TEXT("Fraction")).Pin()->GetValue().Pin());
	TestTrue(TEXT("2 / 3 or 0 is still the rational 2/3"), Fraction.IsValid() && Fraction->GetValue() == (FVerseCodeModelRational{ 2, 3 }));

	return true;
}

/** An operand edited: the operator around it is written back with it, compiled, read back. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelArithmeticInitializerEditTest, "System.VerseCodeModel.ArithmeticInitializer.EditOperand", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelArithmeticInitializerEditTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::ArithmeticInitializerTests;

	const FVerseCodeModelTestScope Scope = MakeScope();
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("ai_subject"));
	const TSharedPtr<FVerseCodeModelOperatorExpr> Computed = Class.IsValid() ? FindOperator(*this, *Class, TEXT("Computed")) : nullptr;
	const TSharedPtr<FVerseCodeModelLiteralExpr> Right = Computed.IsValid() ? CastNode<FVerseCodeModelLiteralExpr>(Computed->GetMutableOperand(1).Pin()) : nullptr;
	const TSharedPtr<FVerseCodeModelIntValue> Two = Right.IsValid() ? CastNode<FVerseCodeModelIntValue>(Right->GetMutableValue().Pin()) : nullptr;
	const TSharedPtr<FVerseCodeModelOperatorExpr> Scaled = Class.IsValid() ? FindOperator(*this, *Class, TEXT("Scaled")) : nullptr;
	if (!TestNotNull(TEXT("1 + 2's right operand is an int"), Two.Get()) || !Scaled.IsValid())
	{
		return false;
	}

	TestTrue(TEXT("The operand is set"), Two->SetValue(5).bOk);
	TestTrue(TEXT("The operator is changed"), Scaled->SetOperator(TEXT("+")));

	FString Source;
	if (!Scope.RegenerateSource(*this, TEXT("ai_subject"), Source))
	{
		return false;
	}

	TestTrue(TEXT("The source spells the operand"), StripWhitespace(Source).Contains(TEXT("Computed<public>:int=1+5")));
	TestTrue(TEXT("And the operator"), StripWhitespace(Source).Contains(TEXT("Scaled<public>:float=0.01+(ai_limit/180.0)")));
	TestTrue(TEXT("And leaves the fraction as it was"), StripWhitespace(Source).Contains(TEXT("Fraction<public>:rational=2/3or0")));
	if (TestTrue(TEXT("The regenerated source compiles"), Scope.RecompileWithTexts(Source)))
	{
		const TSharedPtr<FVerseCodeModelExpressionValue> Reread = ResolveMutableValueAs<FVerseCodeModelExpressionValue>(Class->GetMutableField(TEXT("Computed")));
		TestTrue(TEXT("Read back as edited"), Reread.IsValid() && StripWhitespace(Reread->ToDisplayString()) == TEXT("1+5"));
		TestFalse(TEXT("Nothing is left to write"), Class->IsModified());
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
