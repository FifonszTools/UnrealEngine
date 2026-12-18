// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseCodeModelBodyDump.h"

#include "Containers/Array.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelMember.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"

namespace UE::VerseCodeModelDebugger
{

namespace BodyDumpPrivate
{
	constexpr int32 SourceTextColumnWidth = 72;

	FString FirstLine(const FString& Text)
	{
		int32 NewLineIndex = INDEX_NONE;
		FString Line = Text.FindChar(TEXT('\n'), NewLineIndex) ? Text.Left(NewLineIndex) : Text;
		Line.TrimEndInline();
		if (Line.Len() > SourceTextColumnWidth)
		{
			Line = Line.Left(SourceTextColumnWidth - 1) + TEXT("\u2026");
		}
		return Line;
	}

	const TCHAR* ToString(EVerseCodeModelLoopForm Form)
	{
		switch (Form)
		{
		case EVerseCodeModelLoopForm::Loop: return TEXT("loop");
		case EVerseCodeModelLoopForm::For: return TEXT("for");
		case EVerseCodeModelLoopForm::First: return TEXT("first");
		default: return TEXT("?");
		}
	}

	const TCHAR* ToString(EVerseCodeModelReferentKind Kind)
	{
		switch (Kind)
		{
		case EVerseCodeModelReferentKind::Unresolved: return TEXT("Unresolved");
		case EVerseCodeModelReferentKind::Data: return TEXT("Data");
		case EVerseCodeModelReferentKind::Function: return TEXT("Function");
		case EVerseCodeModelReferentKind::Class: return TEXT("Class");
		case EVerseCodeModelReferentKind::Module: return TEXT("Module");
		case EVerseCodeModelReferentKind::Enumeration: return TEXT("Enumeration");
		case EVerseCodeModelReferentKind::Enumerator: return TEXT("Enumerator");
		case EVerseCodeModelReferentKind::Self: return TEXT("Self");
		default: return TEXT("?");
		}
	}

	/** `[3]`, `Then`, or `Parent{child_a}` for an archetype member step. */
	FString StepText(const TOptional<FVerseCodeModelNodeStep>& Step)
	{
		if (!Step.IsSet())
		{
			return TEXT("?");
		}
		if (Step->IsIndex())
		{
			return FString::Printf(TEXT("[%d]"), Step->Index);
		}

		FString Text = Step->Slot.ToString();
		if (Step->OwnerTypeVersePath.IsValid())
		{
			Text += FString::Printf(TEXT("{%s}"), *GetVersePathLeaf(Step->OwnerTypeVersePath));
		}
		if (Step->bImplied)
		{
			Text += TEXT("~");
		}
		return Text;
	}

	FString DescribeExpr(const FVerseCodeModelExpr& Expr)
	{
		switch (Expr.GetNodeKind())
		{
		case EVerseCodeModelNodeKind::Block:
			return static_cast<const FVerseCodeModelBlockExpr&>(Expr).IsInline() ? TEXT("inline") : FString();
		case EVerseCodeModelNodeKind::Loop:
			return ToString(static_cast<const FVerseCodeModelLoopExpr&>(Expr).GetForm());
		case EVerseCodeModelNodeKind::Definition:
		{
			const FVerseCodeModelDefinitionExpr& Definition = static_cast<const FVerseCodeModelDefinitionExpr&>(Expr);
			FString Text = Definition.IsVar() ? TEXT("var ") : TEXT("");
			Text += Definition.GetName().ToString();
			if (!Definition.GetDeclaredTypeText().IsEmpty())
			{
				Text += TEXT(":") + Definition.GetDeclaredTypeText();
			}
			return Text;
		}
		case EVerseCodeModelNodeKind::Assignment:
			return TEXT("set ") + static_cast<const FVerseCodeModelAssignmentExpr&>(Expr).GetOperator();
		case EVerseCodeModelNodeKind::Invocation:
		{
			const FVerseCodeModelInvocationExpr& Call = static_cast<const FVerseCodeModelInvocationExpr&>(Expr);
			FString Text = Call.GetBracketing() == EVerseCodeModelBracketing::Square ? TEXT("[] ") : TEXT("() ");
			Text += FString::Printf(TEXT("%d args"), Call.GetArguments().Num());
			if (Call.GetCalleeVersePath().IsValid())
			{
				Text += TEXT(" -> ") + Call.GetCalleeVersePath().ToString();
			}
			return Text;
		}
		case EVerseCodeModelNodeKind::ArchetypeExpr:
		{
			const FVerseCodeModelArchetypeExpr& Archetype = static_cast<const FVerseCodeModelArchetypeExpr&>(Expr);
			FString Text = Archetype.GetTypeText();
			if (Archetype.GetTypeVersePath().IsValid())
			{
				Text += TEXT(" -> ") + Archetype.GetTypeVersePath().ToString();
			}
			return Text;
		}
		case EVerseCodeModelNodeKind::Identifier:
		{
			const FVerseCodeModelIdentifierExpr& Identifier = static_cast<const FVerseCodeModelIdentifierExpr&>(Expr);
			FString Text = Identifier.GetQualifier().IsEmpty()
				? Identifier.GetName().ToString()
				: FString::Printf(TEXT("(%s:)%s"), *Identifier.GetQualifier(), *Identifier.GetName().ToString());
			Text += FString::Printf(TEXT(" : %s"), ToString(Identifier.GetReferentKind()));
			if (Identifier.GetReferentVersePath().IsValid())
			{
				Text += TEXT(" -> ") + Identifier.GetReferentVersePath().ToString();
			}
			return Text;
		}
		case EVerseCodeModelNodeKind::Cast:
			return static_cast<const FVerseCodeModelCastExpr&>(Expr).IsFallible() ? TEXT("[] fallible") : TEXT("()");
		case EVerseCodeModelNodeKind::Literal:
		{
			const TSharedPtr<const FVerseCodeModelValue> Value = static_cast<const FVerseCodeModelLiteralExpr&>(Expr).GetValue().Pin();
			const TOptional<FString> ValueText = Value->ToVerseText();
			return FString::Printf(TEXT("%s %s"), LexToString(Value->GetNodeKind()), ValueText.IsSet() ? **ValueText : TEXT("<no text>"));
		}
		case EVerseCodeModelNodeKind::ArrayExpr:
			return FString::Printf(TEXT("%d elements"), static_cast<const FVerseCodeModelArrayExpr&>(Expr).GetElements().Num());
		case EVerseCodeModelNodeKind::Operator:
			return static_cast<const FVerseCodeModelOperatorExpr&>(Expr).GetOperator();
		case EVerseCodeModelNodeKind::Opaque:
			return static_cast<const FVerseCodeModelOpaqueExpr&>(Expr).GetAstNodeName();
		default:
			return FString();
		}
	}

	void AppendIndent(FString& Out, int32 Depth)
	{
		for (int32 Index = 0; Index < Depth; ++Index)
		{
			Out += TEXT("  ");
		}
	}

	void PrintNode(FString& Out, const FVerseCodeModelNode& Node, const FString& Step, int32 Depth)
	{
		const FVerseCodeModelExpr* Expr = CastNode<FVerseCodeModelExpr>(&Node);

		FString Line;
		AppendIndent(Line, Depth);
		Line += Step;
		Line += TEXT(" ");
		Line += LexToString(Node.GetNodeKind());

		if (Expr == nullptr)
		{
			// A Literal's child is the value it wraps, which is no expression: one line, its members not walked.
			const FVerseCodeModelValue* Value = CastNode<FVerseCodeModelValue>(&Node);
			const TOptional<FString> ValueText = Value != nullptr ? Value->ToVerseText() : TOptional<FString>();
			if (ValueText.IsSet())
			{
				Line += TEXT(" ") + *ValueText;
			}
			Out += Line + TEXT("\n");
			return;
		}

		const FString Detail = DescribeExpr(*Expr);
		if (!Detail.IsEmpty())
		{
			Line += TEXT(" ") + Detail;
		}
		if (Expr->IsModified())
		{
			Line += TEXT(" *modified*");
		}

		const TOptional<FVerseCodeModelNodePath> Path = Expr->GetNodePath();
		Line += FString::Printf(TEXT("    @%s"), Path.IsSet() ? *Path->ToString() : TEXT("<detached>"));

		if (!Expr->GetPrefixComment().IsEmpty())
		{
			Line += TEXT("    # ") + FirstLine(Expr->GetPrefixComment());
		}
		if (!Expr->GetSourceText().IsEmpty())
		{
			Line += TEXT("    | ") + FirstLine(Expr->GetSourceText());
		}
		Out += Line + TEXT("\n");

		TArray<const FVerseCodeModelNode*> Children;
		Expr->GetChildNodes(Children);
		for (const FVerseCodeModelNode* Child : Children)
		{
			PrintNode(Out, *Child, StepText(Expr->GetStepTo(*Child)), Depth + 1);
		}
	}

	const TCHAR* ToString(EVerseCodeModelFunctionImplementation Implementation)
	{
		switch (Implementation)
		{
		case EVerseCodeModelFunctionImplementation::Declared: return TEXT("Declared");
		case EVerseCodeModelFunctionImplementation::Missing: return TEXT("Missing");
		case EVerseCodeModelFunctionImplementation::Native: return TEXT("Native");
		default: return TEXT("?");
		}
	}
} // namespace BodyDumpPrivate

FString PrintFunctionBodies(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath)
{
	using namespace BodyDumpPrivate;

	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(VersePath).Pin();
	if (!Class.IsValid())
	{
		return FString();
	}

	FString Out;
	Out += FString::Printf(TEXT("Function bodies of %s as the code model extracted them.\n"), *VersePath.ToString());
	Out += TEXT("Line: <step> <kind> <detail>    @<node path>    # <prefix comment>    | <first line of source text>\n");
	Out += TEXT("Step: [n] a list position, Name a slot, Name{owner} an archetype member, ~ an implied slot left out of the path.\n");

	const TArray<TSharedRef<const FVerseCodeModelFunction>> Functions = Class->GetFunctions();
	if (Functions.IsEmpty())
	{
		Out += TEXT("\nThe class declares no function.\n");
		return Out;
	}

	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Functions)
	{
		Out += FString::Printf(TEXT("\n%s%s  [%s]"), *Function->GetName().ToString(), *Function->GetSignature(), ToString(Function->GetImplementation()));

		const TSharedPtr<const FVerseCodeModelBlockExpr> Body = Function->GetBody().Pin();
		if (!Body.IsValid())
		{
			Out += Function->GetImplementation() == EVerseCodeModelFunctionImplementation::Declared
				? TEXT("  no tree: the declaration is removed, or its text does not parse.\n")
				: TEXT("  no tree: no body to extract.\n");
			continue;
		}

		Out += TEXT("\n");
		PrintNode(Out, *Body, TEXT("Body~"), 1);
	}

	return Out;
}

} // namespace UE::VerseCodeModelDebugger
