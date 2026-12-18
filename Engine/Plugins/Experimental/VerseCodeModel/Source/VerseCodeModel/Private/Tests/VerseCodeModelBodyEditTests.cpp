// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Interfaces/IPluginManager.h"
#include "Math/NumericLimits.h"
#include "Misc/FileHelper.h"
#include "Misc/Optional.h"
#include "Misc/Paths.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelScopedRegenerateBySplicing.h"
#include "VerseCodeModelTestScope.h"

#include <limits>

namespace VerseCodeModelBodyEditTestsPrivate
{

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;
using UE::VerseCodeModel::Tests::StripWhitespace;

/** A state machine shaped as the StateMachine editor writes them, with factories to retarget to and a state without a handler. */
const TCHAR* EditSnippet = TEXT(R"(
	vcm_edit_event<public> := class:

	vcm_edit_sibling<public> := class(vcm_edit_event):
	    Seconds<public>:float = 0.0

	vcm_edit_result<public> := enum{Consume, Continue}

	vcm_edit_leaves<public> := class:
	    Leaves<public>:[]vcm_edit_state = array{}

	vcm_edit_state<public> := class<abstract>:
	    OnReceive<public>(E:vcm_edit_event):vcm_edit_result = vcm_edit_result.Continue
	    MakeChildren<public>()<transacts><decides>:vcm_edit_leaves = vcm_edit_leaves{}
	    TransitionUnder<public>(L:[]vcm_edit_state):void = {}

	vcm_edit_patterns<public> := module:
	    LinearSelector<public>(Factories:[]type{_()<transacts><decides>:vcm_edit_leaves})<transacts><decides>:vcm_edit_leaves =
	        vcm_edit_leaves{}

	vcm_edit_root<public> := class(vcm_edit_state):
	    MakeChildren<override>()<transacts><decides>:vcm_edit_leaves =
	        vcm_edit_leaves{Leaves := vcm_edit_patterns.LinearSelector[array{MakeA, MakeB}].Leaves}
	    MakeA<public>()<transacts><decides>:vcm_edit_leaves = vcm_edit_leaves{}
	    MakeB<public>()<transacts><decides>:vcm_edit_leaves = vcm_edit_leaves{}
	    MakeC<public>()<transacts><decides>:vcm_edit_leaves = vcm_edit_leaves{}

	vcm_edit_child<public> := class(vcm_edit_state):
	    Parent<public>:vcm_edit_root
	    var Count<public>:int = 0

	    OnReceive<override>(E:vcm_edit_event):vcm_edit_result =
	        (super:)OnReceive(E)
	        # The sibling handler
	        if (Sibling := vcm_edit_sibling[E], Sibling.Seconds <= 2.0, B := Parent.MakeB[]):
	            Parent.TransitionUnder(B.Leaves)
	            return vcm_edit_result.Consume
	        return vcm_edit_result.Continue

	    Bump<public>():void =
	        var Local:int = 0
	        set Local += 2
	        set Count += Local

	vcm_edit_other<public> := class(vcm_edit_state):
	    Parent<public>:vcm_edit_root
)");

/** The source as a save would write it before any edit, so that a later comparison sees the edit alone and not the printer's first pass. */
bool NormaliseSource(FAutomationTestBase& Test, const TCHAR* Snippet, const TCHAR* ClassName, FString& OutSource)
{
	const FTestScope Scope(Snippet);
	// Printed whole, as the file is once it has an edit of a kind that is not spliced: with no edit it would be written back as it is.
	const UE::VerseCodeModel::Tests::FScopedRegenerateBySplicing WholeFile(false);
	// The class has to be extracted for its file to regenerate.
	return Scope.ReportCompiled(Test) && Scope.FindSubjectClass(Test, ClassName).IsValid() && Scope.RegenerateSource(Test, ClassName, OutSource);
}

/**
 * How many lines differ between two texts, counted by position after aligning on length. Blanks at the end of a line
 * are not a difference: the printer ends the first line of a function with one, and a function written into the text
 * has none.
 */
int32 CountDifferingLines(const FString& Before, const FString& After)
{
	TArray<FString> BeforeLines;
	TArray<FString> AfterLines;
	Before.ParseIntoArrayLines(BeforeLines, /*bCullEmpty*/ false);
	After.ParseIntoArrayLines(AfterLines, /*bCullEmpty*/ false);

	int32 Head = 0;
	while (Head < BeforeLines.Num() && Head < AfterLines.Num() && BeforeLines[Head].TrimEnd() == AfterLines[Head].TrimEnd())
	{
		++Head;
	}
	int32 Tail = 0;
	while (Tail < BeforeLines.Num() - Head && Tail < AfterLines.Num() - Head && BeforeLines[BeforeLines.Num() - 1 - Tail].TrimEnd() == AfterLines[AfterLines.Num() - 1 - Tail].TrimEnd())
	{
		++Tail;
	}
	return FMath::Max(BeforeLines.Num(), AfterLines.Num()) - Head - Tail;
}

TSharedPtr<FVerseCodeModelFunction> FindMutableFunction(FAutomationTestBase& Test, const FTestScope& Scope, const TCHAR* ClassName, const TCHAR* FunctionName)
{
	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(Test, ClassName);
	const TSharedPtr<FVerseCodeModelFunction> Function = Class.IsValid() ? Class->GetMutableFunction(FunctionName).Pin() : nullptr;
	Test.TestNotNull(*FString::Printf(TEXT("%s.%s is declared"), ClassName, FunctionName), Function.Get());
	return Function;
}

TSharedPtr<FVerseCodeModelBlockExpr> FindMutableBody(FAutomationTestBase& Test, const FTestScope& Scope, const TCHAR* ClassName, const TCHAR* FunctionName)
{
	const TSharedPtr<FVerseCodeModelFunction> Function = FindMutableFunction(Test, Scope, ClassName, FunctionName);
	const TSharedPtr<FVerseCodeModelBlockExpr> Body = Function.IsValid() ? Function->GetMutableBody().Pin() : nullptr;
	Test.TestNotNull(*FString::Printf(TEXT("%s.%s has a body tree"), ClassName, FunctionName), Body.Get());
	return Body;
}

/** Text as a detached node, or null with the test failed: a parser refusal fails the test rather than crashing the run. */
TSharedPtr<FVerseCodeModelExpr> ParseExprOrFail(FAutomationTestBase& Test, const FVerseCodeModelFunction& Function, const TCHAR* Text)
{
	const TSharedPtr<FVerseCodeModelExpr> Parsed = Function.ParseExpr(Text);
	Test.TestTrue(*FString::Printf(TEXT("Parses: %s"), Text), Parsed.IsValid());
	return Parsed;
}

/**
 * The kinds of a tree, one node per line in document order, with the texts of the nodes both extraction paths
 * capture alike, to compare a tree read from text with the build's. Left out: a fallible cast reads as a call
 * from text alone, so both count as a call; and the identifiers and calls of a dotted chain spell their text
 * differently, the build capturing the chain's syntax node and the text path rendering from parts.
 */
FString DescribeTree(const FVerseCodeModelNode& Root)
{
	FString Lines;
	Root.Visit([&Lines](const FVerseCodeModelNode& Node)
	{
		const EVerseCodeModelNodeKind Kind = Node.GetNodeKind() == EVerseCodeModelNodeKind::Cast ? EVerseCodeModelNodeKind::Invocation : Node.GetNodeKind();
		const FVerseCodeModelExpr* Expr = CastNode<FVerseCodeModelExpr>(&Node);
		const bool bTextComparable = Expr != nullptr && Kind != EVerseCodeModelNodeKind::Identifier && Kind != EVerseCodeModelNodeKind::Invocation;
		Lines += FString::Printf(TEXT("%s[%s]\n"), LexToString(Kind), bTextComparable ? *StripWhitespace(Expr->GetSourceText()) : TEXT(""));
		return EVerseCodeModelVisit::Continue;
	});
	return Lines;
}

template <typename TExprClass>
TExprClass* MutableStatement(FAutomationTestBase& Test, FVerseCodeModelBlockExpr& Block, int32 Index, const TCHAR* What)
{
	TExprClass* Typed = CastNode<TExprClass>(Block.GetMutableStatement(Index).Pin().Get());
	Test.TestNotNull(*FString::Printf(TEXT("%s: statement %d is a %s"), What, Index, LexToString(TExprClass::StaticKind)), Typed);
	return Typed;
}

template <typename TExprClass>
TExprClass* MutableAs(FAutomationTestBase& Test, const TWeakPtr<FVerseCodeModelExpr>& Expr, const TCHAR* What)
{
	TExprClass* Typed = CastNode<TExprClass>(Expr.Pin().Get());
	Test.TestNotNull(*FString::Printf(TEXT("%s is a %s"), What, LexToString(TExprClass::StaticKind)), Typed);
	return Typed;
}

/** The regenerated source of ClassName compiles on its own and gives back the class, for a check on the result. */
bool CompilesAgain(FAutomationTestBase& Test, const FTestScope& Scope, const TCHAR* ClassName, const TCHAR* What, TFunctionRef<void(const FTestScope&)> Check)
{
	FString Regenerated;
	if (!Scope.RegenerateSource(Test, ClassName, Regenerated))
	{
		return false;
	}

	const FTestScope Fresh(Regenerated);
	if (!Test.TestTrue(*FString::Printf(TEXT("%s: the regenerated source compiles"), What), Fresh.IsValid()))
	{
		Test.AddError(FString::Printf(TEXT("The regenerated source did not compile:\n%s"), *Regenerated));
		return false;
	}

	Check(Fresh);
	return true;
}

} // namespace VerseCodeModelBodyEditTestsPrivate

// -----------------------------------------------------------------------------------------------------
// Text to tree: one expression is its own node, several statements a block, and text the parser refuses is nothing.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBodyParseExprTest, "System.VerseCodeModel.Body.ParseExpr", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBodyParseExprTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelBodyEditTestsPrivate;

	const FTestScope Scope(EditSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelFunction> OnReceive = FindMutableFunction(*this, Scope, TEXT("vcm_edit_child"), TEXT("OnReceive"));
	if (!OnReceive.IsValid())
	{
		return false;
	}

	// One call: its own node, detached, with no referent.
	const TSharedPtr<FVerseCodeModelExpr> Call = OnReceive->ParseExpr(TEXT("Parent.TransitionUnder(array{})"));
	if (const FVerseCodeModelInvocationExpr* Invocation = CastNode<FVerseCodeModelInvocationExpr>(Call.Get()))
	{
		TestNull(TEXT("A parsed node is detached"), Invocation->GetParentNode());
		TestFalse(TEXT("No path while detached"), Invocation->GetNodePath().IsSet());
		TestTrue(TEXT("No callee path without a build"), Invocation->GetCalleeVersePath().ToString().IsEmpty());
		TestEqual(TEXT("The call's text"), StripWhitespace(Invocation->GetSourceText()), FString(TEXT("Parent.TransitionUnder(array{})")));
		TestEqual(TEXT("Round brackets"), Invocation->GetBracketing(), EVerseCodeModelBracketing::Round);
		if (const FVerseCodeModelIdentifierExpr* Callee = CastNode<FVerseCodeModelIdentifierExpr>(Invocation->GetCallee().Pin().Get()))
		{
			TestEqual(TEXT("The callee's name"), Callee->GetName().ToString(), FString(TEXT("TransitionUnder")));
			TestEqual(TEXT("Read through Parent"), StripWhitespace(Callee->GetSourceText()), FString(TEXT("Parent.TransitionUnder")));
			TestEqual(TEXT("Unresolved"), Callee->GetReferentKind(), EVerseCodeModelReferentKind::Unresolved);
		}
		else
		{
			AddError(TEXT("The callee is not an identifier"));
		}
		TestTrue(TEXT("One argument, an array"), Invocation->GetArguments().Num() == 1 && Invocation->GetArguments()[0].Pin()->IsA<FVerseCodeModelArrayExpr>());
		TestEqual(TEXT("ToVerseText spells the text"), StripWhitespace(Invocation->ToVerseText()), FString(TEXT("Parent.TransitionUnder(array{})")));
	}
	else
	{
		AddError(TEXT("A call does not parse as an invocation"));
	}

	// A handler: the if with its three conditions and its block, the shapes the state machine writes.
	const TSharedPtr<FVerseCodeModelExpr> Handler = OnReceive->ParseExpr(TEXT(
		"if (Typed := vcm_edit_sibling[E], Typed.Seconds > 1.0, R := Parent.MakeA[]):\n"
		"    Parent.TransitionUnder(R.Leaves)\n"
		"    return vcm_edit_result.Consume"));
	if (const FVerseCodeModelIfExpr* If = CastNode<FVerseCodeModelIfExpr>(Handler.Get()))
	{
		const TSharedPtr<const FVerseCodeModelBlockExpr> Conditions = If->GetConditions().Pin();
		if (TestEqual(TEXT("Three conditions"), Conditions->GetStatements().Num(), 3))
		{
			const FVerseCodeModelDefinitionExpr* Binding = CastNode<FVerseCodeModelDefinitionExpr>(Conditions->GetStatements()[0].Pin().Get());
			TestTrue(TEXT("The first is a binding"), Binding != nullptr && Binding->GetName() == TEXT("Typed"));
			// Syntax alone cannot tell a fallible cast from a fallible call: it reads as a call until the build says.
			TestTrue(*FString::Printf(TEXT("Its value is a square call, not a %s"), Binding != nullptr && Binding->GetValue().IsValid() ? LexToString(Binding->GetValue().Pin()->GetNodeKind()) : TEXT("null")), Binding != nullptr && Binding->GetValue().IsValid() && Binding->GetValue().Pin()->IsA<FVerseCodeModelInvocationExpr>());
			const FVerseCodeModelOperatorExpr* Guard = CastNode<FVerseCodeModelOperatorExpr>(Conditions->GetStatements()[1].Pin().Get());
			TestTrue(TEXT("The second is a comparison"), Guard != nullptr && Guard->GetOperator() == TEXT(">") && Guard->GetOperands().Num() == 2);
			if (Guard != nullptr)
			{
				const FVerseCodeModelLiteralExpr* One = CastNode<FVerseCodeModelLiteralExpr>(Guard->GetOperands()[1].Pin().Get());
				const FVerseCodeModelFloatValue* Float = One != nullptr ? CastNode<FVerseCodeModelFloatValue>(One->GetValue().Pin().Get()) : nullptr;
				TestTrue(TEXT("The literal is a float"), Float != nullptr && FMath::IsNearlyEqual(Float->GetValue(), 1.0));
			}
		}
		const TSharedPtr<const FVerseCodeModelBlockExpr> Then = CastNode<FVerseCodeModelBlockExpr>(If->GetThen().Pin());
		if (TestTrue(TEXT("The then is a block of two"), Then.IsValid() && Then->GetStatements().Num() == 2))
		{
			const FVerseCodeModelReturnExpr* Return = CastNode<FVerseCodeModelReturnExpr>(Then->GetStatements()[1].Pin().Get());
			TestTrue(TEXT("The second is a return of an enumerator read"), Return != nullptr && Return->GetResult().IsValid() && Return->GetResult().Pin()->IsA<FVerseCodeModelIdentifierExpr>());
		}
		TestTrue(TEXT("The if's text carries its block, relative"), If->GetSourceText().Contains(TEXT("\n    Parent.TransitionUnder(R.Leaves)")));
	}
	else
	{
		AddError(TEXT("A handler does not parse as an if"));
	}

	// Several statements: one block holding them.
	const TSharedPtr<FVerseCodeModelExpr> Several = OnReceive->ParseExpr(TEXT("set Count += 1\nreturn vcm_edit_result.Consume"));
	if (const FVerseCodeModelBlockExpr* Block = CastNode<FVerseCodeModelBlockExpr>(Several.Get()))
	{
		if (TestEqual(TEXT("Two statements"), Block->GetStatements().Num(), 2))
		{
			TestTrue(TEXT("The first is a compound assignment"), Block->GetStatements()[0].Pin()->IsA<FVerseCodeModelAssignmentExpr>()
				&& StaticCastSharedPtr<const FVerseCodeModelAssignmentExpr>(Block->GetStatements()[0].Pin())->GetOperator() == TEXT("+="));
		}
	}
	else
	{
		AddError(TEXT("Two statements do not parse as a block"));
	}

	// Other kinds: a loop, a definition with a type, a literal, an opaque construct.
	const TSharedPtr<FVerseCodeModelExpr> For = OnReceive->ParseExpr(TEXT("for (Index := 0..2):\n    set Count += Index"));
	if (const FVerseCodeModelLoopExpr* Loop = CastNode<FVerseCodeModelLoopExpr>(For.Get()))
	{
		TestEqual(TEXT("A for"), Loop->GetForm(), EVerseCodeModelLoopForm::For);
		const bool bOneGenerator = TestEqual(TEXT("One generator"), Loop->GetFilters().Pin()->GetStatements().Num(), 1);
		const FVerseCodeModelDefinitionExpr* Generator = bOneGenerator ? CastNode<FVerseCodeModelDefinitionExpr>(Loop->GetFilters().Pin()->GetStatements()[0].Pin().Get()) : nullptr;
		TestTrue(*FString::Printf(TEXT("Over a range, not a %s"), Generator != nullptr && Generator->GetValue().IsValid() ? LexToString(Generator->GetValue().Pin()->GetNodeKind()) : TEXT("null")), Generator != nullptr && Generator->GetValue().IsValid() && Generator->GetValue().Pin()->IsA<FVerseCodeModelOperatorExpr>());
	}
	else
	{
		AddError(TEXT("A for does not parse as a loop"));
	}
	const TSharedPtr<FVerseCodeModelExpr> Typed = OnReceive->ParseExpr(TEXT("var Local:int = 0"));
	if (const FVerseCodeModelDefinitionExpr* Definition = CastNode<FVerseCodeModelDefinitionExpr>(Typed.Get()))
	{
		TestTrue(TEXT("A var with a type"), Definition->IsVar() && Definition->GetDeclaredTypeText() == TEXT("int") && Definition->GetName() == TEXT("Local"));
	}
	else
	{
		AddError(TEXT("A typed var does not parse as a definition"));
	}
	TestTrue(TEXT("A spawn is opaque"), CastNode<FVerseCodeModelOpaqueExpr>(OnReceive->ParseExpr(TEXT("spawn{Bump()}")).Get()) != nullptr);

	// Refusals.
	TestFalse(TEXT("Text that does not parse gives nothing"), OnReceive->ParseExpr(TEXT("if (")).IsValid());
	TestFalse(TEXT("Empty text gives nothing"), OnReceive->ParseExpr(FString()).IsValid());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Statements: insert, remove, move and replace in a block. Only the edited lines of the file change, the result compiles
// in a fresh scope and extracts to the expected tree, and the tree's own nodes survive the edit.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBodyModifyStatementsTest, "System.VerseCodeModel.Body.Modify.Statements", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBodyModifyStatementsTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelBodyEditTestsPrivate;

	FString Normalised;
	if (!NormaliseSource(*this, EditSnippet, TEXT("vcm_edit_child"), Normalised))
	{
		return false;
	}

	const FTestScope Scope(*Normalised);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelFunction> Bump = FindMutableFunction(*this, Scope, TEXT("vcm_edit_child"), TEXT("Bump"));
	const TSharedPtr<FVerseCodeModelBlockExpr> Body = Bump.IsValid() ? Bump->GetMutableBody().Pin() : nullptr;
	if (!Body.IsValid() || !TestEqual(TEXT("Three statements to start"), Body->GetStatements().Num(), 3))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelExpr> SecondBefore = Body->GetStatements()[1].Pin();
	const FString BodyTextBefore = Bump->GetBodyText();
	TestFalse(TEXT("Unmodified to start"), Body->IsModified());

	// Insert.
	const TSharedPtr<FVerseCodeModelExpr> Inserted = Bump->ParseExpr(TEXT("set Count += 5"));
	if (!TestTrue(TEXT("Inserts a statement"), Inserted.IsValid() && Body->InsertStatement(1, Inserted.ToSharedRef())))
	{
		return false;
	}
	TestEqual(TEXT("Four statements"), Body->GetStatements().Num(), 4);
	TestTrue(TEXT("The inserted node is the one given"), Body->GetStatements()[1].Pin() == Inserted);
	TestTrue(TEXT("The others are the same nodes, shifted"), Body->GetStatements()[2].Pin() == SecondBefore);
	TestTrue(TEXT("The block is modified"), Body->IsModified());
	TestTrue(TEXT("Its original is kept"), Body->GetOriginal().IsValid() && Body->GetOriginal().Pin()->IsA<FVerseCodeModelBlockExpr>());
	TestFalse(TEXT("The statements themselves are not"), SecondBefore->IsModified());
	TestTrue(TEXT("The function is modified"), Bump->IsModified());
	TestEqual(TEXT("The body text re-rendered"), StripWhitespace(Bump->GetBodyText()), FString(TEXT("varLocal:int=0setCount+=5setLocal+=2setCount+=Local")));
	TestTrue(TEXT("The tree is still the function's"), Bump->GetBody().Pin() == Body);
	const TOptional<FVerseCodeModelNodePath> InsertedPath = Inserted->GetNodePath();
	TestTrue(TEXT("The inserted node has a path"), InsertedPath.IsSet() && InsertedPath->ToString() == TEXT("Bump.1"));
	TestTrue(TEXT("The path resolves"), InsertedPath.IsSet() && Bump->FindDescendant(*InsertedPath) == Inserted.Get());

	FString AfterInsert;
	if (Scope.RegenerateSource(*this, TEXT("vcm_edit_child"), AfterInsert))
	{
		TestEqual(TEXT("Only the inserted line differs"), CountDifferingLines(Normalised, AfterInsert), 1);
		TestTrue(TEXT("The line reads as rendered"), AfterInsert.Contains(TEXT("\n        set Count += 5\n")));
	}
	CompilesAgain(*this, Scope, TEXT("vcm_edit_child"), TEXT("After insert"), [this](const FTestScope& Fresh)
	{
		const TSharedPtr<FVerseCodeModelBlockExpr> FreshBody = FindMutableBody(*this, Fresh, TEXT("vcm_edit_child"), TEXT("Bump"));
		if (FreshBody.IsValid() && TestEqual(TEXT("Four statements after the rebuild"), FreshBody->GetStatements().Num(), 4))
		{
			const FVerseCodeModelAssignmentExpr* Assignment = MutableStatement<FVerseCodeModelAssignmentExpr>(*this, *FreshBody, 1, TEXT("Rebuilt"));
			TestTrue(TEXT("The inserted statement extracts with its referent"), Assignment != nullptr && Assignment->GetOperator() == TEXT("+=")
				&& CastNode<FVerseCodeModelIdentifierExpr>(Assignment->GetTarget().Pin().Get()) != nullptr
				&& CastNode<FVerseCodeModelIdentifierExpr>(Assignment->GetTarget().Pin().Get())->GetReferentVersePath() == FTestScope::MakeTestVersePath(TEXT("vcm_edit_child/Count")));
		}
	});

	// Move: the inserted statement to the end.
	TestTrue(TEXT("Moves a statement"), Body->MoveStatement(1, 3));
	TestTrue(TEXT("It is last"), Body->GetStatements()[3].Pin() == Inserted);
	TestEqual(TEXT("The text follows"), StripWhitespace(Bump->GetBodyText()), FString(TEXT("varLocal:int=0setLocal+=2setCount+=LocalsetCount+=5")));

	// Replace.
	const TSharedPtr<FVerseCodeModelExpr> Replacement = Bump->ParseExpr(TEXT("set Count -= 1"));
	const TSharedPtr<FVerseCodeModelExpr> Replaced = Replacement.IsValid() ? Body->ReplaceStatement(3, Replacement.ToSharedRef()) : nullptr;
	TestTrue(TEXT("The replaced statement comes back, detached"), Replaced == Inserted && Replaced->GetParentNode() == nullptr);
	TestEqual(TEXT("The text follows"), StripWhitespace(Bump->GetBodyText()), FString(TEXT("varLocal:int=0setLocal+=2setCount+=LocalsetCount-=1")));

	// Remove.
	const TSharedPtr<FVerseCodeModelExpr> Removed = Body->RemoveStatement(3);
	TestTrue(TEXT("The removed statement comes back, detached"), Removed == Replacement && Removed->GetParentNode() == nullptr);
	TestEqual(TEXT("Three statements again"), Body->GetStatements().Num(), 3);
	TestEqual(TEXT("The text is back to what it was"), Bump->GetBodyText(), BodyTextBefore);
	TestTrue(TEXT("The block still counts as modified: it was"), Body->IsModified());

	// Refusals leave everything as it is.
	TestTrue(TEXT("An index past the end is refused"), Replacement.IsValid() && !Body->InsertStatement(7, Replacement.ToSharedRef()));
	TestFalse(TEXT("A node another parent holds is refused"), Body->InsertStatement(0, Body->GetMutableStatement(2).Pin().ToSharedRef()));
	TestNull(TEXT("Removing past the end gives nothing"), Body->RemoveStatement(3).Get());
	if (TestEqual(TEXT("Still three statements"), Body->GetStatements().Num(), 3))
	{
		// A clone inserts where the original cannot.
		TestTrue(TEXT("A clone is detached"), Body->GetStatements()[2].Pin()->Clone()->GetParentNode() == nullptr);
		TestTrue(TEXT("A clone inserts"), Body->InsertStatement(3, Body->GetStatements()[2].Pin()->Clone()));
		TestEqual(TEXT("The text has the line twice"), StripWhitespace(Bump->GetBodyText()), FString(TEXT("varLocal:int=0setLocal+=2setCount+=LocalsetCount+=Local")));
	}

	return CompilesAgain(*this, Scope, TEXT("vcm_edit_child"), TEXT("After the edits"), [](const FTestScope&) {});
}

// -----------------------------------------------------------------------------------------------------
// An if: a condition added and removed, an else set and cleared, through the handler the state machine writes.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBodyModifyIfTest, "System.VerseCodeModel.Body.Modify.If", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBodyModifyIfTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelBodyEditTestsPrivate;

	const FTestScope Scope(EditSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelFunction> OnReceive = FindMutableFunction(*this, Scope, TEXT("vcm_edit_child"), TEXT("OnReceive"));
	const TSharedPtr<FVerseCodeModelBlockExpr> Body = OnReceive.IsValid() ? OnReceive->GetMutableBody().Pin() : nullptr;
	FVerseCodeModelIfExpr* Handler = Body.IsValid() ? MutableStatement<FVerseCodeModelIfExpr>(*this, *Body, 1, TEXT("OnReceive")) : nullptr;
	if (Handler == nullptr)
	{
		return false;
	}

	const FString SuperCallText = Body->GetStatements()[0].Pin()->GetSourceText();
	const TSharedPtr<FVerseCodeModelBlockExpr> Conditions = Handler->GetMutableConditions().Pin();

	// A guard, inserted from text between the binding and the factory call.
	const TSharedPtr<FVerseCodeModelExpr> Guard = OnReceive->ParseExpr(TEXT("Sibling.Seconds >= 0.5"));
	TestTrue(TEXT("Inserts a guard"), Guard.IsValid() && Conditions->InsertStatement(1, Guard.ToSharedRef()));
	TestEqual(TEXT("Four conditions"), Conditions->GetStatements().Num(), 4);
	TestTrue(TEXT("The if is modified through its conditions"), Handler->IsModified());
	TestFalse(TEXT("The if itself kept no original: the block did"), Handler->GetOriginal().IsValid());
	TestTrue(TEXT("The if line is re-rendered with the guard"), StripWhitespace(OnReceive->GetBodyText()).Contains(TEXT("if(Sibling:=vcm_edit_sibling[E],Sibling.Seconds>=0.5,Sibling.Seconds<=2.0,B:=Parent.MakeB[]):")));
	TestTrue(*FString::Printf(TEXT("The then block keeps its spelling: [%s]"), *OnReceive->GetBodyText()), StripWhitespace(OnReceive->GetBodyText()).Contains(TEXT("Parent.TransitionUnder(B.Leaves)returnvcm_edit_result.Consume")));
	TestTrue(TEXT("The comment above the if is kept"), StripWhitespace(OnReceive->GetBodyText()).Contains(TEXT("#Thesiblinghandlerif(")));
	TestEqual(TEXT("The super call is untouched"), Body->GetStatements()[0].Pin()->GetSourceText(), SuperCallText);

	// An else, set from a block of text, then cleared.
	const TSharedPtr<FVerseCodeModelExpr> Else = OnReceive->ParseExpr(TEXT("set Count += 1\nreturn vcm_edit_result.Continue"));
	TestTrue(TEXT("Sets an else"), Else.IsValid() && Handler->SetElse(Else));
	TestTrue(TEXT("The else is the node given"), Handler->GetElse().Pin() == Else);
	TestTrue(TEXT("The else renders after the then block"), StripWhitespace(OnReceive->GetBodyText()).Contains(TEXT("returnvcm_edit_result.Consumeelse:setCount+=1returnvcm_edit_result.Continue")));
	TestTrue(TEXT("The else has a path"), Else->GetNodePath().IsSet() && Else->GetNodePath()->ToString() == TEXT("OnReceive.1.Else"));
	if (!CompilesAgain(*this, Scope, TEXT("vcm_edit_child"), TEXT("With the else"), [this](const FTestScope& Fresh)
	{
		const TSharedPtr<FVerseCodeModelBlockExpr> FreshBody = FindMutableBody(*this, Fresh, TEXT("vcm_edit_child"), TEXT("OnReceive"));
		const FVerseCodeModelIfExpr* FreshIf = FreshBody.IsValid() ? MutableStatement<FVerseCodeModelIfExpr>(*this, *FreshBody, 1, TEXT("Rebuilt")) : nullptr;
		TestTrue(TEXT("Four conditions and an else after the rebuild"), FreshIf != nullptr && FreshIf->GetConditions().Pin()->GetStatements().Num() == 4 && FreshIf->GetElse().IsValid());
	}))
	{
		return false;
	}

	TestTrue(TEXT("Clears the else"), Handler->SetElse(nullptr));
	TestFalse(TEXT("No else"), Handler->GetElse().IsValid());
	TestFalse(TEXT("The else text is gone"), OnReceive->GetBodyText().Contains(TEXT("else")));

	// The guard out again.
	TestTrue(TEXT("Removes the guard"), Conditions->RemoveStatement(1).IsValid());
	TestEqual(TEXT("Three conditions"), Conditions->GetStatements().Num(), 3);

	return CompilesAgain(*this, Scope, TEXT("vcm_edit_child"), TEXT("After the edits"), [](const FTestScope&) {});
}

// -----------------------------------------------------------------------------------------------------
// A call: its callee retargeted, with and without a context, an argument added and removed, its bracketing flipped.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBodyModifyInvocationTest, "System.VerseCodeModel.Body.Modify.Invocation", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBodyModifyInvocationTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelBodyEditTestsPrivate;

	const FTestScope Scope(EditSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelFunction> OnReceive = FindMutableFunction(*this, Scope, TEXT("vcm_edit_child"), TEXT("OnReceive"));
	const TSharedPtr<FVerseCodeModelBlockExpr> Body = OnReceive.IsValid() ? OnReceive->GetMutableBody().Pin() : nullptr;
	FVerseCodeModelIfExpr* Handler = Body.IsValid() ? MutableStatement<FVerseCodeModelIfExpr>(*this, *Body, 1, TEXT("OnReceive")) : nullptr;
	if (Handler == nullptr)
	{
		return false;
	}

	// The factory call in the last condition: `B := Parent.MakeB[]`.
	FVerseCodeModelDefinitionExpr* Binding = MutableStatement<FVerseCodeModelDefinitionExpr>(*this, *Handler->GetMutableConditions().Pin(), 2, TEXT("Conditions"));
	FVerseCodeModelInvocationExpr* FactoryCall = Binding != nullptr ? MutableAs<FVerseCodeModelInvocationExpr>(*this, Binding->GetMutableValue(), TEXT("The binding's value")) : nullptr;
	if (FactoryCall == nullptr)
	{
		return false;
	}
	TestEqual(TEXT("Resolved before the edit"), FactoryCall->GetCalleeVersePath(), FTestScope::MakeTestVersePath(TEXT("vcm_edit_root/MakeB")));

	// Retarget to a sibling factory, keeping the context: Parent.MakeC.
	const TSharedPtr<FVerseCodeModelExpr> NewCallee = OnReceive->ParseExpr(TEXT("Parent.MakeC"));
	TestTrue(TEXT("Sets the callee"), NewCallee.IsValid() && FactoryCall->SetCallee(NewCallee.ToSharedRef()));
	TestTrue(TEXT("The callee path is cleared"), FactoryCall->GetCalleeVersePath().ToString().IsEmpty());
	TestTrue(TEXT("Only the callee changed on the line"), StripWhitespace(OnReceive->GetBodyText()).Contains(TEXT("Sibling.Seconds<=2.0,B:=Parent.MakeC[]):")));
	TestTrue(TEXT("The call's own original is kept"), FactoryCall->GetOriginal().IsValid());

	// Retarget to a factory of this very state, no context.
	TestTrue(TEXT("Sets a bare callee"), FactoryCall->SetCallee(FVerseCodeModelExpr::Make<FVerseCodeModelIdentifierExpr>(FName(TEXT("MakeChildren")))));
	TestTrue(TEXT("Rendered bare"), StripWhitespace(OnReceive->GetBodyText()).Contains(TEXT("B:=MakeChildren[]):")));

	// The transition call: an argument added and removed, and the brackets flipped and back.
	const TSharedPtr<FVerseCodeModelBlockExpr> Then = CastNode<FVerseCodeModelBlockExpr>(Handler->GetMutableThen().Pin());
	FVerseCodeModelInvocationExpr* Transition = Then.IsValid() ? MutableStatement<FVerseCodeModelInvocationExpr>(*this, *Then, 0, TEXT("Then")) : nullptr;
	if (Transition == nullptr)
	{
		return false;
	}
	const TSharedPtr<FVerseCodeModelExpr> EmptyArray = ParseExprOrFail(*this, *OnReceive, TEXT("array{}"));
	TestTrue(TEXT("Adds an argument"), EmptyArray.IsValid() && Transition->AddArgument(EmptyArray.ToSharedRef()));
	TestTrue(*FString::Printf(TEXT("Two arguments rendered: [%s]"), *OnReceive->GetBodyText()), StripWhitespace(OnReceive->GetBodyText()).Contains(TEXT("Parent.TransitionUnder(B.Leaves,array{})")));
	TestTrue(TEXT("Flips the brackets"), Transition->SetBracketing(EVerseCodeModelBracketing::Square));
	TestTrue(*FString::Printf(TEXT("Square now: [%s]"), *OnReceive->GetBodyText()), StripWhitespace(OnReceive->GetBodyText()).Contains(TEXT("Parent.TransitionUnder[B.Leaves,array{}]")));
	TestTrue(TEXT("Flips them back"), Transition->SetBracketing(EVerseCodeModelBracketing::Round));
	TestTrue(TEXT("Removes the argument"), Transition->RemoveArgument(1).IsValid());
	TestTrue(*FString::Printf(TEXT("One argument again: [%s]"), *OnReceive->GetBodyText()), StripWhitespace(OnReceive->GetBodyText()).Contains(TEXT("Parent.TransitionUnder(B.Leaves)")));
	const TSharedPtr<FVerseCodeModelExpr> OtherArray = ParseExprOrFail(*this, *OnReceive, TEXT("array{}"));
	TestTrue(TEXT("Replaces the argument"), OtherArray.IsValid() && Transition->SetArgument(0, OtherArray.ToSharedRef()));

	return CompilesAgain(*this, Scope, TEXT("vcm_edit_child"), TEXT("After the edits"), [this](const FTestScope& Fresh)
	{
		const TSharedPtr<FVerseCodeModelBlockExpr> FreshBody = FindMutableBody(*this, Fresh, TEXT("vcm_edit_child"), TEXT("OnReceive"));
		const FVerseCodeModelIfExpr* FreshIf = FreshBody.IsValid() ? MutableStatement<FVerseCodeModelIfExpr>(*this, *FreshBody, 1, TEXT("Rebuilt")) : nullptr;
		const FVerseCodeModelDefinitionExpr* FreshBinding = FreshIf != nullptr && FreshIf->GetConditions().Pin()->GetStatements().Num() > 2 ? CastNode<FVerseCodeModelDefinitionExpr>(FreshIf->GetConditions().Pin()->GetStatements()[2].Pin().Get()) : nullptr;
		const FVerseCodeModelInvocationExpr* FreshCall = FreshBinding != nullptr ? CastNode<FVerseCodeModelInvocationExpr>(FreshBinding->GetValue().Pin().Get()) : nullptr;
		TestTrue(TEXT("The rebuilt call resolves to the new callee"), FreshCall != nullptr && FreshCall->GetCalleeVersePath() == FTestScope::MakeTestVersePath(TEXT("vcm_edit_state/MakeChildren")));
	});
}

// -----------------------------------------------------------------------------------------------------
// An array: a factory reference inserted at a position and the last one removed, the LinearSelector edit of the plan.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBodyModifyArrayTest, "System.VerseCodeModel.Body.Modify.Array", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBodyModifyArrayTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelBodyEditTestsPrivate;

	FString Normalised;
	if (!NormaliseSource(*this, EditSnippet, TEXT("vcm_edit_root"), Normalised))
	{
		return false;
	}

	const FTestScope Scope(*Normalised);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelFunction> MakeChildren = FindMutableFunction(*this, Scope, TEXT("vcm_edit_root"), TEXT("MakeChildren"));
	const TSharedPtr<FVerseCodeModelBlockExpr> Body = MakeChildren.IsValid() ? MakeChildren->GetMutableBody().Pin() : nullptr;
	if (!Body.IsValid())
	{
		return false;
	}

	const TArray<FVerseCodeModelArrayExpr*> Arrays = Body->FindAll<FVerseCodeModelArrayExpr>();
	if (!TestEqual(TEXT("One array in the body"), Arrays.Num(), 1))
	{
		return false;
	}
	FVerseCodeModelArrayExpr& Factories = *Arrays[0];
	TestEqual(TEXT("Two factories"), Factories.GetElements().Num(), 2);

	TestTrue(TEXT("Inserts a factory reference at position 1"), Factories.InsertElement(1, FVerseCodeModelExpr::Make<FVerseCodeModelIdentifierExpr>(FName(TEXT("MakeC")))));
	TestEqual(TEXT("The array re-renders, the rest of the line as written"), StripWhitespace(MakeChildren->GetBodyText()), FString(TEXT("vcm_edit_leaves{Leaves:=vcm_edit_patterns.LinearSelector[array{MakeA,MakeC,MakeB}].Leaves}")));
	TestTrue(TEXT("An inline body stays inline"), Body->IsInline());

	FString AfterInsert;
	if (Scope.RegenerateSource(*this, TEXT("vcm_edit_root"), AfterInsert))
	{
		TestEqual(TEXT("Only the one line differs"), CountDifferingLines(Normalised, AfterInsert), 1);
	}
	if (!CompilesAgain(*this, Scope, TEXT("vcm_edit_root"), TEXT("After insert"), [this](const FTestScope& Fresh)
	{
		const TSharedPtr<FVerseCodeModelBlockExpr> FreshBody = FindMutableBody(*this, Fresh, TEXT("vcm_edit_root"), TEXT("MakeChildren"));
		const TArray<FVerseCodeModelArrayExpr*> FreshArrays = FreshBody.IsValid() ? FreshBody->FindAll<FVerseCodeModelArrayExpr>() : TArray<FVerseCodeModelArrayExpr*>();
		if (TestEqual(TEXT("One array after the rebuild"), FreshArrays.Num(), 1) && TestEqual(TEXT("Three factories"), FreshArrays[0]->GetElements().Num(), 3))
		{
			const FVerseCodeModelIdentifierExpr* MakeC = CastNode<FVerseCodeModelIdentifierExpr>(FreshArrays[0]->GetElements()[1].Pin().Get());
			TestTrue(TEXT("The new reference resolves"), MakeC != nullptr && MakeC->GetReferentVersePath() == FTestScope::MakeTestVersePath(TEXT("vcm_edit_root/MakeC")));
		}
	}))
	{
		return false;
	}

	TestTrue(TEXT("Removes the last element"), Factories.RemoveElement(2).IsValid());
	TestTrue(TEXT("Moves the new one last"), Factories.MoveElement(1, 1));
	TestEqual(TEXT("Two again"), StripWhitespace(MakeChildren->GetBodyText()), FString(TEXT("vcm_edit_leaves{Leaves:=vcm_edit_patterns.LinearSelector[array{MakeA,MakeC}].Leaves}")));
	TestTrue(TEXT("Replaces an element"), Factories.ReplaceElement(0, FVerseCodeModelExpr::Make<FVerseCodeModelIdentifierExpr>(FName(TEXT("MakeB")))).IsValid());
	TestTrue(TEXT("Removes down to one"), Factories.RemoveElement(1).IsValid());
	TestEqual(TEXT("One left"), StripWhitespace(MakeChildren->GetBodyText()), FString(TEXT("vcm_edit_leaves{Leaves:=vcm_edit_patterns.LinearSelector[array{MakeB}].Leaves}")));

	return CompilesAgain(*this, Scope, TEXT("vcm_edit_root"), TEXT("After the edits"), [](const FTestScope&) {});
}

// -----------------------------------------------------------------------------------------------------
// Text and tree agree: SetBodyText with the body's own text changes nothing, with other text replaces the tree, and the
// tree an edit made is what SetBodyText(GetBodyText()) keeps.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBodyTextRoundTripTest, "System.VerseCodeModel.Body.TextRoundTrip", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBodyTextRoundTripTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelBodyEditTestsPrivate;

	const FTestScope Scope(EditSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelFunction> OnReceive = FindMutableFunction(*this, Scope, TEXT("vcm_edit_child"), TEXT("OnReceive"));
	const TSharedPtr<FVerseCodeModelBlockExpr> Built = OnReceive.IsValid() ? OnReceive->GetMutableBody().Pin() : nullptr;
	if (!Built.IsValid())
	{
		return false;
	}

	// The same text: nothing moves.
	TestTrue(TEXT("Setting the body's own text succeeds"), OnReceive->SetBodyText(OnReceive->GetBodyText()));
	TestFalse(TEXT("The function is not modified"), OnReceive->IsModified());
	TestTrue(TEXT("The tree is the same object"), OnReceive->GetBody().Pin() == Built);
	TestFalse(TEXT("And unmodified"), Built->IsModified());

	// Other text: a new tree, read from the text, with the same shape where the text says the same.
	const FString Rearranged = TEXT("(super:)OnReceive(E)\nreturn vcm_edit_result.Consume");
	TestTrue(TEXT("Setting other text succeeds"), OnReceive->SetBodyText(Rearranged));
	const TSharedPtr<const FVerseCodeModelBlockExpr> Reread = OnReceive->GetBody().Pin();
	if (TestTrue(TEXT("A tree again"), Reread.IsValid()) && TestEqual(TEXT("Two statements"), Reread->GetStatements().Num(), 2))
	{
		TestTrue(TEXT("Not the build's"), Reread != Built);
		const FVerseCodeModelInvocationExpr* SuperCall = CastNode<FVerseCodeModelInvocationExpr>(Reread->GetStatements()[0].Pin().Get());
		const FVerseCodeModelIdentifierExpr* Callee = SuperCall != nullptr ? CastNode<FVerseCodeModelIdentifierExpr>(SuperCall->GetCallee().Pin().Get()) : nullptr;
		TestTrue(TEXT("The super call reads with its qualifier"), Callee != nullptr && Callee->GetQualifier() == TEXT("super") && Callee->GetName() == TEXT("OnReceive"));
		TestTrue(TEXT("Its text"), SuperCall != nullptr && SuperCall->GetSourceText() == TEXT("(super:)OnReceive(E)"));
		TestTrue(TEXT("No referent without a build"), Callee != nullptr && Callee->GetReferentVersePath().ToString().IsEmpty());
		TestTrue(TEXT("The tree's nodes have paths"), Reread->GetStatements()[1].Pin()->GetNodePath().IsSet() && Reread->GetStatements()[1].Pin()->GetNodePath()->ToString() == TEXT("OnReceive.1"));
	}

	// An edit through the new tree, then its own text set again: the tree stays.
	const TSharedPtr<FVerseCodeModelBlockExpr> Mutable = OnReceive->GetMutableBody().Pin();
	const TSharedPtr<FVerseCodeModelExpr> Increment = ParseExprOrFail(*this, *OnReceive, TEXT("set Count += 1"));
	TestTrue(TEXT("Edits the reread tree"), Mutable.IsValid() && Increment.IsValid() && Mutable->InsertStatement(1, Increment.ToSharedRef()));
	TestTrue(TEXT("Setting the rendered text back succeeds"), OnReceive->SetBodyText(OnReceive->GetBodyText()));
	TestTrue(TEXT("The edited tree is kept"), OnReceive->GetBody().Pin() == Mutable);
	TestEqual(TEXT("With its three statements"), Mutable->GetStatements().Num(), 3);

	// Rebuilding gives the build's tree again, resolved.
	if (TestTrue(TEXT("Rebuilt"), Scope.Recompile()))
	{
		const TSharedPtr<FVerseCodeModelFunction> Rebuilt = FindMutableFunction(*this, Scope, TEXT("vcm_edit_child"), TEXT("OnReceive"));
		const TSharedPtr<const FVerseCodeModelBlockExpr> BuiltAgain = Rebuilt.IsValid() ? Rebuilt->GetBody().Pin() : nullptr;
		TestTrue(TEXT("The build's tree is resolved"), BuiltAgain.IsValid() && BuiltAgain->GetStatements().Num() >= 1
			&& CastNode<FVerseCodeModelInvocationExpr>(BuiltAgain->GetStatements()[0].Pin().Get()) != nullptr
			&& !CastNode<FVerseCodeModelInvocationExpr>(BuiltAgain->GetStatements()[0].Pin().Get())->GetCalleeVersePath().ToString().IsEmpty());
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An edit the parser refuses is undone, node and text alike.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBodyEditRefusedTest, "System.VerseCodeModel.Body.EditRefused", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBodyEditRefusedTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelBodyEditTestsPrivate;

	const FTestScope Scope(EditSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelFunction> Bump = FindMutableFunction(*this, Scope, TEXT("vcm_edit_child"), TEXT("Bump"));
	const TSharedPtr<FVerseCodeModelBlockExpr> Body = Bump.IsValid() ? Bump->GetMutableBody().Pin() : nullptr;
	if (!Body.IsValid())
	{
		return false;
	}

	const FString TextBefore = Bump->GetBodyText();
	// An opaque node made with text the parser cannot take, as a client building text by hand might.
	const TSharedRef<FVerseCodeModelOpaqueExpr> Broken = FVerseCodeModelExpr::Make<FVerseCodeModelOpaqueExpr>(FString(TEXT("Handwritten")), FString(TEXT("if (")));
	TestFalse(TEXT("The insertion is refused"), Body->InsertStatement(0, Broken));
	TestEqual(TEXT("The block is as it was"), Body->GetStatements().Num(), 3);
	TestFalse(TEXT("Not modified"), Body->IsModified());
	TestFalse(TEXT("No original kept for a change that did not happen"), Body->GetOriginal().IsValid());
	TestNull(TEXT("The node is detached again"), Broken->GetParentNode());
	TestEqual(TEXT("The text is as it was"), Bump->GetBodyText(), TextBefore);
	TestFalse(TEXT("The function is not modified"), Bump->IsModified());

	// The same through an opaque node already in the tree.
	const TSharedRef<FVerseCodeModelOpaqueExpr> Opaque = FVerseCodeModelExpr::Make<FVerseCodeModelOpaqueExpr>(FString(TEXT("Handwritten")), FString(TEXT("set Count += 3")));
	TestTrue(TEXT("Good text inserts"), Body->InsertStatement(3, Opaque));
	TestFalse(TEXT("Bad text is refused"), Opaque->SetText(TEXT("set Count +=")));
	TestEqual(TEXT("The node keeps its text"), Opaque->GetText(), FString(TEXT("set Count += 3")));
	TestTrue(TEXT("The body still ends with it"), StripWhitespace(Bump->GetBodyText()).EndsWith(TEXT("setCount+=3")));
	TestTrue(TEXT("Good text is taken"), Opaque->SetText(TEXT("set Count += 4")));
	TestTrue(TEXT("And rendered"), StripWhitespace(Bump->GetBodyText()).EndsWith(TEXT("setCount+=4")));

	return CompilesAgain(*this, Scope, TEXT("vcm_edit_child"), TEXT("After the edits"), [](const FTestScope&) {});
}

// -----------------------------------------------------------------------------------------------------
// The handler edits of the plan on the test state machine: add a handler to a state without OnReceive, remove the last
// one and see the override go, retarget one to another factory, add and remove a guard. Each result compiles.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBodyOnReceiveHandlersTest, "System.VerseCodeModel.Body.OnReceiveHandlers", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBodyOnReceiveHandlersTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelBodyEditTestsPrivate;

	const FTestScope Scope(EditSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TCHAR* HandlerText = TEXT(
		"if (Typed := vcm_edit_sibling[E], R := Parent.MakeA[]):\n"
		"    Parent.TransitionUnder(R.Leaves)\n"
		"    return vcm_edit_result.Consume");

	/** The handler whose event is EventTypeName: the if whose first condition binds a square call on that name. */
	const auto FindHandler = [](FVerseCodeModelBlockExpr& Body, const TCHAR* EventTypeName) -> FVerseCodeModelIfExpr*
	{
		for (int32 Index = 0; Index < Body.GetStatements().Num(); ++Index)
		{
			FVerseCodeModelIfExpr* If = CastNode<FVerseCodeModelIfExpr>(Body.GetMutableStatement(Index).Pin().Get());
			const TSharedPtr<const FVerseCodeModelBlockExpr> Conditions = If != nullptr ? If->GetConditions().Pin() : nullptr;
			const FVerseCodeModelDefinitionExpr* Binding = Conditions.IsValid() && !Conditions->GetStatements().IsEmpty() ? CastNode<FVerseCodeModelDefinitionExpr>(Conditions->GetStatements()[0].Pin().Get()) : nullptr;
			if (Binding != nullptr && Binding->GetValue().IsValid() && StripWhitespace(Binding->GetValue().Pin()->GetSourceText()).StartsWith(FString(EventTypeName) + TEXT("[")))
			{
				return If;
			}
		}
		return nullptr;
	};

	// Adding a handler to a state without OnReceive: the override is requested, the handler goes before the super call.
	const TSharedPtr<FVerseCodeModelClass> Other = Scope.FindSubjectClass(*this, TEXT("vcm_edit_other"));
	if (!Other.IsValid())
	{
		return false;
	}
	const auto DeclaresOnReceive = [&Other]()
	{
		return Other->GetFunctions(EVerseCodeModelFieldFilter::Own).ContainsByPredicate([](const TSharedRef<const FVerseCodeModelFunction>& Function) { return Function->GetName() == TEXT("OnReceive"); });
	};
	TestFalse(TEXT("No OnReceive of its own to start"), DeclaresOnReceive());
	const TSharedPtr<FVerseCodeModelFunction> Requested = Other->RequestFunctionOverride(TEXT("OnReceive")).Pin();
	const TSharedPtr<FVerseCodeModelBlockExpr> RequestedBody = Requested.IsValid() ? Requested->GetMutableBody().Pin() : nullptr;
	if (!TestTrue(TEXT("The requested override has a tree, read from its text"), RequestedBody.IsValid()))
	{
		return false;
	}
	TestEqual(TEXT("The stub is the super call alone"), RequestedBody->GetStatements().Num(), 1);
	const TSharedPtr<FVerseCodeModelExpr> NewHandler = Requested->ParseExpr(HandlerText);
	TestTrue(TEXT("Inserts the handler before the super call"), NewHandler.IsValid() && RequestedBody->InsertStatement(RequestedBody->GetStatements().Num() - 1, NewHandler.ToSharedRef()));
	TestTrue(TEXT("The body reads handler then super call"), StripWhitespace(Requested->GetBodyText()).EndsWith(TEXT("returnvcm_edit_result.Consume(super:)OnReceive(E)")));
	if (!CompilesAgain(*this, Scope, TEXT("vcm_edit_other"), TEXT("Handler added"), [this, &FindHandler](const FTestScope& Fresh)
	{
		const TSharedPtr<FVerseCodeModelBlockExpr> FreshBody = FindMutableBody(*this, Fresh, TEXT("vcm_edit_other"), TEXT("OnReceive"));
		TestTrue(TEXT("The handler reads back after a build"), FreshBody.IsValid() && FindHandler(*FreshBody, TEXT("vcm_edit_sibling")) != nullptr);
	}))
	{
		return false;
	}

	// Removing it again leaves the super call alone; the override is then cleared, and the file stops declaring it.
	FVerseCodeModelIfExpr* Added = FindHandler(*RequestedBody, TEXT("vcm_edit_sibling"));
	const TOptional<FVerseCodeModelNodeStep> AddedStep = Added != nullptr ? RequestedBody->GetStepTo(*Added) : TOptional<FVerseCodeModelNodeStep>();
	TestTrue(TEXT("Removes the handler"), AddedStep.IsSet() && RequestedBody->RemoveStatement(AddedStep->Index).IsValid());
	TestEqual(TEXT("The super call alone again"), RequestedBody->GetStatements().Num(), 1);
	TestTrue(TEXT("Clears the override"), Other->ClearFunctionOverride(*Requested).IsValid());
	TestFalse(TEXT("The class declares no OnReceive of its own again"), DeclaresOnReceive());
	FString WithoutOverride;
	if (Scope.RegenerateSource(*this, TEXT("vcm_edit_other"), WithoutOverride))
	{
		// The file holds every class of the snippet; vcm_edit_other is the last, so its text runs to the end.
		const int32 OtherStart = WithoutOverride.Find(TEXT("vcm_edit_other<public> := class"));
		TestTrue(TEXT("The file no longer declares the override"), OtherStart != INDEX_NONE && !WithoutOverride.Mid(OtherStart).Contains(TEXT("OnReceive")));
	}

	// Retargeting a handler on the state that has one: the factory call's callee, context kept.
	const TSharedPtr<FVerseCodeModelFunction> OnReceive = FindMutableFunction(*this, Scope, TEXT("vcm_edit_child"), TEXT("OnReceive"));
	const TSharedPtr<FVerseCodeModelBlockExpr> Body = OnReceive.IsValid() ? OnReceive->GetMutableBody().Pin() : nullptr;
	FVerseCodeModelIfExpr* Handler = Body.IsValid() ? FindHandler(*Body, TEXT("vcm_edit_sibling")) : nullptr;
	if (!TestNotNull(TEXT("The child's handler is found"), Handler))
	{
		return false;
	}
	const TSharedPtr<FVerseCodeModelBlockExpr> Conditions = Handler->GetMutableConditions().Pin();
	FVerseCodeModelDefinitionExpr* FactoryBinding = MutableStatement<FVerseCodeModelDefinitionExpr>(*this, *Conditions, Conditions->GetStatements().Num() - 1, TEXT("Last condition"));
	FVerseCodeModelInvocationExpr* FactoryCall = FactoryBinding != nullptr ? MutableAs<FVerseCodeModelInvocationExpr>(*this, FactoryBinding->GetMutableValue(), TEXT("The factory call")) : nullptr;
	const TSharedPtr<FVerseCodeModelExpr> MakeC = ParseExprOrFail(*this, *OnReceive, TEXT("Parent.MakeC"));
	TestTrue(TEXT("Retargets to MakeC"), FactoryCall != nullptr && MakeC.IsValid() && FactoryCall->SetCallee(MakeC.ToSharedRef()));
	TestTrue(TEXT("Only the callee changed"), StripWhitespace(OnReceive->GetBodyText()).Contains(TEXT("Sibling.Seconds<=2.0,B:=Parent.MakeC[]):Parent.TransitionUnder(B.Leaves)")));

	// A guard added from text, then removed.
	const TSharedPtr<FVerseCodeModelExpr> Guard = ParseExprOrFail(*this, *OnReceive, TEXT("Sibling.Seconds >= 0.5"));
	TestTrue(TEXT("Adds a guard"), Guard.IsValid() && Conditions->InsertStatement(1, Guard.ToSharedRef()));
	TestTrue(TEXT("The guard is in the line"), StripWhitespace(OnReceive->GetBodyText()).Contains(TEXT("Sibling.Seconds>=0.5,Sibling.Seconds<=2.0")));
	if (!CompilesAgain(*this, Scope, TEXT("vcm_edit_child"), TEXT("Retargeted and guarded"), [this, &FindHandler](const FTestScope& Fresh)
	{
		const TSharedPtr<FVerseCodeModelBlockExpr> FreshBody = FindMutableBody(*this, Fresh, TEXT("vcm_edit_child"), TEXT("OnReceive"));
		const FVerseCodeModelIfExpr* FreshHandler = FreshBody.IsValid() ? FindHandler(*FreshBody, TEXT("vcm_edit_sibling")) : nullptr;
		if (TestNotNull(TEXT("The handler reads back"), FreshHandler))
		{
			const TSharedPtr<const FVerseCodeModelBlockExpr> FreshConditions = FreshHandler->GetConditions().Pin();
			const bool bFourConditions = TestEqual(TEXT("Four conditions"), FreshConditions->GetStatements().Num(), 4);
			const FVerseCodeModelDefinitionExpr* FreshBinding = bFourConditions ? CastNode<FVerseCodeModelDefinitionExpr>(FreshConditions->GetStatements()[3].Pin().Get()) : nullptr;
			const FVerseCodeModelInvocationExpr* FreshCall = FreshBinding != nullptr ? CastNode<FVerseCodeModelInvocationExpr>(FreshBinding->GetValue().Pin().Get()) : nullptr;
			TestTrue(TEXT("The factory call resolves to MakeC"), FreshCall != nullptr && FreshCall->GetCalleeVersePath() == FTestScope::MakeTestVersePath(TEXT("vcm_edit_root/MakeC")));
		}
	}))
	{
		return false;
	}
	TestTrue(TEXT("Removes the guard"), Conditions->RemoveStatement(1).IsValid());

	// Removing the child's handler leaves the super call and the return, so the override stays.
	const TOptional<FVerseCodeModelNodeStep> HandlerStep = Body->GetStepTo(*Handler);
	TestTrue(TEXT("Removes the handler"), HandlerStep.IsSet() && Body->RemoveStatement(HandlerStep->Index).IsValid());
	TestEqual(TEXT("Two statements left"), Body->GetStatements().Num(), 2);

	return CompilesAgain(*this, Scope, TEXT("vcm_edit_child"), TEXT("Handler removed"), [](const FTestScope&) {});
}

// -----------------------------------------------------------------------------------------------------
// The real test state machine of the StateMachine plugin, compiled in a scope: the factory order, the factory function
// shape and the handler shape are readable. The acceptance gate for the StateMachine port.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBodyStateMachineShapesTest, "System.VerseCodeModel.Body.StateMachineShapes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBodyStateMachineShapesTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelBodyEditTestsPrivate;

	const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("StateMachine"));
	if (!Plugin.IsValid())
	{
		AddInfo(TEXT("The StateMachine plugin is not in this project, so its shapes are not checked here."));
		return true;
	}

	// The state machine and the two files it relies on, as one snippet: the usings gathered at the top, the rest as written.
	const FString CommonDir = Plugin->GetBaseDir() / TEXT("Source/StateMachineTestSuite/Verse/Common");
	TArray<FString> Usings;
	FString Declarations;
	for (const TCHAR* FileName : { TEXT("TestLogger.native.verse"), TEXT("TestState.native.verse"), TEXT("TestStateMachine.native.verse") })
	{
		FString FileText;
		if (!TestTrue(*FString::Printf(TEXT("Reads %s"), FileName), FFileHelper::LoadFileToString(FileText, *(CommonDir / FileName))))
		{
			return false;
		}

		TArray<FString> Lines;
		FileText.ParseIntoArrayLines(Lines, /*bCullEmpty*/ false);
		for (const FString& Line : Lines)
		{
			if (Line.TrimStart().StartsWith(TEXT("using")))
			{
				Usings.AddUnique(Line.TrimStartAndEnd());
			}
			else
			{
				Declarations += Line + TEXT("\n");
			}
		}
	}
	const FString Source = FString::Join(Usings, TEXT("\n")) + TEXT("\n\n") + Declarations;

	const FTestScope Scope(Source);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const UE::Core::FVersePath ModulePath = FTestScope::MakeTestVersePath(TEXT("TestStateMachine"));
	const TSharedPtr<FVerseCodeModelClass> RootA = Scope.GetCodeModel().FindClass(MakeChildVersePath(ModulePath, TEXT("root_a"))).Pin();
	if (!TestNotNull(TEXT("root_a is in the model"), RootA.Get()))
	{
		return false;
	}

	// The factory order: the array under LinearSelector in MakeChildren.
	const TSharedPtr<const FVerseCodeModelFunction> MakeChildren = RootA->GetFunction(TEXT("MakeChildren")).Pin();
	const TSharedPtr<const FVerseCodeModelBlockExpr> MakeChildrenBody = MakeChildren.IsValid() ? MakeChildren->GetBody().Pin() : nullptr;
	if (TestTrue(TEXT("MakeChildren has a body tree"), MakeChildrenBody.IsValid()))
	{
		TestEqual(TEXT("CanEnter[] then the result"), MakeChildrenBody->GetStatements().Num(), 2);
		const TArray<const FVerseCodeModelArrayExpr*> Arrays = MakeChildrenBody->FindAll<FVerseCodeModelArrayExpr>();
		if (TestEqual(TEXT("One factory array"), Arrays.Num(), 1) && TestEqual(TEXT("Two factories"), Arrays[0]->GetElements().Num(), 2))
		{
			const FVerseCodeModelIdentifierExpr* First = CastNode<FVerseCodeModelIdentifierExpr>(Arrays[0]->GetElements()[0].Pin().Get());
			TestTrue(TEXT("The first factory resolves"), First != nullptr && First->GetName() == TEXT("MakeRootA1") && First->GetReferentVersePath() == MakeChildVersePath(ModulePath, TEXT("root_a/MakeRootA1")));
		}
		const TArray<const FVerseCodeModelInvocationExpr*> Calls = MakeChildrenBody->FindAll<FVerseCodeModelInvocationExpr>();
		const FVerseCodeModelInvocationExpr* const* Selector = Calls.FindByPredicate([](const FVerseCodeModelInvocationExpr* Call) { return Call->GetCalleeVersePath().ToString().EndsWith(TEXT("/LinearSelector")); });
		TestTrue(TEXT("The LinearSelector call resolves to the pattern"), Selector != nullptr && (*Selector)->GetBracketing() == EVerseCodeModelBracketing::Square);
	}

	// The factory function shape: a binding of an archetype, then the fallible MakeChildren on it.
	const TSharedPtr<const FVerseCodeModelFunction> MakeRootA1 = RootA->GetFunction(TEXT("MakeRootA1")).Pin();
	const TSharedPtr<const FVerseCodeModelBlockExpr> FactoryBody = MakeRootA1.IsValid() ? MakeRootA1->GetBody().Pin() : nullptr;
	if (TestTrue(TEXT("MakeRootA1 has a body tree"), FactoryBody.IsValid()) && TestEqual(TEXT("Two statements"), FactoryBody->GetStatements().Num(), 2))
	{
		const FVerseCodeModelDefinitionExpr* NewState = CastNode<FVerseCodeModelDefinitionExpr>(FactoryBody->GetStatements()[0].Pin().Get());
		const FVerseCodeModelArchetypeExpr* Archetype = NewState != nullptr ? CastNode<FVerseCodeModelArchetypeExpr>(NewState->GetValue().Pin().Get()) : nullptr;
		TestTrue(TEXT("NewState := root_a_1{Parent := Self, TestLog := TestLog}"), Archetype != nullptr && Archetype->GetTypeVersePath() == MakeChildVersePath(ModulePath, TEXT("root_a_1")) && Archetype->GetArgumentNum() == 2 && Archetype->FindArgument(TEXT("Parent")).IsValid());
		const FVerseCodeModelInvocationExpr* Make = CastNode<FVerseCodeModelInvocationExpr>(FactoryBody->GetStatements()[1].Pin().Get());
		TestTrue(TEXT("NewState.MakeChildren[]"), Make != nullptr && Make->GetBracketing() == EVerseCodeModelBracketing::Square && Make->GetCalleeVersePath().ToString().EndsWith(TEXT("/MakeChildren")));
	}

	// The handler shape: the super call, the if binding the event cast, a nested if binding the factory call.
	const TSharedPtr<const FVerseCodeModelFunction> OnReceive = RootA->GetFunction(TEXT("OnReceive")).Pin();
	const TSharedPtr<const FVerseCodeModelBlockExpr> HandlerBody = OnReceive.IsValid() ? OnReceive->GetBody().Pin() : nullptr;
	if (TestTrue(TEXT("OnReceive has a body tree"), HandlerBody.IsValid()) && TestEqual(TEXT("Super call, handler, return"), HandlerBody->GetStatements().Num(), 3))
	{
		const FVerseCodeModelInvocationExpr* SuperCall = CastNode<FVerseCodeModelInvocationExpr>(HandlerBody->GetStatements()[0].Pin().Get());
		const FVerseCodeModelIdentifierExpr* SuperCallee = SuperCall != nullptr ? CastNode<FVerseCodeModelIdentifierExpr>(SuperCall->GetCallee().Pin().Get()) : nullptr;
		TestTrue(TEXT("(super:)OnReceive resolves to the overridden function"), SuperCallee != nullptr && SuperCallee->GetQualifier() == TEXT("super") && SuperCall->GetCalleeVersePath() == OnReceive->GetOverriddenVersePath());
		const FVerseCodeModelIfExpr* Handler = CastNode<FVerseCodeModelIfExpr>(HandlerBody->GetStatements()[1].Pin().Get());
		const TSharedPtr<const FVerseCodeModelBlockExpr> Conditions = Handler != nullptr ? Handler->GetConditions().Pin() : nullptr;
		const FVerseCodeModelDefinitionExpr* EventBinding = Conditions.IsValid() && Conditions->GetStatements().Num() == 1 ? CastNode<FVerseCodeModelDefinitionExpr>(Conditions->GetStatements()[0].Pin().Get()) : nullptr;
		const FVerseCodeModelCastExpr* EventCast = EventBinding != nullptr ? CastNode<FVerseCodeModelCastExpr>(EventBinding->GetValue().Pin().Get()) : nullptr;
		TestTrue(TEXT("The event binding is a fallible cast to the event class"), EventCast != nullptr && EventCast->IsFallible()
			&& CastNode<FVerseCodeModelIdentifierExpr>(EventCast->GetTypeExpr().Pin().Get()) != nullptr
			&& CastNode<FVerseCodeModelIdentifierExpr>(EventCast->GetTypeExpr().Pin().Get())->GetReferentVersePath() == MakeChildVersePath(ModulePath, TEXT("next_sibling_state_event")));
		const TSharedPtr<const FVerseCodeModelBlockExpr> Then = Handler != nullptr ? CastNode<FVerseCodeModelBlockExpr>(Handler->GetThen().Pin()) : nullptr;
		const FVerseCodeModelIfExpr* Inner = Then.IsValid() && Then->GetStatements().Num() == 1 ? CastNode<FVerseCodeModelIfExpr>(Then->GetStatements()[0].Pin().Get()) : nullptr;
		const FVerseCodeModelDefinitionExpr* FactoryBinding = Inner != nullptr && Inner->GetConditions().Pin()->GetStatements().Num() == 1 ? CastNode<FVerseCodeModelDefinitionExpr>(Inner->GetConditions().Pin()->GetStatements()[0].Pin().Get()) : nullptr;
		const FVerseCodeModelInvocationExpr* FactoryCall = FactoryBinding != nullptr ? CastNode<FVerseCodeModelInvocationExpr>(FactoryBinding->GetValue().Pin().Get()) : nullptr;
		TestTrue(TEXT("The nested if binds Parent.MakeRootB[]"), FactoryCall != nullptr && FactoryCall->GetCalleeVersePath() == MakeChildVersePath(ModulePath, TEXT("root/MakeRootB")));
		const FVerseCodeModelIdentifierExpr* FactoryCallee = FactoryCall != nullptr ? CastNode<FVerseCodeModelIdentifierExpr>(FactoryCall->GetCallee().Pin().Get()) : nullptr;
		TestTrue(TEXT("Read through Parent"), FactoryCallee != nullptr && FactoryCallee->GetContext().IsValid());
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// What an edit may not do: write stale text, render a changed node as it was, take an ancestor, keep a tree a
// declaration lost, count an unchanged value as a change, put a comment where none is written, or lose brackets.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBodyEditGuardsTest, "System.VerseCodeModel.Body.EditGuards", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBodyEditGuardsTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelBodyEditTestsPrivate;

	const FTestScope Scope(EditSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelFunction> Bump = FindMutableFunction(*this, Scope, TEXT("vcm_edit_child"), TEXT("Bump"));
	const TSharedPtr<FVerseCodeModelBlockExpr> Body = Bump.IsValid() ? Bump->GetMutableBody().Pin() : nullptr;
	const TSharedPtr<FVerseCodeModelFunction> OnReceive = FindMutableFunction(*this, Scope, TEXT("vcm_edit_child"), TEXT("OnReceive"));
	const TSharedPtr<FVerseCodeModelBlockExpr> ReceiveBody = OnReceive.IsValid() ? OnReceive->GetMutableBody().Pin() : nullptr;
	if (!Body.IsValid() || !ReceiveBody.IsValid())
	{
		return false;
	}

	// A clone of a changed node writes what the node writes now.
	FVerseCodeModelAssignmentExpr* Increment = MutableStatement<FVerseCodeModelAssignmentExpr>(*this, *Body, 1, TEXT("Bump"));
	if (Increment == nullptr)
	{
		return false;
	}
	TestTrue(TEXT("Changes the operator"), Increment->SetOperator(TEXT("-=")));
	TestEqual(TEXT("The clone writes the new operator"), StripWhitespace(Increment->Clone()->ToVerseText()), FString(TEXT("setLocal-=2")));
	TestEqual(TEXT("The block's clone writes it too"), StripWhitespace(Body->Clone()->ToVerseText()), StripWhitespace(Bump->GetBodyText()));

	// An unchanged value is not a change.
	TestTrue(TEXT("The same operator is taken"), Increment->SetOperator(TEXT("-=")));
	FVerseCodeModelInvocationExpr* SuperCall = MutableStatement<FVerseCodeModelInvocationExpr>(*this, *ReceiveBody, 0, TEXT("OnReceive"));
	if (SuperCall == nullptr)
	{
		return false;
	}
	TestTrue(TEXT("The same bracketing is taken"), SuperCall->SetBracketing(EVerseCodeModelBracketing::Round));
	TestFalse(TEXT("And changes nothing"), SuperCall->IsModified());
	TestFalse(TEXT("The function is not modified"), OnReceive->IsModified());

	// A comment goes above a statement, nowhere else.
	TestTrue(TEXT("A statement takes a comment"), SuperCall->SetPrefixComment(TEXT("Up the chain first")));
	TestTrue(TEXT("The comment is written"), OnReceive->GetBodyText().Contains(TEXT("# Up the chain first")));
	FVerseCodeModelExpr* Argument = SuperCall->GetMutableArgument(0).Pin().Get();
	TestTrue(TEXT("An argument takes none"), Argument != nullptr && !Argument->SetPrefixComment(TEXT("The event")));
	FVerseCodeModelIfExpr* Handler = MutableStatement<FVerseCodeModelIfExpr>(*this, *ReceiveBody, 1, TEXT("OnReceive"));
	FVerseCodeModelExpr* Condition = Handler != nullptr ? Handler->GetMutableConditions().Pin()->GetMutableStatement(0).Pin().Get() : nullptr;
	TestTrue(TEXT("A condition takes none"), Condition != nullptr && !Condition->SetPrefixComment(TEXT("The cast")));
	const FString ReceiveTextBefore = OnReceive->GetBodyText();

	// A node cannot go under itself.
	const TSharedPtr<FVerseCodeModelExpr> Removed = ReceiveBody->RemoveStatement(1);
	FVerseCodeModelIfExpr* RemovedIf = CastNode<FVerseCodeModelIfExpr>(Removed.Get());
	const TSharedPtr<FVerseCodeModelBlockExpr> Then = RemovedIf != nullptr ? CastNode<FVerseCodeModelBlockExpr>(RemovedIf->GetMutableThen().Pin()) : nullptr;
	if (TestTrue(TEXT("The handler came out with its then block"), Removed.IsValid() && Then.IsValid()))
	{
		TestFalse(TEXT("An ancestor is refused as a child"), Then->InsertStatement(0, Removed.ToSharedRef()));
		TestNull(TEXT("It stays detached"), Removed->GetParentNode());
		TestTrue(TEXT("It goes back where it was"), ReceiveBody->InsertStatement(1, Removed.ToSharedRef()));
		TestEqual(TEXT("The text is as before"), OnReceive->GetBodyText(), ReceiveTextBefore);
	}

	// A tree held across a text edit is let go, and cannot write over the new text.
	TestTrue(TEXT("Sets new text"), Bump->SetBodyText(TEXT("set Count += 10")));
	TestNull(TEXT("The held tree is let go"), Body->GetParentNode());
	TestFalse(TEXT("No path from the held tree"), Increment->GetNodePath().IsSet());
	Increment->SetOperator(TEXT("+="));
	TestEqual(TEXT("The new text stands"), StripWhitespace(Bump->GetBodyText()), FString(TEXT("setCount+=10")));
	const TSharedPtr<const FVerseCodeModelBlockExpr> Reread = Bump->GetBody().Pin();
	TestTrue(TEXT("The tree is read from the new text"), Reread.IsValid() && Reread != Body && Reread->GetStatements().Num() == 1);

	// A declaration that loses its body loses its tree.
	TestTrue(TEXT("Redeclared without a body"), Bump->SetDeclarationText(TEXT("Bump<public>():void")));
	TestEqual(TEXT("The implementation is missing"), Bump->GetImplementation(), EVerseCodeModelFunctionImplementation::Missing);
	TestFalse(TEXT("No tree without a body"), Bump->GetBody().IsValid());
	TestTrue(TEXT("Declared with a body again"), Bump->SetDeclarationText(TEXT("Bump<public>():void =\n    set Count += 10")));
	TestTrue(TEXT("A tree again"), Bump->GetBody().IsValid());

	// Brackets the extractor looked through come back where an operator renders from structure.
	const TSharedPtr<FVerseCodeModelExpr> Grouped = ParseExprOrFail(*this, *Bump, TEXT("(A + B) * C"));
	FVerseCodeModelOperatorExpr* Product = CastNode<FVerseCodeModelOperatorExpr>(Grouped.Get());
	const TSharedPtr<FVerseCodeModelExpr> D = ParseExprOrFail(*this, *Bump, TEXT("D"));
	if (TestTrue(TEXT("A product of a sum"), Product != nullptr && Product->GetOperands().Num() == 2 && D.IsValid()) && Product != nullptr)
	{
		TestTrue(TEXT("Replaces the right operand"), Product->SetOperand(1, D.ToSharedRef()));
		TestEqual(TEXT("The sum keeps its brackets"), Product->ToVerseText(), FString(TEXT("(A + B) * D")));
	}
	const TSharedPtr<FVerseCodeModelExpr> Chain = ParseExprOrFail(*this, *Bump, TEXT("A - B + C"));
	FVerseCodeModelOperatorExpr* Sum = CastNode<FVerseCodeModelOperatorExpr>(Chain.Get());
	const TSharedPtr<FVerseCodeModelExpr> E = ParseExprOrFail(*this, *Bump, TEXT("E"));
	if (TestTrue(TEXT("A sum of a difference"), Sum != nullptr && Sum->GetOperands().Num() == 2 && E.IsValid()) && Sum != nullptr)
	{
		TestTrue(TEXT("Replaces the right operand"), Sum->SetOperand(1, E.ToSharedRef()));
		TestEqual(TEXT("One chain needs no brackets"), Sum->ToVerseText(), FString(TEXT("A - B + E")));
	}
	const TSharedPtr<FVerseCodeModelExpr> Negated = ParseExprOrFail(*this, *Bump, TEXT("-(A + B)"));
	FVerseCodeModelOperatorExpr* Negation = CastNode<FVerseCodeModelOperatorExpr>(Negated.Get());
	if (TestTrue(TEXT("A negated sum"), Negation != nullptr && Negation->GetOperands().Num() == 1) && Negation != nullptr)
	{
		TestTrue(TEXT("Negates the other way"), Negation->SetOperator(TEXT("+")));
		TestEqual(TEXT("The sum keeps its brackets"), Negation->ToVerseText(), FString(TEXT("+(A + B)")));
	}

	return CompilesAgain(*this, Scope, TEXT("vcm_edit_child"), TEXT("After the edits"), [](const FTestScope&) {});
}

// -----------------------------------------------------------------------------------------------------
// Text reads as the build does: the literals the analyser rewrites, and every body of the snippet read from its own
// text against the build's tree.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBodyTextParityTest, "System.VerseCodeModel.Body.TextParity", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBodyTextParityTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelBodyEditTestsPrivate;

	const FTestScope Scope(EditSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelFunction> Bump = FindMutableFunction(*this, Scope, TEXT("vcm_edit_child"), TEXT("Bump"));
	if (!Bump.IsValid())
	{
		return false;
	}

	/** The literal value a statement `set Count = <text>` assigns. */
	const auto ParseAssignedLiteral = [this, &Bump](const TCHAR* Text) -> TSharedPtr<const FVerseCodeModelValue>
	{
		const TSharedPtr<FVerseCodeModelExpr> Parsed = ParseExprOrFail(*this, *Bump, *FString::Printf(TEXT("set Count = %s"), Text));
		const FVerseCodeModelAssignmentExpr* Assignment = CastNode<FVerseCodeModelAssignmentExpr>(Parsed.Get());
		const FVerseCodeModelLiteralExpr* Literal = Assignment != nullptr ? CastNode<FVerseCodeModelLiteralExpr>(Assignment->GetValue().Pin().Get()) : nullptr;
		TestTrue(*FString::Printf(TEXT("%s is assigned as a literal"), Text), Literal != nullptr);
		return Literal != nullptr ? Literal->GetValue().Pin() : nullptr;
	};
	const FVerseCodeModelIntValue* MinusOne = CastNode<FVerseCodeModelIntValue>(ParseAssignedLiteral(TEXT("-1")).Get());
	TestTrue(TEXT("-1 is the integer -1"), MinusOne != nullptr && MinusOne->GetValue() == -1);
	const FVerseCodeModelFloatValue* MinusHalf = CastNode<FVerseCodeModelFloatValue>(ParseAssignedLiteral(TEXT("-0.5")).Get());
	TestTrue(TEXT("-0.5 is the float -0.5"), MinusHalf != nullptr && FMath::IsNearlyEqual(MinusHalf->GetValue(), -0.5));
	const FVerseCodeModelIntValue* Ten = CastNode<FVerseCodeModelIntValue>(ParseAssignedLiteral(TEXT("010")).Get());
	TestTrue(TEXT("010 is decimal ten"), Ten != nullptr && Ten->GetValue() == 10);
	const FVerseCodeModelIntValue* Hex = CastNode<FVerseCodeModelIntValue>(ParseAssignedLiteral(TEXT("0x1F")).Get());
	TestTrue(TEXT("0x1F is 31"), Hex != nullptr && Hex->GetValue() == 31);
	const FVerseCodeModelIntValue* Lowest = CastNode<FVerseCodeModelIntValue>(ParseAssignedLiteral(TEXT("-9223372036854775808")).Get());
	TestTrue(TEXT("-9223372036854775808 is the lowest int"), Lowest != nullptr && Lowest->GetValue() == TNumericLimits<int64>::Min());

	// `let` is a block, as the analyser reads it.
	const TSharedPtr<FVerseCodeModelExpr> Let = ParseExprOrFail(*this, *Bump, TEXT("let:\n    X := 1\n    Y := 2"));
	const FVerseCodeModelBlockExpr* LetBlock = CastNode<FVerseCodeModelBlockExpr>(Let.Get());
	TestTrue(TEXT("let is a let block of its definitions"), LetBlock != nullptr && LetBlock->IsLet() && LetBlock->GetStatements().Num() == 2 && LetBlock->GetStatements()[0].Pin()->IsA<FVerseCodeModelDefinitionExpr>());

	// Every body of the snippet, read from its own text, has the build's shape and texts.
	for (const TCHAR* ClassName : { TEXT("vcm_edit_state"), TEXT("vcm_edit_root"), TEXT("vcm_edit_child") })
	{
		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, ClassName);
		if (!Class.IsValid())
		{
			continue;
		}
		for (const TSharedRef<const FVerseCodeModelFunction>& Function : Class->GetFunctions(EVerseCodeModelFieldFilter::Own))
		{
			const TSharedPtr<const FVerseCodeModelBlockExpr> Built = Function->GetBody().Pin();
			if (!Built.IsValid())
			{
				continue;
			}
			TArray<TSharedRef<FVerseCodeModelExpr>> FromText;
			if (!TestTrue(*FString::Printf(TEXT("%s.%s: the body text parses"), ClassName, *Function->GetName().ToString()), Function->ParseStatements(Function->GetBodyText(), FromText)))
			{
				continue;
			}
			FString BuiltDescription;
			for (const TWeakPtr<const FVerseCodeModelExpr>& Statement : Built->GetStatements())
			{
				BuiltDescription += DescribeTree(*Statement.Pin());
			}
			FString TextDescription;
			for (const TSharedRef<FVerseCodeModelExpr>& Statement : FromText)
			{
				TextDescription += DescribeTree(*Statement);
			}
			TestEqual(*FString::Printf(TEXT("%s.%s reads the same from text as from the build"), ClassName, *Function->GetName().ToString()), TextDescription, BuiltDescription);
		}
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// What a render has to keep or refuse: a let's keyword, an emptied clause, a string's quotes, a value with no spelling,
// a name differing by case alone, an opaque node's text through a clone, a node given twice, a callee changed in place.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBodyRenderGuardsTest, "System.VerseCodeModel.Body.RenderGuards", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBodyRenderGuardsTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelBodyEditTestsPrivate;

	const FTestScope Scope(EditSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelFunction> Bump = FindMutableFunction(*this, Scope, TEXT("vcm_edit_child"), TEXT("Bump"));
	const TSharedPtr<FVerseCodeModelBlockExpr> Body = Bump.IsValid() ? Bump->GetMutableBody().Pin() : nullptr;
	const TSharedPtr<FVerseCodeModelFunction> OnReceive = FindMutableFunction(*this, Scope, TEXT("vcm_edit_child"), TEXT("OnReceive"));
	const TSharedPtr<FVerseCodeModelBlockExpr> ReceiveBody = OnReceive.IsValid() ? OnReceive->GetMutableBody().Pin() : nullptr;
	if (!Body.IsValid() || !ReceiveBody.IsValid())
	{
		return false;
	}

	// A let keeps its keyword when its parent renders from structure, and when it renders itself.
	const TSharedPtr<FVerseCodeModelExpr> Let = ParseExprOrFail(*this, *Bump, TEXT("let:\n    X := 1\n    Y := 2"));
	FVerseCodeModelBlockExpr* LetBlock = CastNode<FVerseCodeModelBlockExpr>(Let.Get());
	if (TestTrue(TEXT("A let is a let block"), LetBlock != nullptr && LetBlock->IsLet()))
	{
		TestTrue(TEXT("Inserts the let"), Body->InsertStatement(1, Let.ToSharedRef()));
		TestEqual(TEXT("The body keeps the keyword"), StripWhitespace(Bump->GetBodyText()), FString(TEXT("varLocal:int=0let:X:=1Y:=2setLocal+=2setCount+=Local")));
		TestTrue(*FString::Printf(TEXT("The let's lines sit under it: [%s]"), *Bump->GetBodyText()), Bump->GetBodyText().Contains(TEXT("let:\n")) && Bump->GetBodyText().Contains(TEXT("    X := 1\n")));
		const TSharedPtr<FVerseCodeModelExpr> Z = ParseExprOrFail(*this, *Bump, TEXT("Z := 3"));
		TestTrue(TEXT("Inserts into the let"), Z.IsValid() && LetBlock->InsertStatement(2, Z.ToSharedRef()));
		TestEqual(TEXT("The let renders with its keyword"), StripWhitespace(Bump->GetBodyText()), FString(TEXT("varLocal:int=0let:X:=1Y:=2Z:=3setLocal+=2setCount+=Local")));
		TestTrue(TEXT("The let comes back out"), Body->RemoveStatement(1) == Let);
	}

	// An emptied clause is written `{}` rather than as a bare `:` the parser refuses.
	const TSharedPtr<FVerseCodeModelExpr> Guarded = ParseExprOrFail(*this, *Bump, TEXT("if (Count > 0):\n    set Count += 1\nelse:\n    set Count -= 1"));
	FVerseCodeModelIfExpr* GuardedIf = CastNode<FVerseCodeModelIfExpr>(Guarded.Get());
	FVerseCodeModelBlockExpr* GuardedThen = GuardedIf != nullptr ? CastNode<FVerseCodeModelBlockExpr>(GuardedIf->GetMutableThen().Pin().Get()) : nullptr;
	FVerseCodeModelBlockExpr* GuardedElse = GuardedIf != nullptr ? CastNode<FVerseCodeModelBlockExpr>(GuardedIf->GetMutableElse().Pin().Get()) : nullptr;
	if (TestTrue(TEXT("An if with a then and an else block"), GuardedThen != nullptr && GuardedElse != nullptr))
	{
		TestTrue(TEXT("Inserts the if"), Body->InsertStatement(3, Guarded.ToSharedRef()));
		TestTrue(TEXT("Empties the then"), GuardedThen->RemoveStatement(0).IsValid());
		TestTrue(TEXT("Empties the else"), GuardedElse->RemoveStatement(0).IsValid());
		TestEqual(TEXT("Both clauses are written empty"), StripWhitespace(Guarded->ToVerseText()), FString(TEXT("if(Count>0){}else{}")));
		TestTrue(TEXT("The if comes back out"), Body->RemoveStatement(3) == Guarded);
	}

	// A string literal is written between quotes; a value with no spelling is refused.
	const TSharedPtr<FVerseCodeModelExpr> Assigned = ParseExprOrFail(*this, *Bump, TEXT("set Count = 1"));
	FVerseCodeModelAssignmentExpr* Assignment = CastNode<FVerseCodeModelAssignmentExpr>(Assigned.Get());
	FVerseCodeModelLiteralExpr* Literal = Assignment != nullptr ? CastNode<FVerseCodeModelLiteralExpr>(Assignment->GetMutableValue().Pin().Get()) : nullptr;
	if (TestTrue(TEXT("The assigned value is a literal"), Literal != nullptr))
	{
		TestTrue(TEXT("Takes a string"), Literal->SetValue(FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(TEXT("Hello"))));
		TestEqual(TEXT("Written in quotes"), Literal->ToVerseText(), FString(TEXT("\"Hello\"")));
		TestEqual(TEXT("The assignment follows"), StripWhitespace(Assigned->ToVerseText()), FString(TEXT("setCount=\"Hello\"")));
		TestFalse(TEXT("Refuses a float with no spelling"), Literal->SetValue(FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(std::numeric_limits<double>::infinity())));
		TestEqual(TEXT("The string stands"), Literal->ToVerseText(), FString(TEXT("\"Hello\"")));
	}

	// A name differing by case alone is a change: Verse tells the two apart.
	const TSharedPtr<FVerseCodeModelExpr> Defined = ParseExprOrFail(*this, *Bump, TEXT("Local2 := 1"));
	FVerseCodeModelDefinitionExpr* Definition = CastNode<FVerseCodeModelDefinitionExpr>(Defined.Get());
	if (TestTrue(TEXT("A definition"), Definition != nullptr))
	{
		TestTrue(TEXT("Renames by case"), Definition->SetName(TEXT("local2")));
		TestEqual(TEXT("The new case is written"), StripWhitespace(Defined->ToVerseText()), FString(TEXT("local2:=1")));
	}
	const TSharedPtr<FVerseCodeModelExpr> Named = ParseExprOrFail(*this, *Bump, TEXT("Count"));
	FVerseCodeModelIdentifierExpr* Identifier = CastNode<FVerseCodeModelIdentifierExpr>(Named.Get());
	if (TestTrue(TEXT("An identifier"), Identifier != nullptr))
	{
		TestTrue(TEXT("Renames by case"), Identifier->SetName(TEXT("count")));
		TestEqual(TEXT("The new case is written"), Named->ToVerseText(), FString(TEXT("count")));
	}

	// An opaque node changed in place keeps its text through a clone.
	const TSharedPtr<FVerseCodeModelExpr> Spawned = ParseExprOrFail(*this, *Bump, TEXT("spawn{Bump()}"));
	if (TestTrue(TEXT("A spawn is opaque"), CastNode<FVerseCodeModelOpaqueExpr>(Spawned.Get()) != nullptr))
	{
		TestTrue(TEXT("Takes a comment"), Spawned->SetPrefixComment(TEXT("Later")));
		TestEqual(TEXT("The clone writes the text"), StripWhitespace(Spawned->Clone()->ToVerseText()), FString(TEXT("spawn{Bump()}")));
	}

	// One node given twice is refused whole.
	const TSharedPtr<FVerseCodeModelExpr> Twice = ParseExprOrFail(*this, *Bump, TEXT("set Count += 7"));
	if (Twice.IsValid())
	{
		TestFalse(TEXT("Refuses the same node twice"), Body->InsertStatements(1, { Twice.ToSharedRef(), Twice.ToSharedRef() }));
		TestNull(TEXT("It stays detached"), Twice->GetParentNode());
		TestEqual(TEXT("Three statements still"), Body->GetStatements().Num(), 3);
	}

	// A callee changed in place has no path until the next build.
	FVerseCodeModelIfExpr* Handler = MutableStatement<FVerseCodeModelIfExpr>(*this, *ReceiveBody, 1, TEXT("OnReceive"));
	FVerseCodeModelDefinitionExpr* Binding = Handler != nullptr ? MutableStatement<FVerseCodeModelDefinitionExpr>(*this, *Handler->GetMutableConditions().Pin(), 2, TEXT("Conditions")) : nullptr;
	FVerseCodeModelInvocationExpr* FactoryCall = Binding != nullptr ? MutableAs<FVerseCodeModelInvocationExpr>(*this, Binding->GetMutableValue(), TEXT("The binding's value")) : nullptr;
	FVerseCodeModelIdentifierExpr* Callee = FactoryCall != nullptr ? MutableAs<FVerseCodeModelIdentifierExpr>(*this, FactoryCall->GetMutableCallee(), TEXT("The callee")) : nullptr;
	if (Callee != nullptr)
	{
		TestFalse(TEXT("Resolved before the edit"), FactoryCall->GetCalleeVersePath().ToString().IsEmpty());
		TestTrue(TEXT("Renames the callee"), Callee->SetName(TEXT("MakeC")));
		TestTrue(*FString::Printf(TEXT("The line follows: [%s]"), *OnReceive->GetBodyText()), StripWhitespace(OnReceive->GetBodyText()).Contains(TEXT("B:=Parent.MakeC[]")));
		TestTrue(TEXT("The callee path is gone"), FactoryCall->GetCalleeVersePath().ToString().IsEmpty());
		const TSharedRef<FVerseCodeModelExpr> CallClone = FactoryCall->Clone();
		const FVerseCodeModelInvocationExpr* ClonedCall = CastNode<FVerseCodeModelInvocationExpr>(&CallClone.Get());
		TestTrue(TEXT("A clone has none either"), ClonedCall != nullptr && ClonedCall->GetCalleeVersePath().ToString().IsEmpty());
	}

	return CompilesAgain(*this, Scope, TEXT("vcm_edit_child"), TEXT("After the edits"), [](const FTestScope&) {});
}

#endif // WITH_AUTOMATION_TESTS
