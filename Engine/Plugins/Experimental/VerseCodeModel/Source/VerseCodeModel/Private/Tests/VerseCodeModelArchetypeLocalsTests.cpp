// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "VerseCodeModelTestScope.h"

namespace VerseCodeModelArchetypeLocalsTestsPrivate
{

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;
using UE::VerseCodeModel::Tests::EVerseCodeModelTestRoot;

// Kept verbatim from the text it was taken from, header comments included: the regeneration check compares against it.
const TCHAR* IdleRunText = TEXT(R"(# profile: uaf-tree/1
# Raised from /Game/Anim/IdleRun. Do not edit this header.
# Variables: LeanAlpha:float. Shared: /Game/Anim/Locomotion (Speed:float)
IdleRun := class<final>(anim_tree):
    Tree<override>():anim_node =
        Idle := sequence_player:
            Sequence := asset("/Game/Anim/Idle_Loop")
        Run := sequence_player:
            Sequence := asset("/Game/Anim/Run_Fwd")
        Lean := sequence_player:
            Sequence := asset("/Game/Anim/Lean_MS")
        Blend := two_way_blend:
            InputA := Idle
            InputB := Run
            Alpha := BindVariable(float, asset("/Game/Anim/Locomotion"), "Speed")
        Additive := apply_additive:
            BaseNode := Blend
            AdditiveNode := Lean
            AdditiveWeight := constant(float){Value := 0.5}
        Additive
)");

const TCHAR* VocabularyText = TEXT(R"(anim_node<public> := class<abstract><computes>{}

empty_node<public> := class<computes>(anim_node){}

asset_ref<public> := class<computes>:
    Path<public>:string = ""

asset<public>(InPath:string)<computes>:asset_ref = asset_ref{Path := InPath}

bindable<public>(t:type) := class<abstract><computes>{}

constant<public>(t:type) := class<computes>(bindable(t)):
    Value<public>:t

variable_binding<public>(t:type) := class<computes>(bindable(t)):
    Owner<public>:any = false
    Variable<public>:string = ""

BindVariable<public>(t:type, InOwner:any, InVariable:string)<computes>:bindable(t) =
    variable_binding(t){Owner := InOwner, Variable := InVariable}

anim_tree<public> := class<abstract>:
    Tree<public>():anim_node

sequence_player<public> := class<computes>(anim_node):
    Sequence<public>:asset_ref = asset_ref{}

two_way_blend<public> := class<computes>(anim_node):
    InputA<public>:anim_node = empty_node{}
    InputB<public>:anim_node = empty_node{}
    Alpha<public>:bindable(float) = constant(float){Value := 0.0}

apply_additive<public> := class<computes>(anim_node):
    BaseNode<public>:anim_node = empty_node{}
    AdditiveNode<public>:anim_node = empty_node{}
    AdditiveWeight<public>:bindable(float) = constant(float){Value := 1.0}
)");

// Only code under an Epic prefix may subclass `attribute`: the scope using it is rooted there.
const TCHAR* DisabledAttributeText = TEXT(R"(
@attribscope_data
disabled<public> := class<computes>(attribute){}
)");

TSharedPtr<FVerseCodeModelBlockExpr> FindTreeBody(FAutomationTestBase& Test, const FTestScope& Scope, TSharedPtr<FVerseCodeModelFunction>& OutTree)
{
	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(Test, TEXT("IdleRun"));
	OutTree = Class.IsValid() ? Class->GetMutableFunction(TEXT("Tree")).Pin() : nullptr;
	TSharedPtr<FVerseCodeModelBlockExpr> Body = OutTree.IsValid() ? OutTree->GetMutableBody().Pin() : nullptr;
	Test.TestTrue(TEXT("IdleRun.Tree has a body tree"), Body.IsValid());
	return Body;
}

int32 CountOpaque(const FVerseCodeModelNode& Node, TArray<FString>& OutTexts)
{
	int32 Count = 0;
	if (Node.GetNodeKind() == EVerseCodeModelNodeKind::Opaque)
	{
		OutTexts.Add(static_cast<const FVerseCodeModelExpr&>(Node).ToVerseText());
		++Count;
	}
	TArray<const FVerseCodeModelNode*> Children;
	Node.GetChildNodes(Children);
	for (const FVerseCodeModelNode* Child : Children)
	{
		Count += CountOpaque(*Child, OutTexts);
	}
	return Count;
}

FVerseCodeModelArchetypeExpr* ArchetypeLocal(FAutomationTestBase& Test, FVerseCodeModelBlockExpr& Body, int32 Index, const TCHAR* ExpectedName, const TCHAR* ExpectedType)
{
	FVerseCodeModelDefinitionExpr* Definition = CastNode<FVerseCodeModelDefinitionExpr>(Body.GetMutableStatement(Index).Pin().Get());
	if (!Test.TestNotNull(*FString::Printf(TEXT("Statement %d is a definition"), Index), Definition))
	{
		return nullptr;
	}
	Test.TestEqual(*FString::Printf(TEXT("Statement %d defines"), Index), Definition->GetName(), FName(ExpectedName));

	FVerseCodeModelArchetypeExpr* Archetype = CastNode<FVerseCodeModelArchetypeExpr>(Definition->GetMutableValue().Pin().Get());
	if (!Test.TestNotNull(*FString::Printf(TEXT("%s's value is an archetype"), ExpectedName), Archetype))
	{
		const TSharedPtr<FVerseCodeModelExpr> Value = Definition->GetMutableValue().Pin();
		Test.AddInfo(FString::Printf(TEXT("FINDING: %s's value reads as %s"), ExpectedName, Value.IsValid() ? LexToString(Value->GetNodeKind()) : TEXT("nothing")));
		return nullptr;
	}
	Test.TestEqual(*FString::Printf(TEXT("%s's type text"), ExpectedName), Archetype->GetTypeText(), FString(ExpectedType));
	Test.AddInfo(FString::Printf(TEXT("FINDING: %s is %s, type path '%s'"), ExpectedName, *Archetype->GetTypeText(), *Archetype->GetTypeVersePath().ToString()));
	return Archetype;
}

FVerseCodeModelExpr* Argument(FAutomationTestBase& Test, FVerseCodeModelArchetypeExpr& Archetype, const TCHAR* Name)
{
	FVerseCodeModelExpr* Value = Archetype.FindMutableArgument(FName(Name)).Pin().Get();
	Test.TestNotNull(*FString::Printf(TEXT("%s{%s} is written"), *Archetype.GetTypeText(), Name), Value);
	return Value;
}

void ReportFirstDifference(FAutomationTestBase& Test, const FString& Expected, const FString& Actual)
{
	TArray<FString> ExpectedLines;
	TArray<FString> ActualLines;
	Expected.ParseIntoArrayLines(ExpectedLines, /*bCullEmpty*/ false);
	Actual.ParseIntoArrayLines(ActualLines, /*bCullEmpty*/ false);
	for (int32 Line = 0; Line < FMath::Max(ExpectedLines.Num(), ActualLines.Num()); ++Line)
	{
		const FString* ExpectedLine = ExpectedLines.IsValidIndex(Line) ? &ExpectedLines[Line] : nullptr;
		const FString* ActualLine = ActualLines.IsValidIndex(Line) ? &ActualLines[Line] : nullptr;
		if (ExpectedLine == nullptr || ActualLine == nullptr || *ExpectedLine != *ActualLine)
		{
			Test.AddInfo(FString::Printf(TEXT("FINDING: first difference at line %d: source '%s', regenerated '%s'"),
				Line + 1, ExpectedLine ? **ExpectedLine : TEXT("<none>"), ActualLine ? **ActualLine : TEXT("<none>")));
			return;
		}
	}
}

} // namespace VerseCodeModelArchetypeLocalsTestsPrivate

// -----------------------------------------------------------------------------------------------------
// A body of archetype locals that name each other reads as one archetype per local, with no opaque node.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBodyArchetypeLocalsTest, "System.VerseCodeModel.Body.ArchetypeLocals", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBodyArchetypeLocalsTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelArchetypeLocalsTestsPrivate;

	const FTestScope Scope(IdleRunText, { FString(VocabularyText) });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	TSharedPtr<FVerseCodeModelFunction> Tree;
	const TSharedPtr<FVerseCodeModelBlockExpr> Body = FindTreeBody(*this, Scope, Tree);
	if (!Body.IsValid())
	{
		return false;
	}

	TArray<FString> OpaqueTexts;
	TestEqual(TEXT("No opaque node in the body"), CountOpaque(*Body, OpaqueTexts), 0);
	for (const FString& Text : OpaqueTexts)
	{
		AddInfo(FString::Printf(TEXT("FINDING: opaque: %s"), *Text));
	}

	if (!TestEqual(TEXT("Five archetype locals and the result"), Body->GetStatements().Num(), 6))
	{
		return false;
	}

	if (FVerseCodeModelArchetypeExpr* Idle = ArchetypeLocal(*this, *Body, 0, TEXT("Idle"), TEXT("sequence_player")))
	{
		FVerseCodeModelInvocationExpr* Asset = CastNode<FVerseCodeModelInvocationExpr>(Argument(*this, *Idle, TEXT("Sequence")));
		if (TestNotNull(TEXT("Sequence is a call"), Asset))
		{
			TestEqual(TEXT("asset(...) is spelled as the source"), Asset->ToVerseText(), FString(TEXT("asset(\"/Game/Anim/Idle_Loop\")")));
			AddInfo(FString::Printf(TEXT("FINDING: asset callee path '%s'"), *Asset->GetCalleeVersePath().ToString()));
		}
	}
	ArchetypeLocal(*this, *Body, 1, TEXT("Run"), TEXT("sequence_player"));
	ArchetypeLocal(*this, *Body, 2, TEXT("Lean"), TEXT("sequence_player"));

	if (FVerseCodeModelArchetypeExpr* Blend = ArchetypeLocal(*this, *Body, 3, TEXT("Blend"), TEXT("two_way_blend")))
	{
		FVerseCodeModelIdentifierExpr* InputA = CastNode<FVerseCodeModelIdentifierExpr>(Argument(*this, *Blend, TEXT("InputA")));
		if (TestNotNull(TEXT("InputA is a name"), InputA))
		{
			TestEqual(TEXT("InputA names Idle"), InputA->GetName(), FName(TEXT("Idle")));
			TestEqual(TEXT("InputA resolves to a local"), InputA->GetReferentKind(), EVerseCodeModelReferentKind::Data);
		}

		FVerseCodeModelInvocationExpr* Alpha = CastNode<FVerseCodeModelInvocationExpr>(Argument(*this, *Blend, TEXT("Alpha")));
		if (TestNotNull(TEXT("Alpha is a call"), Alpha))
		{
			AddInfo(FString::Printf(TEXT("FINDING: BindVariable callee path '%s'"), *Alpha->GetCalleeVersePath().ToString()));
			const TArray<TWeakPtr<const FVerseCodeModelExpr>> Arguments = Alpha->GetArguments();
			if (TestEqual(TEXT("BindVariable takes three arguments"), Arguments.Num(), 3))
			{
				const TSharedPtr<const FVerseCodeModelExpr> TypeArgument = Arguments[0].Pin();
				AddInfo(FString::Printf(TEXT("FINDING: BindVariable's first argument reads as %s '%s'"),
					TypeArgument.IsValid() ? LexToString(TypeArgument->GetNodeKind()) : TEXT("nothing"),
					TypeArgument.IsValid() ? *TypeArgument->ToVerseText() : TEXT("")));
			}
		}
	}

	if (FVerseCodeModelArchetypeExpr* Additive = ArchetypeLocal(*this, *Body, 4, TEXT("Additive"), TEXT("apply_additive")))
	{
		FVerseCodeModelArchetypeExpr* Weight = CastNode<FVerseCodeModelArchetypeExpr>(Argument(*this, *Additive, TEXT("AdditiveWeight")));
		if (TestNotNull(TEXT("AdditiveWeight is an archetype"), Weight))
		{
			TestNotNull(TEXT("constant(float){Value := 0.5} is a literal"), CastNode<FVerseCodeModelLiteralExpr>(Argument(*this, *Weight, TEXT("Value"))));
		}
	}

	FVerseCodeModelIdentifierExpr* Root = CastNode<FVerseCodeModelIdentifierExpr>(Body->GetMutableStatement(5).Pin().Get());
	if (TestNotNull(TEXT("The last statement is a name"), Root))
	{
		TestEqual(TEXT("The result is Additive"), Root->GetName(), FName(TEXT("Additive")));
	}

	FString Regenerated;
	if (Scope.RegenerateSource(*this, TEXT("IdleRun"), Regenerated))
	{
		const bool bFixedPoint = Regenerated.Equals(IdleRunText);
		AddInfo(FString::Printf(TEXT("FINDING: the unedited file regenerates %s"), bFixedPoint ? TEXT("byte for byte") : TEXT("changed")));
		if (!bFixedPoint)
		{
			ReportFirstDifference(*this, IdleRunText, Regenerated);
			AddInfo(FString::Printf(TEXT("FINDING: regenerated text:\n%s"), *Regenerated));
		}
	}
	return true;
}

// -----------------------------------------------------------------------------------------------------
// An archetype of a class with a type parameter keeps the type argument in its type text, once, when edited.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBodyParametricArchetypeEditTest, "System.VerseCodeModel.Body.ParametricArchetypeEdit", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBodyParametricArchetypeEditTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelArchetypeLocalsTestsPrivate;

	const FTestScope Scope(IdleRunText, { FString(VocabularyText) });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	TSharedPtr<FVerseCodeModelFunction> Tree;
	const TSharedPtr<FVerseCodeModelBlockExpr> Body = FindTreeBody(*this, Scope, Tree);
	FVerseCodeModelArchetypeExpr* Additive = Body.IsValid() ? ArchetypeLocal(*this, *Body, 4, TEXT("Additive"), TEXT("apply_additive")) : nullptr;
	FVerseCodeModelArchetypeExpr* Weight = Additive != nullptr ? CastNode<FVerseCodeModelArchetypeExpr>(Argument(*this, *Additive, TEXT("AdditiveWeight"))) : nullptr;
	if (!TestNotNull(TEXT("AdditiveWeight is an archetype"), Weight))
	{
		return false;
	}
	TestEqual(TEXT("constant keeps its type argument in its type text"), Weight->GetTypeText(), FString(TEXT("constant(float)")));

	// An edited archetype renders from its type text and arguments instead of its source text.
	FVerseCodeModelLiteralExpr* WeightLiteral = CastNode<FVerseCodeModelLiteralExpr>(Weight->FindMutableArgument(TEXT("Value")).Pin().Get());
	FVerseCodeModelFloatValue* WeightValue = WeightLiteral != nullptr ? CastNode<FVerseCodeModelFloatValue>(WeightLiteral->GetMutableValue().Pin().Get()) : nullptr;
	if (TestNotNull(TEXT("The weight is a float"), WeightValue) && TestTrue(TEXT("The weight is set"), WeightValue->SetValue(0.75).bOk))
	{
		TestEqual(TEXT("The edited constant keeps its type argument once"), Weight->ToVerseText(), FString(TEXT("constant(float){Value := 0.75}")));
		TestTrue(TEXT("The body holds the edited constant"), UE::VerseCodeModel::Tests::StripWhitespace(Tree->GetBodyText()).Contains(TEXT("AdditiveWeight:=constant(float){Value:=0.75}")));
		AddInfo(FString::Printf(TEXT("FINDING: body after the weight edit:\n%s"), *Tree->GetBodyText()));
	}
	return true;
}

// -----------------------------------------------------------------------------------------------------
// An archetype of a class with a type parameter, read from text, is an archetype and not opaque, and can replace an argument.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBodyParametricArchetypeFromTextTest, "System.VerseCodeModel.Body.ParametricArchetypeFromText", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBodyParametricArchetypeFromTextTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelArchetypeLocalsTestsPrivate;

	const FTestScope Scope(IdleRunText, { FString(VocabularyText) });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	TSharedPtr<FVerseCodeModelFunction> Tree;
	const TSharedPtr<FVerseCodeModelBlockExpr> Body = FindTreeBody(*this, Scope, Tree);
	if (!Body.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelExpr> Constant = Tree->ParseExpr(TEXT("constant(float){Value := 0.25}"));
	FVerseCodeModelArchetypeExpr* ConstantArchetype = CastNode<FVerseCodeModelArchetypeExpr>(Constant.Get());
	if (TestNotNull(TEXT("constant(float){...} parses as an archetype"), ConstantArchetype))
	{
		TestEqual(TEXT("constant keeps its type argument in its type text"), ConstantArchetype->GetTypeText(), FString(TEXT("constant(float)")));
		TestNotNull(TEXT("Its value is a literal"), CastNode<FVerseCodeModelLiteralExpr>(Argument(*this, *ConstantArchetype, TEXT("Value"))));
		TestEqual(TEXT("It prints as parsed"), UE::VerseCodeModel::Tests::StripWhitespace(ConstantArchetype->ToVerseText()), FString(TEXT("constant(float){Value:=0.25}")));
	}

	const TSharedPtr<FVerseCodeModelExpr> Binding = Tree->ParseExpr(TEXT("variable_binding(float){Variable := \"Speed\"}"));
	FVerseCodeModelArchetypeExpr* BindingArchetype = CastNode<FVerseCodeModelArchetypeExpr>(Binding.Get());
	if (!TestNotNull(TEXT("variable_binding(float){...} parses as an archetype"), BindingArchetype))
	{
		return false;
	}
	TestEqual(TEXT("variable_binding keeps its type argument in its type text"), BindingArchetype->GetTypeText(), FString(TEXT("variable_binding(float)")));
	Argument(*this, *BindingArchetype, TEXT("Variable"));

	FVerseCodeModelArchetypeExpr* Additive = ArchetypeLocal(*this, *Body, 4, TEXT("Additive"), TEXT("apply_additive"));
	if (Additive != nullptr && TestTrue(TEXT("AdditiveWeight is rebound"), Additive->SetArgument(TEXT("AdditiveWeight"), Binding.ToSharedRef())))
	{
		TestTrue(TEXT("The body holds the binding"), UE::VerseCodeModel::Tests::StripWhitespace(Tree->GetBodyText()).Contains(TEXT("AdditiveWeight:=variable_binding(float){Variable:=\"Speed\"}")));
	}
	return true;
}

// -----------------------------------------------------------------------------------------------------
// An attribute on a local compiles, and is reported as kept or lost by the body model, unedited and edited.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBodyLocalAttributeTest, "System.VerseCodeModel.Body.LocalAttribute", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBodyLocalAttributeTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelArchetypeLocalsTestsPrivate;

	FString Text = IdleRunText;
	const TCHAR* LeanLine = TEXT("        Lean := sequence_player:");
	if (!TestTrue(TEXT("The sample has the Lean line"), Text.Contains(LeanLine)))
	{
		return false;
	}
	Text.ReplaceInline(LeanLine, *FString::Printf(TEXT("        @disabled\n%s"), LeanLine));

	const FTestScope Scope(Text, { FString(VocabularyText) + DisabledAttributeText }, EVerseCodeModelTestRoot::Epic);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	TSharedPtr<FVerseCodeModelFunction> Tree;
	const TSharedPtr<FVerseCodeModelBlockExpr> Body = FindTreeBody(*this, Scope, Tree);
	if (!Body.IsValid())
	{
		return false;
	}

	AddInfo(FString::Printf(TEXT("FINDING: unedited body keeps @disabled: %s"), Tree->GetBodyText().Contains(TEXT("@disabled")) ? TEXT("yes") : TEXT("no")));

	FVerseCodeModelArchetypeExpr* Lean = ArchetypeLocal(*this, *Body, 2, TEXT("Lean"), TEXT("sequence_player"));
	const TSharedPtr<FVerseCodeModelExpr> NewAsset = Tree->ParseExpr(TEXT("asset(\"/Game/Anim/Lean_Other\")"));
	if (Lean != nullptr && TestTrue(TEXT("The new asset parses"), NewAsset.IsValid()) && TestTrue(TEXT("Lean's sequence is set"), Lean->SetArgument(TEXT("Sequence"), NewAsset.ToSharedRef())))
	{
		const FString& EditedBody = Tree->GetBodyText();
		AddInfo(FString::Printf(TEXT("FINDING: edited body keeps @disabled: %s"), EditedBody.Contains(TEXT("@disabled")) ? TEXT("yes") : TEXT("no")));
		AddInfo(FString::Printf(TEXT("FINDING: edited body:\n%s"), *EditedBody));
	}
	return true;
}

#endif // WITH_AUTOMATION_TESTS
