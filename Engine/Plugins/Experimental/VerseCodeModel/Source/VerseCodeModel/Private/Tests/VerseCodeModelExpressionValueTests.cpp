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

// FVerseCodeModelExpressionValue: an initializer the catalog has no value for, held as the expression tree it spells.

namespace UE::VerseCodeModel::ExpressionValueTests
{

using UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;
using UE::VerseCodeModel::Tests::StripWhitespace;

static const TCHAR* const ExpressionSnippet = TEXT(R"(
	ev_limit<public>:float = 3.5

	ev_other_limit<public>:float = 7.0

	ev_subject<public> := class:
	    Limit<public>:float = ev_limit
	    Count<public>:int = Abs(-4)
	    Scaled<public>:float = 0.01 * (ev_limit / 180.0)
	    Limits<public>:[]float = array{1.0, ev_limit}
	    Plain<public>:int = 1
)");

static FVerseCodeModelTestScope MakeScope()
{
	return FVerseCodeModelTestScope::MakeWithNativePaths(ExpressionSnippet, { TEXT("/Verse.org/Verse") });
}

static TSharedPtr<FVerseCodeModelExpressionValue> FindExpressionValue(FAutomationTestBase& Test, FVerseCodeModelClass& Class, const TCHAR* FieldName)
{
	const TSharedPtr<FVerseCodeModelExpressionValue> Value = ResolveMutableValueAs<FVerseCodeModelExpressionValue>(Class.GetMutableField(FieldName));
	Test.TestNotNull(*FString::Printf(TEXT("'%s' holds an expression value"), FieldName), Value.Get());
	return Value;
}

static bool Spells(const FString& Source, const FString& Text)
{
	return StripWhitespace(Source).Contains(StripWhitespace(Text), ESearchCase::CaseSensitive);
}

/** Regenerates the subject, checks it spells Expected, compiles it, and checks the class comes back unmodified. */
static void TestRoundTrip(FAutomationTestBase& Test, const FVerseCodeModelTestScope& Scope, FVerseCodeModelClass& Class, const FString& Context, const FString& Expected)
{
	FString Source;
	if (!Scope.RegenerateSource(Test, TEXT("ev_subject"), Source))
	{
		return;
	}

	Test.TestTrue(*FString::Printf(TEXT("%s: the source spells '%s'"), *Context, *Expected), Spells(Source, Expected));
	if (Test.TestTrue(*FString::Printf(TEXT("%s: the regenerated source compiles"), *Context), Scope.RecompileWithTexts(Source)))
	{
		Test.TestTrue(*FString::Printf(TEXT("%s: the handle survives the build"), *Context), Scope.GetCodeModel().FindClass(Class.GetVersePath()).Pin().Get() == &Class);
		Test.TestFalse(*FString::Printf(TEXT("%s: nothing is left to write"), *Context), Class.IsModified());
	}
}

} // namespace UE::VerseCodeModel::ExpressionValueTests

/** A named constant, a call and arithmetic read with the structure a body's expressions have, and their text. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelExpressionValueReadTest, "System.VerseCodeModel.ExpressionValue.Read", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelExpressionValueReadTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::ExpressionValueTests;

	const FVerseCodeModelTestScope Scope = MakeScope();
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("ev_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelExpressionValue> Limit = FindExpressionValue(*this, *Class, TEXT("Limit")))
	{
		const TSharedPtr<const FVerseCodeModelIdentifierExpr> Identifier = CastNode<FVerseCodeModelIdentifierExpr>(Limit->GetExpression().Pin());
		if (TestNotNull(TEXT("A named constant is an identifier"), Identifier.Get()))
		{
			TestEqual(TEXT("Naming the constant"), Identifier->GetName(), FName(TEXT("ev_limit")));
			TestTrue(TEXT("A data definition"), Identifier->GetReferentKind() == EVerseCodeModelReferentKind::Data);
			TestEqual(TEXT("At its Verse path"), Identifier->GetReferentVersePath(), FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ev_limit")));
		}
		TestEqual(TEXT("Shown as the source spells it"), Limit->ToDisplayString(), FString(TEXT("ev_limit")));
		TestTrue(TEXT("Declared as the field"), Limit->GetDeclaredType() == FVerseCodeModelType::Float());
		TestEqual(TEXT("Exported as the source spells it"), Limit->ExportVerseText().Get(FString()), FString(TEXT("ev_limit")));
		TestFalse(TEXT("Unmodified"), Limit->IsModified());
	}

	if (const TSharedPtr<FVerseCodeModelExpressionValue> Count = FindExpressionValue(*this, *Class, TEXT("Count")))
	{
		const TSharedPtr<const FVerseCodeModelInvocationExpr> Call = CastNode<FVerseCodeModelInvocationExpr>(Count->GetExpression().Pin());
		if (TestNotNull(TEXT("A call is an invocation"), Call.Get()))
		{
			TestEqual(TEXT("Of the function"), GetVersePathLeaf(Call->GetCalleeVersePath()), FString(TEXT("Abs")));
			TestEqual(TEXT("With one argument"), Call->GetArguments().Num(), 1);
		}
		TestEqual(TEXT("Shown as the source spells it"), Count->ToDisplayString(), FString(TEXT("Abs(-4)")));
	}

	if (const TSharedPtr<FVerseCodeModelExpressionValue> Scaled = FindExpressionValue(*this, *Class, TEXT("Scaled")))
	{
		const TSharedPtr<const FVerseCodeModelOperatorExpr> Operator = CastNode<FVerseCodeModelOperatorExpr>(Scaled->GetExpression().Pin());
		if (TestNotNull(TEXT("Arithmetic is an operator"), Operator.Get()))
		{
			TestEqual(TEXT("A product"), Operator->GetOperator(), FString(TEXT("*")));
			TestEqual(TEXT("Of two operands"), Operator->GetOperands().Num(), 2);
		}
		TestEqual(TEXT("Shown as the source spells it"), Scaled->ToDisplayString(), FString(TEXT("0.01 * (ev_limit / 180.0)")));
	}

	if (const TSharedPtr<FVerseCodeModelArrayValue> Limits = ResolveMutableValueAs<FVerseCodeModelArrayValue>(Class->GetMutableField(TEXT("Limits"))))
	{
		TestTrue(TEXT("An array of a float and a constant is an array"), Limits->GetElementNum() == 2);
		TestTrue(TEXT("Its literal element is a float"), Limits->GetElementValue(0).Pin()->IsA<FVerseCodeModelFloatValue>());
		TestTrue(TEXT("Its constant is an expression"), Limits->GetElementValue(1).Pin()->IsA<FVerseCodeModelExpressionValue>());
	}

	// Covered values read as before.
	TestTrue(TEXT("A literal is still an int"), Class->GetField(TEXT("Plain")).Pin()->GetValue().Pin()->IsA<FVerseCodeModelIntValue>());

	// The expression is under the value in the node tree, as a literal's value is under the literal.
	const TSharedPtr<FVerseCodeModelExpressionValue> Count = FindExpressionValue(*this, *Class, TEXT("Count"));
	if (Count.IsValid())
	{
		const TOptional<FVerseCodeModelNodePath> Path = Count->GetMutableExpression().Pin()->GetNodePath();
		TestTrue(TEXT("The call has a node path"), Path.IsSet());
		if (Path.IsSet())
		{
			TestEqual(TEXT("Through the field, its value implied"), Path->ToString(), FString(TEXT("Count")));
			TestTrue(TEXT("Which finds it again"), Class->FindDescendant(*Path) == Count->GetExpression().Pin().Get());
		}
	}

	return true;
}

/** Edits through the tree's own mutators: validated by the value, written back, compiled, read back. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelExpressionValueEditTest, "System.VerseCodeModel.ExpressionValue.Edit", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelExpressionValueEditTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::ExpressionValueTests;

	// A literal argument, set through its own value.
	{
		const FVerseCodeModelTestScope Scope = MakeScope();
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("ev_subject"));
		const TSharedPtr<FVerseCodeModelExpressionValue> Count = Class.IsValid() ? FindExpressionValue(*this, *Class, TEXT("Count")) : nullptr;
		const TSharedPtr<FVerseCodeModelInvocationExpr> Call = Count.IsValid() ? CastNode<FVerseCodeModelInvocationExpr>(Count->GetMutableExpression().Pin()) : nullptr;
		const TSharedPtr<FVerseCodeModelLiteralExpr> Argument = Call.IsValid() ? CastNode<FVerseCodeModelLiteralExpr>(Call->GetMutableArgument(0).Pin()) : nullptr;
		const TSharedPtr<FVerseCodeModelIntValue> Int = Argument.IsValid() ? CastNode<FVerseCodeModelIntValue>(Argument->GetMutableValue().Pin()) : nullptr;
		if (!TestNotNull(TEXT("Abs's argument is an int literal"), Int.Get()))
		{
			return false;
		}

		TestTrue(TEXT("The argument is set"), Int->SetValue(-9).bOk);
		TestTrue(TEXT("The value reports modified"), Count->IsModified());
		TestEqual(TEXT("And shows the edit"), Count->ToDisplayString(), FString(TEXT("Abs(-9)")));
		TestRoundTrip(*this, Scope, *Class, TEXT("A literal argument set"), TEXT("Count<public>:int=Abs(-9)"));
		const TSharedPtr<FVerseCodeModelExpressionValue> Reread = FindExpressionValue(*this, *Class, TEXT("Count"));
		TestTrue(TEXT("Read back as the edit"), Reread.IsValid() && Reread->ToDisplayString() == TEXT("Abs(-9)"));
	}

	// A whole expression replaced, then a replacement that is no initializer refused.
	{
		const FVerseCodeModelTestScope Scope = MakeScope();
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("ev_subject"));
		const TSharedPtr<FVerseCodeModelExpressionValue> Limit = Class.IsValid() ? FindExpressionValue(*this, *Class, TEXT("Limit")) : nullptr;
		if (!Limit.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelExpr> Statement = FVerseCodeModelExpr::ParseExprText(TEXT("X := 1.0"));
		TestTrue(TEXT("A definition parses"), Statement.IsValid());
		TestFalse(TEXT("But is no initializer"), Statement.IsValid() && Limit->CanSetExpression(*Statement).bOk);
		const TSharedPtr<FVerseCodeModelExpressionValue> Count = FindExpressionValue(*this, *Class, TEXT("Count"));
		TestFalse(TEXT("Nor is a tree another value holds"), Count.IsValid() && Limit->SetExpression(Count->GetMutableExpression().Pin().ToSharedRef()).bOk);
		TestFalse(TEXT("Nor is empty text an initializer"), FVerseCodeModelExpressionValue::CheckInitializerText(TEXT(" ")).bOk);
		TestFalse(TEXT("Nor two statements"), FVerseCodeModelExpressionValue::CheckInitializerText(TEXT("1.0\n2.0")).bOk);
		TestFalse(TEXT("Nothing changed"), Limit->IsModified());

		const TSharedPtr<FVerseCodeModelExpr> Other = FVerseCodeModelExpr::ParseExprText(TEXT("ev_other_limit * 2.0"));
		if (TestNotNull(TEXT("The replacement parses"), Other.Get()))
		{
			TestTrue(TEXT("It is taken"), Limit->SetExpression(Other.ToSharedRef()).bOk);
			TestTrue(TEXT("The value reports modified"), Limit->IsModified());
			TestEqual(TEXT("Exported as the edit"), Limit->ExportVerseText().Get(FString()), FString(TEXT("ev_other_limit * 2.0")));
			TestRoundTrip(*this, Scope, *Class, TEXT("The whole expression replaced"), TEXT("Limit<public>:float=ev_other_limit*2.0"));
		}
	}

	// A tree edit the value refuses is reverted: a call's callee replaced by `return`, which makes the whole a statement.

	{
		const FVerseCodeModelTestScope Scope = MakeScope();
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("ev_subject"));
		const TSharedPtr<FVerseCodeModelExpressionValue> Count = Class.IsValid() ? FindExpressionValue(*this, *Class, TEXT("Count")) : nullptr;
		const TSharedPtr<FVerseCodeModelInvocationExpr> Call = Count.IsValid() ? CastNode<FVerseCodeModelInvocationExpr>(Count->GetMutableExpression().Pin()) : nullptr;
		const TSharedPtr<FVerseCodeModelExpr> Return = FVerseCodeModelExpr::ParseExprText(TEXT("return"));
		if (!TestNotNull(TEXT("The call"), Call.Get()) || !TestNotNull(TEXT("A return parses"), Return.Get()))
		{
			return false;
		}

		TestFalse(TEXT("A callee that leaves no initializer is refused"), Call->SetCallee(Return.ToSharedRef()));
		TestEqual(TEXT("And reverted"), Count->ToDisplayString(), FString(TEXT("Abs(-4)")));
		TestFalse(TEXT("Nothing is modified"), Count->IsModified());
	}

	// An element of an array beside literals, edited, and the array moved around it.
	{
		const FVerseCodeModelTestScope Scope = MakeScope();
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("ev_subject"));
		const TSharedPtr<FVerseCodeModelArrayValue> Limits = Class.IsValid() ? ResolveMutableValueAs<FVerseCodeModelArrayValue>(Class->GetMutableField(TEXT("Limits"))) : nullptr;
		const TSharedPtr<FVerseCodeModelExpressionValue> Element = Limits.IsValid() ? CastNode<FVerseCodeModelExpressionValue>(Limits->GetMutableElementValue(1).Pin()) : nullptr;
		const TSharedPtr<FVerseCodeModelIdentifierExpr> Name = Element.IsValid() ? CastNode<FVerseCodeModelIdentifierExpr>(Element->GetMutableExpression().Pin()) : nullptr;
		if (!TestNotNull(TEXT("The element names the constant"), Name.Get()))
		{
			return false;
		}

		TestTrue(TEXT("The name is changed"), Name->SetName(TEXT("ev_other_limit")));
		TestTrue(TEXT("The array is moved around it"), Limits->MoveElement(1, 0).bOk);
		TestRoundTrip(*this, Scope, *Class, TEXT("An element renamed and moved"), TEXT("array{ev_other_limit,1.0}"));
	}

	return true;
}

/** ParseValue and ImportVerseText take an expression the catalog has no value for, and still refuse what it reads otherwise. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelExpressionValueTextTest, "System.VerseCodeModel.ExpressionValue.Text", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelExpressionValueTextTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::ExpressionValueTests;

	const FVerseCodeModelTestScope Scope = MakeScope();
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("ev_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	const UE::Core::FVersePath Context = Class->GetVersePath();
	const TSharedPtr<FVerseCodeModelValue> Parsed = CodeModel.Text().ParseValue(TEXT("Abs(-2) + 1"), FVerseCodeModelType::Int(), Context);
	if (TestTrue(TEXT("Arithmetic over a call parses as an expression value"), Parsed.IsValid() && Parsed->IsA<FVerseCodeModelExpressionValue>()))
	{
		TestTrue(TEXT("Declared as asked"), Parsed->GetDeclaredType() == FVerseCodeModelType::Int());
		TestEqual(TEXT("Holding the text"), Parsed->ToDisplayString(), FString(TEXT("Abs(-2) + 1")));
	}

	const TSharedPtr<FVerseCodeModelValue> Literal = CodeModel.Text().ParseValue(TEXT("3"), FVerseCodeModelType::Int(), Context);
	TestTrue(TEXT("A literal still parses as an int"), Literal.IsValid() && Literal->IsA<FVerseCodeModelIntValue>());
	TestNull(TEXT("A lone word is still refused: nothing tells a constant from a typo"), CodeModel.Text().ParseValue(TEXT("seven"), FVerseCodeModelType::Int(), Context).Get());
	TestNull(TEXT("A statement is no value"), CodeModel.Text().ParseValue(TEXT("X := Abs(1)"), FVerseCodeModelType::Int(), Context).Get());

	const TSharedPtr<FVerseCodeModelExpressionValue> Limit = FindExpressionValue(*this, *Class, TEXT("Limit"));
	if (!Limit.IsValid())
	{
		return false;
	}

	TestTrue(TEXT("Another constant can be pasted onto it"), Limit->CanImportVerseText(TEXT("ev_other_limit")).bOk);
	TestFalse(TEXT("A statement cannot"), Limit->CanImportVerseText(TEXT("set X = 1.0")).bOk);
	TestFalse(TEXT("The dry run changed nothing"), Limit->IsModified());
	TestTrue(TEXT("The paste applies"), Limit->ImportVerseText(TEXT("ev_other_limit")).bOk);
	TestEqual(TEXT("And holds the pasted text"), Limit->ToDisplayString(), FString(TEXT("ev_other_limit")));
	TestRoundTrip(*this, Scope, *Class, TEXT("Another constant pasted"), TEXT("Limit<public>:float=ev_other_limit"));

	// A field given an expression where it held a literal, through ChangeType.
	if (const TSharedPtr<FVerseCodeModelField> Plain = Class->GetMutableField(TEXT("Plain")).Pin())
	{
		const TSharedPtr<FVerseCodeModelValue> Call = CodeModel.Text().ParseValue(TEXT("Abs(-6)"), FVerseCodeModelType::Int(), Context);
		if (TestTrue(TEXT("A call parses"), Call.IsValid()))
		{
			TestTrue(TEXT("A field takes it in place of its literal"), Plain->ChangeType(Call.ToSharedRef()));
			TestRoundTrip(*this, Scope, *Class, TEXT("A literal retyped to a call"), TEXT("Plain<public>:int=Abs(-6)"));
		}
	}

	return true;
}

/** A build without a save, and a discard, put an edited expression back as the source spells it. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelExpressionValueDiscardTest, "System.VerseCodeModel.ExpressionValue.Discard", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelExpressionValueDiscardTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::ExpressionValueTests;

	const FVerseCodeModelTestScope Scope = MakeScope();
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("ev_subject"));
	TSharedPtr<FVerseCodeModelExpressionValue> Limit = Class.IsValid() ? FindExpressionValue(*this, *Class, TEXT("Limit")) : nullptr;
	if (!Limit.IsValid())
	{
		return false;
	}

	TestTrue(TEXT("Recompiles with no edit"), Scope.Recompile());
	Limit = FindExpressionValue(*this, *Class, TEXT("Limit"));
	TestTrue(TEXT("Still the constant after a build"), Limit.IsValid() && Limit->ToDisplayString() == TEXT("ev_limit") && !Limit->IsModified());

	const TSharedPtr<FVerseCodeModelIdentifierExpr> Name = Limit.IsValid() ? CastNode<FVerseCodeModelIdentifierExpr>(Limit->GetMutableExpression().Pin()) : nullptr;
	TestTrue(TEXT("Renamed in the tree"), Name.IsValid() && Name->SetName(TEXT("ev_other_limit")));
	TestTrue(TEXT("A build without a save"), Scope.Recompile());
	Limit = FindExpressionValue(*this, *Class, TEXT("Limit"));
	TestTrue(TEXT("Puts the source back"), Limit.IsValid() && Limit->ToDisplayString() == TEXT("ev_limit") && !Limit->IsModified());

	const TSharedPtr<FVerseCodeModelIdentifierExpr> Again = Limit.IsValid() ? CastNode<FVerseCodeModelIdentifierExpr>(Limit->GetMutableExpression().Pin()) : nullptr;
	TestTrue(TEXT("Renamed again"), Again.IsValid() && Again->SetName(TEXT("ev_other_limit")));
	TestTrue(TEXT("Discarded"), Scope.GetMutableCodeModel().DiscardEdits().bOk);
	Limit = FindExpressionValue(*this, *Class, TEXT("Limit"));
	TestTrue(TEXT("Puts the source back too"), Limit.IsValid() && Limit->ToDisplayString() == TEXT("ev_limit") && !Limit->IsModified());

	return true;
}

#endif // WITH_AUTOMATION_TESTS
