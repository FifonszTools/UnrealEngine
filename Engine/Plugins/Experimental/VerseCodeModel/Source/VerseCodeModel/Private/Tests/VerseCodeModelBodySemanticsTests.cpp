// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Api/VerseCodeModelText.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelAccess.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

#include <limits>

namespace VerseCodeModelBodySemanticsTestsPrivate
{

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;
using UE::VerseCodeModel::Tests::StripWhitespace;

/** Definitions at every distance a body reaches by name: own and inherited members, a sibling module, an enumeration, another class's members. */
const TCHAR* SemanticsSnippet = TEXT(R"(
	vcm_sem_result<public> := enum{Consume, Continue}

	vcm_sem_patterns<public> := module:
	    Pick<public>(X:int):int = X
	    vcm_sem_helper<public> := class:
	        Helper<public>:int = 0

	vcm_sem_leaves<public> := class:
	    Leaves<public>:[]int = array{}

	vcm_sem_base<public> := class<abstract>:
	    Count<public>:int = 0
	    Secret<private>:int = 1
	    Step<public>():void = {}

	vcm_sem_root<public> := class(vcm_sem_base):
	    Body<public>():void =
	        var Local:int = 0
	        set Local += 1
	        for (I := 0..2):
	            Step()
	        loop:
	            break
	    Make<public>():vcm_sem_leaves = vcm_sem_leaves{}

	vcm_sem_other<public> := class:
	    Hidden<private>:int = 2
	    Visible<public>:int = 3
)");

UE::Core::FVersePath TestPath(const TCHAR* RelativePath)
{
	return FTestScope::MakeTestVersePath(RelativePath);
}

TSharedPtr<FVerseCodeModelFunction> FindBodyFunction(FAutomationTestBase& Test, const FTestScope& Scope)
{
	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(Test, TEXT("vcm_sem_root"));
	const TSharedPtr<FVerseCodeModelFunction> Function = Class.IsValid() ? Class->GetMutableFunction(TEXT("Body")).Pin() : nullptr;
	Test.TestNotNull(TEXT("vcm_sem_root.Body is declared"), Function.Get());
	return Function;
}

/** Whether Text holds Lines one after another, each trimmed, so the body's indentation does not matter. */
bool HasConsecutiveLines(const FString& Text, const TArray<FString>& Lines)
{
	TArray<FString> TextLines;
	Text.ParseIntoArrayLines(TextLines, /*bCullEmpty*/ false);
	for (int32 Start = 0; Start + Lines.Num() <= TextLines.Num(); ++Start)
	{
		int32 Matched = 0;
		while (Matched < Lines.Num() && TextLines[Start + Matched].TrimStartAndEnd() == Lines[Matched])
		{
			++Matched;
		}
		if (Matched == Lines.Num())
		{
			return true;
		}
	}
	return false;
}

/** The regenerated source of vcm_sem_root compiles on its own. */
bool CompilesAgain(FAutomationTestBase& Test, const FTestScope& Scope, const TCHAR* What)
{
	FString Regenerated;
	if (!Scope.RegenerateSource(Test, TEXT("vcm_sem_root"), Regenerated))
	{
		return false;
	}

	const FTestScope Fresh(Regenerated);
	if (!Test.TestTrue(*FString::Printf(TEXT("%s: the regenerated source compiles"), What), Fresh.IsValid()))
	{
		Test.AddError(FString::Printf(TEXT("The regenerated source did not compile:\n%s"), *Regenerated));
		return false;
	}
	return true;
}

template <typename TExprClass>
TExprClass* MutableStatement(FAutomationTestBase& Test, FVerseCodeModelBlockExpr& Block, int32 Index)
{
	TExprClass* Typed = CastNode<TExprClass>(Block.GetMutableStatement(Index).Pin().Get());
	Test.TestNotNull(*FString::Printf(TEXT("Statement %d is a %s"), Index, LexToString(TExprClass::StaticKind)), Typed);
	return Typed;
}

} // namespace VerseCodeModelBodySemanticsTestsPrivate

// -----------------------------------------------------------------------------------------------------
// A name is spelled as the body's scope reaches it, and read only where access allows.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBodyMakeIdentifierTest, "System.VerseCodeModel.Body.MakeIdentifier", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBodyMakeIdentifierTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelBodySemanticsTestsPrivate;

	const FTestScope Scope(SemanticsSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelFunction> Body = FindBodyFunction(*this, Scope);
	if (!Body.IsValid())
	{
		return false;
	}

	// Spelling follows what the class's scope reaches by name; access is a separate question.
	const FVerseCodeModelText& Text = Scope.GetCodeModel().Text();
	const UE::Core::FVersePath Root = TestPath(TEXT("vcm_sem_root"));
	const auto Spelled = [&Text, &Root](const TCHAR* RelativePath) -> FString
	{
		const TOptional<FString> Spelling = Text.SpellReference(TestPath(RelativePath), Root);
		return Spelling.IsSet() ? Spelling.GetValue() : FString(TEXT("<unset>"));
	};
	TestEqual(TEXT("An inherited member is its name"), Spelled(TEXT("vcm_sem_base/Count")), FString(TEXT("Count")));
	TestEqual(TEXT("An own function is its name"), Spelled(TEXT("vcm_sem_root/Make")), FString(TEXT("Make")));
	TestEqual(TEXT("A class of the module is its name"), Spelled(TEXT("vcm_sem_leaves")), FString(TEXT("vcm_sem_leaves")));
	TestEqual(TEXT("A function of a sibling module is read through the module"), Spelled(TEXT("vcm_sem_patterns/Pick")), FString(TEXT("vcm_sem_patterns.Pick")));
	TestEqual(TEXT("An enumerator is read through its enumeration"), Spelled(TEXT("vcm_sem_result/Consume")), FString(TEXT("vcm_sem_result.Consume")));
	TestEqual(TEXT("A private inherited member spells, whatever access says"), Spelled(TEXT("vcm_sem_base/Secret")), FString(TEXT("Secret")));
	TestEqual(TEXT("A member of another class takes an instance"), Spelled(TEXT("vcm_sem_other/Visible")), FString(TEXT("<unset>")));
	TestEqual(TEXT("A member of a class in another module takes an instance"), Spelled(TEXT("vcm_sem_patterns/vcm_sem_helper/Helper")), FString(TEXT("<unset>")));
	TestEqual(TEXT("A path the program does not have spells nothing"), Spelled(TEXT("vcm_sem_nowhere")), FString(TEXT("<unset>")));

	TestTrue(TEXT("Reads a public inherited member"), Body->CanRead(TestPath(TEXT("vcm_sem_base/Count"))).bAllowed);
	const FVerseCodeModelAccessCheck Secret = Body->CanRead(TestPath(TEXT("vcm_sem_base/Secret")));
	TestTrue(TEXT("A private member of the superclass is refused with a reason"), !Secret.bAllowed && !Secret.Reason.IsEmpty());
	const FVerseCodeModelAccessCheck Unbuilt = Body->CanRead(TestPath(TEXT("vcm_sem_nowhere")));
	TestTrue(TEXT("A target the program lacks is allowed unverified"), Unbuilt.bAllowed && Unbuilt.bUnverified);

	TestFalse(TEXT("A refused read makes no identifier"), Body->MakeIdentifier(TestPath(TEXT("vcm_sem_base/Secret"))).IsValid());
	TestFalse(TEXT("A member of another class makes no identifier"), Body->MakeIdentifier(TestPath(TEXT("vcm_sem_other/Visible"))).IsValid());
	const TSharedPtr<FVerseCodeModelIdentifierExpr> Unverified = Body->MakeIdentifier(TestPath(TEXT("vcm_sem_nowhere")));
	TestTrue(TEXT("A target the program lacks is spelled by its simple name"), Unverified.IsValid() && Unverified->ToVerseText() == TEXT("vcm_sem_nowhere"));
	const TSharedPtr<FVerseCodeModelIdentifierExpr> Inherited = Body->MakeIdentifier(TestPath(TEXT("vcm_sem_base/Count")));
	TestTrue(TEXT("An inherited member is made as a bare name"), Inherited.IsValid() && Inherited->ToVerseText() == TEXT("Count") && !Inherited->GetContext().IsValid());
	const TSharedPtr<FVerseCodeModelIdentifierExpr> Own = Body->MakeIdentifier(TestPath(TEXT("vcm_sem_root/Make")));
	TestTrue(TEXT("An own function is made as a bare name"), Own.IsValid() && Own->ToVerseText() == TEXT("Make") && !Own->GetContext().IsValid());

	const TSharedPtr<FVerseCodeModelIdentifierExpr> Pick = Body->MakeIdentifier(TestPath(TEXT("vcm_sem_patterns/Pick")));
	if (TestTrue(TEXT("Pick is made"), Pick.IsValid()))
	{
		TestEqual(TEXT("Named by its leaf"), Pick->GetName(), FName(TEXT("Pick")));
		const TSharedPtr<const FVerseCodeModelExpr> Context = Pick->GetContext().Pin();
		TestTrue(TEXT("Read through the module"), Context.IsValid() && Context->IsA<FVerseCodeModelIdentifierExpr>() && Context->ToVerseText() == TEXT("vcm_sem_patterns"));
		TestEqual(TEXT("Spelled whole"), Pick->ToVerseText(), FString(TEXT("vcm_sem_patterns.Pick")));
		TestEqual(TEXT("No referent until a build"), Pick->GetReferentKind(), EVerseCodeModelReferentKind::Unresolved);
		TestNull(TEXT("Detached"), Pick->GetParentNode());
	}

	// Into the body, as a client building from parts does.
	const TSharedPtr<FVerseCodeModelBlockExpr> Block = Body->GetMutableBody().Pin();
	const TSharedPtr<FVerseCodeModelIdentifierExpr> Consume = Body->MakeIdentifier(TestPath(TEXT("vcm_sem_result/Consume")));
	if (!TestTrue(TEXT("The body is a tree"), Block.IsValid()) || !Pick.IsValid() || !TestTrue(TEXT("Consume is made"), Consume.IsValid()))
	{
		return false;
	}

	TArray<TSharedRef<FVerseCodeModelExpr>> Arguments;
	Arguments.Add(FVerseCodeModelExpr::Make<FVerseCodeModelIdentifierExpr>(FName(TEXT("Local"))));
	const TSharedRef<FVerseCodeModelExpr> Call = FVerseCodeModelExpr::Make<FVerseCodeModelInvocationExpr>(Pick.ToSharedRef(), MoveTemp(Arguments), EVerseCodeModelBracketing::Round);
	const TSharedRef<FVerseCodeModelExpr> Target = FVerseCodeModelExpr::Make<FVerseCodeModelIdentifierExpr>(FName(TEXT("Local")));
	TestTrue(TEXT("The call is inserted"), Block->InsertStatement(2, FVerseCodeModelExpr::Make<FVerseCodeModelAssignmentExpr>(FString(TEXT("=")), Target, Call)));
	TestTrue(TEXT("The enumerator is inserted"), Block->InsertStatement(3, FVerseCodeModelExpr::Make<FVerseCodeModelDefinitionExpr>(FName(TEXT("R")), false, FString(), Consume)));
	const FString BodyText = StripWhitespace(Body->GetBodyText());
	TestTrue(TEXT("The body spells both"), BodyText.Contains(TEXT("setLocal=vcm_sem_patterns.Pick(Local)")) && BodyText.Contains(TEXT("R:=vcm_sem_result.Consume")));
	CompilesAgain(*this, Scope, TEXT("MakeIdentifier"));
	return true;
}

// -----------------------------------------------------------------------------------------------------
// An archetype is made only of a class the body may construct, spelled as a name is.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBodyMakeArchetypeTest, "System.VerseCodeModel.Body.MakeArchetype", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBodyMakeArchetypeTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelBodySemanticsTestsPrivate;

	const FTestScope Scope(SemanticsSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelFunction> Body = FindBodyFunction(*this, Scope);
	const TSharedPtr<FVerseCodeModelBlockExpr> Block = Body.IsValid() ? Body->GetMutableBody().Pin() : nullptr;
	if (!TestTrue(TEXT("The body is a tree"), Block.IsValid()))
	{
		return false;
	}

	TestFalse(TEXT("An abstract class is not constructed"), Body->MakeArchetype(TestPath(TEXT("vcm_sem_base"))).IsValid());
	const FVerseCodeModelAccessCheck Abstract = Body->CanConstruct(TestPath(TEXT("vcm_sem_base")));
	TestTrue(TEXT("CanConstruct says why"), !Abstract.bAllowed && Abstract.Reason.Contains(TEXT("abstract")));

	const TSharedPtr<FVerseCodeModelArchetypeExpr> Leaves = Body->MakeArchetype(TestPath(TEXT("vcm_sem_leaves")));
	if (!TestTrue(TEXT("A class of the module is constructed"), Leaves.IsValid()))
	{
		return false;
	}
	TestEqual(TEXT("Spelled by its name"), Leaves->GetTypeText(), FString(TEXT("vcm_sem_leaves")));
	TestFalse(TEXT("No type path until a build"), Leaves->GetTypeVersePath().IsValid());
	TestEqual(TEXT("Empty braces"), Leaves->ToVerseText(), FString(TEXT("vcm_sem_leaves{}")));
	const TSharedPtr<FVerseCodeModelExpr> Elements = Body->ParseExpr(TEXT("array{1, 2}"));
	TestTrue(TEXT("An argument is set while detached"), Elements.IsValid() && Leaves->SetArgument(TEXT("Leaves"), Elements.ToSharedRef()));
	TestEqual(TEXT("Rendered with it"), StripWhitespace(Leaves->ToVerseText()), FString(TEXT("vcm_sem_leaves{Leaves:=array{1,2}}")));

	const TSharedPtr<FVerseCodeModelArchetypeExpr> Helper = Body->MakeArchetype(TestPath(TEXT("vcm_sem_patterns/vcm_sem_helper")));
	TestTrue(TEXT("A class of a sibling module is read through the module"), Helper.IsValid() && Helper->GetTypeText() == TEXT("vcm_sem_patterns.vcm_sem_helper"));

	TestTrue(TEXT("Inserted as a definition's value"), Block->InsertStatement(Block->GetStatements().Num(), FVerseCodeModelExpr::Make<FVerseCodeModelDefinitionExpr>(FName(TEXT("L")), false, FString(), Leaves)));
	TestTrue(TEXT("Inserted from the sibling module"), Helper.IsValid() && Block->InsertStatement(Block->GetStatements().Num(), FVerseCodeModelExpr::Make<FVerseCodeModelDefinitionExpr>(FName(TEXT("H")), false, FString(), Helper)));
	const FString BodyText = StripWhitespace(Body->GetBodyText());
	TestTrue(TEXT("The body spells them"), BodyText.Contains(TEXT("L:=vcm_sem_leaves{Leaves:=array{1,2}}")) && BodyText.Contains(TEXT("H:=vcm_sem_patterns.vcm_sem_helper{}")));
	CompilesAgain(*this, Scope, TEXT("MakeArchetype"));
	return true;
}

// -----------------------------------------------------------------------------------------------------
// A literal's value edits through its own setter, and the function sees it or refuses it.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBodyLiteralValueEditTest, "System.VerseCodeModel.Body.LiteralValueEdit", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBodyLiteralValueEditTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelBodySemanticsTestsPrivate;

	const FTestScope Scope(SemanticsSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelFunction> Body = FindBodyFunction(*this, Scope);
	const TSharedPtr<FVerseCodeModelBlockExpr> Block = Body.IsValid() ? Body->GetMutableBody().Pin() : nullptr;
	if (!TestTrue(TEXT("The body is a tree"), Block.IsValid()))
	{
		return false;
	}

	FVerseCodeModelAssignmentExpr* Bump = MutableStatement<FVerseCodeModelAssignmentExpr>(*this, *Block, 1);
	FVerseCodeModelLiteralExpr* Literal = Bump != nullptr ? CastNode<FVerseCodeModelLiteralExpr>(Bump->GetMutableValue().Pin().Get()) : nullptr;
	FVerseCodeModelIntValue* One = Literal != nullptr ? CastNode<FVerseCodeModelIntValue>(Literal->GetMutableValue().Pin().Get()) : nullptr;
	if (!TestNotNull(TEXT("set Local += 1 holds an int literal"), One))
	{
		return false;
	}

	TestTrue(TEXT("The int is set through its own setter"), One->SetValue(5).bOk);
	TestTrue(TEXT("The body spells it"), StripWhitespace(Body->GetBodyText()).Contains(TEXT("setLocal+=5")));
	TestTrue(TEXT("The literal reads modified"), Literal->IsModified());
	TestFalse(TEXT("With no original of its own"), Literal->GetOriginal().IsValid());
	TestTrue(TEXT("The value keeps its original"), One->GetOriginal().IsValid() && One->IsModified());
	TestTrue(TEXT("The function is rewritten"), Body->IsModified());
	CompilesAgain(*this, Scope, TEXT("LiteralValueEdit"));

	TestTrue(TEXT("Set back"), One->SetValue(1).bOk);
	TestFalse(TEXT("The literal is no longer modified"), Literal->IsModified());
	TestTrue(TEXT("The body spells the source again"), StripWhitespace(Body->GetBodyText()).Contains(TEXT("setLocal+=1")));
	TestTrue(TEXT("The same value is not a change"), One->SetValue(1) && !One->IsModified());

	// A value with no spelling is refused and put back, on a detached literal as in a body.
	const TSharedPtr<FVerseCodeModelExpr> Half = Body->ParseExpr(TEXT("X := 0.5"));
	FVerseCodeModelDefinitionExpr* Definition = CastNode<FVerseCodeModelDefinitionExpr>(Half.Get());
	FVerseCodeModelLiteralExpr* HalfLiteral = Definition != nullptr ? CastNode<FVerseCodeModelLiteralExpr>(Definition->GetMutableValue().Pin().Get()) : nullptr;
	FVerseCodeModelFloatValue* Float = HalfLiteral != nullptr ? CastNode<FVerseCodeModelFloatValue>(HalfLiteral->GetMutableValue().Pin().Get()) : nullptr;
	if (!TestNotNull(TEXT("X := 0.5 holds a float literal"), Float))
	{
		return false;
	}
	TestFalse(TEXT("A float with no spelling is refused"), Float->SetValue(std::numeric_limits<double>::infinity()).bOk);
	TestEqual(TEXT("The value stands"), Float->GetValue(), 0.5);
	TestFalse(TEXT("Nothing was kept as original"), Float->GetOriginal().IsValid());
	TestTrue(TEXT("A finite one is taken"), Float->SetValue(1.5).bOk);
	TestEqual(TEXT("The definition spells it"), Half->ToVerseText(), FString(TEXT("X := 1.5")));

	TArray<TSharedRef<FVerseCodeModelValue>> Elements;
	Elements.Add(FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(1));
	const TSharedRef<FVerseCodeModelValue> Array = FVerseCodeModelValue::Make<FVerseCodeModelArrayValue>(
		MoveTemp(Elements), FVerseCodeModelDefaultValue(FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(0)));
	TestFalse(TEXT("A composite value is refused"), HalfLiteral->SetValue(Array));
	TestEqual(TEXT("The literal keeps its value"), Half->ToVerseText(), FString(TEXT("X := 1.5")));

	const TSharedPtr<FVerseCodeModelExpr> Quoted = Body->ParseExpr(TEXT(R"(S := "a\"b\{c\}")"));
	FVerseCodeModelDefinitionExpr* QuotedDefinition = CastNode<FVerseCodeModelDefinitionExpr>(Quoted.Get());
	FVerseCodeModelLiteralExpr* QuotedLiteral = QuotedDefinition != nullptr ? CastNode<FVerseCodeModelLiteralExpr>(QuotedDefinition->GetMutableValue().Pin().Get()) : nullptr;
	FVerseCodeModelStringValue* String = QuotedLiteral != nullptr ? CastNode<FVerseCodeModelStringValue>(QuotedLiteral->GetMutableValue().Pin().Get()) : nullptr;
	if (!TestNotNull(TEXT("S holds a string literal"), String))
	{
		return false;
	}
	TestEqual(TEXT("A string is held decoded"), String->GetValue(), FString(TEXT(R"(a"b{c})")));
	TestTrue(TEXT("Set with characters Verse escapes"), String->SetValue(TEXT(R"(x"y\z{w}#v)")).bOk);
	TestEqual(TEXT("Written escaped"), Quoted->ToVerseText(), FString(TEXT(R"(S := "x\"y\\z\{w\}\#v")")));
	const TSharedPtr<FVerseCodeModelExpr> Reread = Body->ParseExpr(Quoted->ToVerseText());
	const FVerseCodeModelDefinitionExpr* RereadDefinition = CastNode<FVerseCodeModelDefinitionExpr>(Reread.Get());
	const FVerseCodeModelLiteralExpr* RereadLiteral = RereadDefinition != nullptr ? CastNode<FVerseCodeModelLiteralExpr>(RereadDefinition->GetValue().Pin().Get()) : nullptr;
	const FVerseCodeModelStringValue* RereadString = RereadLiteral != nullptr ? CastNode<FVerseCodeModelStringValue>(RereadLiteral->GetValue().Pin().Get()) : nullptr;
	TestTrue(TEXT("Read back as set"), RereadString != nullptr && RereadString->GetValue() == TEXT(R"(x"y\z{w}#v)"));
	TestTrue(TEXT("Into the body"), Block->InsertStatement(2, Quoted.ToSharedRef()));
	CompilesAgain(*this, Scope, TEXT("String escapes"));

	// Text written over the body lets go of the tree; Block still holds it, so its nodes outlive that as detached ones.
	TestTrue(TEXT("The body text is replaced"), Body->SetBodyText(TEXT("var Local:int = 0\nset Local += 2")));
	TestNull(TEXT("The old tree is let go"), Block->GetParentNode());
	TestTrue(TEXT("A literal of the old tree edits as a detached one"), One->SetValue(9).bOk);
	const FString NewBodyText = StripWhitespace(Body->GetBodyText());
	TestTrue(TEXT("Without reaching the body"), NewBodyText.Contains(TEXT("setLocal+=2")) && !NewBodyText.Contains(TEXT("9")));
	return true;
}

// -----------------------------------------------------------------------------------------------------
// A loop changes form, keeping its filters for the form that needs them.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBodyModifyLoopTest, "System.VerseCodeModel.Body.Modify.Loop", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBodyModifyLoopTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelBodySemanticsTestsPrivate;

	const FTestScope Scope(SemanticsSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelFunction> Body = FindBodyFunction(*this, Scope);
	const TSharedPtr<FVerseCodeModelBlockExpr> Block = Body.IsValid() ? Body->GetMutableBody().Pin() : nullptr;
	if (!TestTrue(TEXT("The body is a tree"), Block.IsValid()))
	{
		return false;
	}

	FVerseCodeModelLoopExpr* For = MutableStatement<FVerseCodeModelLoopExpr>(*this, *Block, 2);
	FVerseCodeModelLoopExpr* Loop = MutableStatement<FVerseCodeModelLoopExpr>(*this, *Block, 3);
	if (For == nullptr || Loop == nullptr || !TestEqual(TEXT("A for"), For->GetForm(), EVerseCodeModelLoopForm::For) || !TestEqual(TEXT("A loop"), Loop->GetForm(), EVerseCodeModelLoopForm::Loop))
	{
		return false;
	}

	TestTrue(TEXT("A for becomes a loop"), For->SetForm(EVerseCodeModelLoopForm::Loop));
	TestEqual(TEXT("Rendered as a loop"), StripWhitespace(For->ToVerseText()), FString(TEXT("loop:Step()")));
	const TSharedPtr<const FVerseCodeModelBlockExpr> ForFilters = For->GetFilters().Pin();
	TestTrue(TEXT("The filters are kept, out of the walk"), ForFilters.IsValid() && ForFilters->GetStatements().Num() == 1 && For->FindAll<FVerseCodeModelBlockExpr>().Num() == 1);
	TestTrue(TEXT("And back"), For->SetForm(EVerseCodeModelLoopForm::For));
	TestEqual(TEXT("Rendered as a for again"), StripWhitespace(For->ToVerseText()), FString(TEXT("for(I:=0..2):Step()")));
	TestTrue(TEXT("A for becomes a first"), For->SetForm(EVerseCodeModelLoopForm::First));
	TestEqual(TEXT("Rendered as a first"), StripWhitespace(For->ToVerseText()), FString(TEXT("first(I:=0..2):Step()")));
	TestTrue(TEXT("Back to a for"), For->SetForm(EVerseCodeModelLoopForm::For));
	TestTrue(TEXT("The body spells the for"), StripWhitespace(Body->GetBodyText()).Contains(TEXT("for(I:=0..2):Step()")));

	TestFalse(TEXT("A loop with no filter cannot be a for"), Loop->SetForm(EVerseCodeModelLoopForm::For));
	const TSharedPtr<FVerseCodeModelBlockExpr> Filters = Loop->GetMutableFilters().Pin();
	const TSharedPtr<FVerseCodeModelExpr> Filter = Body->ParseExpr(TEXT("J := 0..1"));
	TestTrue(TEXT("A filter goes in while it is a loop"), Filters.IsValid() && Filter.IsValid() && Filters->InsertStatement(0, Filter.ToSharedRef()));
	TestEqual(TEXT("A loop renders without it"), StripWhitespace(Loop->ToVerseText()), FString(TEXT("loop:break")));
	TestTrue(TEXT("With a filter it becomes a for"), Loop->SetForm(EVerseCodeModelLoopForm::For));
	TestEqual(TEXT("Rendered with the filter"), StripWhitespace(Loop->ToVerseText()), FString(TEXT("for(J:=0..1):break")));
	TestTrue(TEXT("Back to a loop"), Loop->SetForm(EVerseCodeModelLoopForm::Loop));
	CompilesAgain(*this, Scope, TEXT("Modify.Loop"));
	return true;
}

// -----------------------------------------------------------------------------------------------------
// A comment above a statement is read from text, carried by a clone, and written back as `#` lines.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBodyCommentTest, "System.VerseCodeModel.Body.Comment", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBodyCommentTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelBodySemanticsTestsPrivate;

	const FTestScope Scope(SemanticsSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelFunction> Body = FindBodyFunction(*this, Scope);
	const TSharedPtr<FVerseCodeModelBlockExpr> Block = Body.IsValid() ? Body->GetMutableBody().Pin() : nullptr;
	if (!TestTrue(TEXT("The body is a tree"), Block.IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelExpr> Noted = Body->ParseExpr(TEXT("# Before stepping\nStep()"));
	if (!TestTrue(TEXT("Commented text parses"), Noted.IsValid()))
	{
		return false;
	}
	TestEqual(TEXT("The comment is read off the text"), Noted->GetPrefixComment(), FString(TEXT("Before stepping")));
	TestEqual(TEXT("The statement's text is its own"), Noted->GetSourceText(), FString(TEXT("Step()")));
	TestEqual(TEXT("A clone keeps the comment"), Noted->Clone()->GetPrefixComment(), FString(TEXT("Before stepping")));

	TestTrue(TEXT("Inserted"), Block->InsertStatement(2, Noted.ToSharedRef()));
	TestTrue(TEXT("Written above the statement"), StripWhitespace(Body->GetBodyText()).Contains(TEXT("#BeforesteppingStep()")));
	TestTrue(TEXT("Two lines go in"), Noted->SetPrefixComment(TEXT("First\nSecond")));
	TestTrue(TEXT("Each on a line of its own"), HasConsecutiveLines(Body->GetBodyText(), { TEXT("# First"), TEXT("# Second"), TEXT("Step()") }));
	TestEqual(TEXT("The statement carries it"), Block->GetStatements()[2].Pin()->GetPrefixComment(), FString(TEXT("First\nSecond")));
	TestTrue(TEXT("A bare CR ends a line"), Noted->SetPrefixComment(TEXT("Third\rFourth")));
	TestEqual(TEXT("Held as LF"), Noted->GetPrefixComment(), FString(TEXT("Third\nFourth")));
	TestTrue(TEXT("Each CR line is a comment"), HasConsecutiveLines(Body->GetBodyText(), { TEXT("# Third"), TEXT("# Fourth"), TEXT("Step()") }));
	TestTrue(TEXT("So is each CRLF line"), Noted->SetPrefixComment(TEXT("Fifth\r\nSixth")) && Noted->GetPrefixComment() == TEXT("Fifth\nSixth"));
	CompilesAgain(*this, Scope, TEXT("Comment with line ends"));
	TestTrue(TEXT("Cleared"), Noted->SetPrefixComment(FString()));
	TestFalse(TEXT("No comment is left"), Body->GetBodyText().Contains(TEXT("#")));
	CompilesAgain(*this, Scope, TEXT("Comment"));
	return true;
}

// -----------------------------------------------------------------------------------------------------
// A class no build has seen, added or generated, spells from its module and inherits through the model.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBodyMakeIdentifierUnbuiltTest, "System.VerseCodeModel.Body.UnbuiltContext.MakeIdentifier", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBodyMakeIdentifierUnbuiltTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelBodySemanticsTestsPrivate;

	const FTestScope Scope(SemanticsSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath FreshPath = TestPath(TEXT("vcm_sem_fresh"));
	const TSharedPtr<FVerseCodeModelClass> Fresh = CodeModel.AddClass(FreshPath).Pin();
	if (!TestNotNull(TEXT("The class is added"), Fresh.Get()) || !TestTrue(TEXT("It extends vcm_sem_base"), Fresh->AddSupertype(TestPath(TEXT("vcm_sem_base"))).bOk))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelFunction> Step = Fresh->RequestFunctionOverride(TEXT("Step")).Pin();
	if (!TestNotNull(TEXT("Step is overridden"), Step.Get()))
	{
		return false;
	}

	const TOptional<FString> Count = CodeModel.Text().SpellReference(TestPath(TEXT("vcm_sem_base/Count")), FreshPath);
	TestEqual(TEXT("An inherited member is its name"), Count.Get(FString(TEXT("<unset>"))), FString(TEXT("Count")));
	const TSharedPtr<FVerseCodeModelIdentifierExpr> MadeCount = Step->MakeIdentifier(TestPath(TEXT("vcm_sem_base/Count")));
	TestTrue(TEXT("An inherited member is made"), MadeCount.IsValid() && MadeCount->ToVerseText() == TEXT("Count"));
	const TSharedPtr<FVerseCodeModelIdentifierExpr> Pick = Step->MakeIdentifier(TestPath(TEXT("vcm_sem_patterns/Pick")));
	TestTrue(TEXT("A function of a sibling module is read through the module"), Pick.IsValid() && Pick->ToVerseText() == TEXT("vcm_sem_patterns.Pick"));
	TestFalse(TEXT("A member of an unrelated class still takes an instance"), Step->MakeIdentifier(TestPath(TEXT("vcm_sem_other/Visible"))).IsValid());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBodyMakeIdentifierGeneratedTest, "System.VerseCodeModel.Body.GeneratedContext.MakeIdentifier", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBodyMakeIdentifierGeneratedTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelBodySemanticsTestsPrivate;

	const FTestScope Scope(SemanticsSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Generated = CodeModel.AddGeneratedClass(TestPath(TEXT("vcm_sem_generated"))).Pin();
	if (!TestNotNull(TEXT("The class is generated"), Generated.Get()) || !TestTrue(TEXT("It extends vcm_sem_base"), Generated->AddSupertype(TestPath(TEXT("vcm_sem_base"))).bOk))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelFunction> Step = Generated->RequestFunctionOverride(TEXT("Step")).Pin();
	if (!TestNotNull(TEXT("Step is overridden"), Step.Get()))
	{
		return false;
	}

	const FVerseCodeModelAccessCheck Access = Step->CanRead(TestPath(TEXT("vcm_sem_patterns/Pick")));
	TestTrue(TEXT("A read from a generated class is unverified"), Access.bAllowed && Access.bUnverified);
	const TSharedPtr<FVerseCodeModelIdentifierExpr> Pick = Step->MakeIdentifier(TestPath(TEXT("vcm_sem_patterns/Pick")));
	TestTrue(TEXT("A target the program has is still read through its module"), Pick.IsValid() && Pick->ToVerseText() == TEXT("vcm_sem_patterns.Pick"));
	const TSharedPtr<FVerseCodeModelIdentifierExpr> Nowhere = Step->MakeIdentifier(TestPath(TEXT("vcm_sem_nowhere")));
	TestTrue(TEXT("A target the program lacks is its simple name"), Nowhere.IsValid() && Nowhere->ToVerseText() == TEXT("vcm_sem_nowhere"));
	const TSharedPtr<FVerseCodeModelArchetypeExpr> Helper = Step->MakeArchetype(TestPath(TEXT("vcm_sem_patterns/vcm_sem_helper")));
	TestTrue(TEXT("An archetype type is read through its module"), Helper.IsValid() && Helper->GetTypeText() == TEXT("vcm_sem_patterns.vcm_sem_helper"));
	return true;
}

// -----------------------------------------------------------------------------------------------------
// A `using` line brings a module's definitions into reach by their simple names.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBodySpellReferenceUsingTest, "System.VerseCodeModel.Body.SpellReference.Using", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBodySpellReferenceUsingTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelBodySemanticsTestsPrivate;

	UE::Core::FVersePath ColorPath;
	if (!TestTrue(TEXT("The color path parses"), UE::Core::FVersePath::TryMake(ColorPath, TEXT("/Verse.org/Colors/color"))))
	{
		return false;
	}

	{
		const FTestScope Scope(TEXT(R"(
			using {/Verse.org/Colors}

			vcm_use_root<public> := class:
			    Tint<public>():void = {}
		)"));
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TOptional<FString> Spelled = Scope.GetCodeModel().Text().SpellReference(ColorPath, TestPath(TEXT("vcm_use_root")));
		TestEqual(TEXT("A type the file uses is its name"), Spelled.Get(FString(TEXT("<unset>"))), FString(TEXT("color")));
	}

	const FTestScope Scope(SemanticsSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	TestFalse(TEXT("Without the using, a domain's module is not reached"), Scope.GetCodeModel().Text().SpellReference(ColorPath, TestPath(TEXT("vcm_sem_root"))).IsSet());
	return true;
}

// -----------------------------------------------------------------------------------------------------
// A bare name is used only when it means the target alone; two used modules sharing it need a qualifier.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBodySpellReferenceAmbiguousTest, "System.VerseCodeModel.Body.SpellReference.Ambiguous", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBodySpellReferenceAmbiguousTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelBodySemanticsTestsPrivate;

	const FTestScope Scope(TEXT(R"(
		vcm_amb_a<public> := module:
		    Shared<public>():int = 1
		    OnlyA<public>():int = 2

		vcm_amb_b<public> := module:
		    Shared<public>():int = 3

		vcm_amb_user<public> := module:
		    using {vcm_amb_a}
		    using {vcm_amb_b}
		    vcm_amb_root<public> := class:
		        Body<public>():void = {}
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FVerseCodeModelText& Text = Scope.GetCodeModel().Text();
	const UE::Core::FVersePath Root = TestPath(TEXT("vcm_amb_user/vcm_amb_root"));
	TestEqual(TEXT("A name one used module has is bare"), Text.SpellReference(TestPath(TEXT("vcm_amb_a/OnlyA")), Root).Get(FString(TEXT("<unset>"))), FString(TEXT("OnlyA")));
	TestEqual(TEXT("A name two used modules share is qualified"), Text.SpellReference(TestPath(TEXT("vcm_amb_a/Shared")), Root).Get(FString(TEXT("<unset>"))), FString(TEXT("vcm_amb_a.Shared")));
	TestEqual(TEXT("Whichever module it is"), Text.SpellReference(TestPath(TEXT("vcm_amb_b/Shared")), Root).Get(FString(TEXT("<unset>"))), FString(TEXT("vcm_amb_b.Shared")));
	return true;
}

// -----------------------------------------------------------------------------------------------------
// A domain sits right under the program, and no identifier spells one.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBodySpellReferenceDomainTest, "System.VerseCodeModel.Body.SpellReference.Domain", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBodySpellReferenceDomainTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelBodySemanticsTestsPrivate;

	const FTestScope Scope(SemanticsSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	UE::Core::FVersePath DomainPath;
	if (!TestTrue(TEXT("The domain path parses"), UE::Core::FVersePath::TryMake(DomainPath, TEXT("/Verse.org"))))
	{
		return false;
	}
	TestFalse(TEXT("A domain is never spelled"), Scope.GetCodeModel().Text().SpellReference(DomainPath, TestPath(TEXT("vcm_sem_root"))).IsSet());
	const TSharedPtr<FVerseCodeModelFunction> Body = FindBodyFunction(*this, Scope);
	TestTrue(TEXT("Nor made as an identifier"), Body.IsValid() && !Body->MakeIdentifier(DomainPath).IsValid());
	return true;
}

#endif // WITH_AUTOMATION_TESTS
