// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DetailsPanel/DetailsPanelDebug.h"

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "DetailsPanel/DetailsPanelNode.h"
#include "DetailsPanel/DetailsPanelTreeBuilder.h"
#include "Misc/StringBuilder.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelDebuggerLog.h"
#include "VerseCodeModelSubsystem.h"

namespace
{

void AppendNodeText(const FDetailsPanelNode& Node, int32 Indent, FStringBuilderBase& OutText)
{
	for (int32 Level = 0; Level < Indent; ++Level)
	{
		OutText.Append(TEXT("  "));
	}

	switch (Node.GetKind())
	{
	case EDetailsPanelNodeKind::Group:
	{
		const FDetailsPanelGroupNode& Group = static_cast<const FDetailsPanelGroupNode&>(Node);
		OutText.Appendf(TEXT("Group '%s'"), *Group.GetLabel());
		if (Group.GetVersePath().IsValid())
		{
			OutText.Appendf(TEXT("  [%s]"), *Group.GetVersePath());
		}
		break;
	}

	case EDetailsPanelNodeKind::Attribute:
	{
		const FDetailsPanelAttributeNode& Attribute = static_cast<const FDetailsPanelAttributeNode&>(Node);
		OutText.Appendf(TEXT("Attribute @%s%s  [%s]"), *Attribute.GetName(), *Attribute.MakeArgumentsText(), *Attribute.GetClassVersePath());
		break;
	}

	case EDetailsPanelNodeKind::Field:
	{
		const FDetailsPanelFieldNode& Field = static_cast<const FDetailsPanelFieldNode&>(Node);

		OutText.Appendf(TEXT("Field %s"), *Field.GetName().ToString());

		const TSharedPtr<const FVerseCodeModelValue> Value = Field.ResolveValue();
		const TSharedPtr<const FVerseCodeModelArchetypeValue> Archetype =
			CastNode<FVerseCodeModelArchetypeValue>(Value);

		if (!Value.IsValid())
		{
			OutText.Append(TEXT("  <unresolved>"));
		}
		else if (!Archetype.IsValid())
		{
			// An archetype's own text would just restate the children printed below it.
			OutText.Appendf(TEXT(" = %s"), *Value->ToDisplayString());
		}

		if (Archetype.IsValid() && Archetype->GetTypeVersePath().IsValid())
		{
			OutText.Appendf(TEXT("  -> %s"), *Archetype->GetTypeVersePath());
		}

		// Only on the field itself: every row under an inherited field is inherited too, and repeating
		// it down the subtree would say nothing the parent has not.
		if (Field.IsRootField() && Field.IsInherited())
		{
			OutText.Appendf(TEXT("  (inherited from %s)"), *Field.GetVersePath());
		}
		break;
	}

	case EDetailsPanelNodeKind::Function:
	{
		const FDetailsPanelFunctionNode& FunctionNode = static_cast<const FDetailsPanelFunctionNode&>(Node);

		OutText.Appendf(TEXT("Function %s"), *FunctionNode.GetName().ToString());

		const TSharedPtr<const FVerseCodeModelFunction> Function = FunctionNode.ResolveFunction();
		if (Function.IsValid())
		{
			OutText.Appendf(TEXT("%s:%s"), *Function->GetParametersText(), *Function->GetReturnTypeText());
		}
		else
		{
			OutText.Append(TEXT("  <unresolved>"));
		}

		if (FunctionNode.IsInherited())
		{
			OutText.Appendf(TEXT("  (inherited from %s)"), *FunctionNode.GetVersePath());
		}
		break;
	}

	case EDetailsPanelNodeKind::Expression:
	{
		const FDetailsPanelExpressionNode& ExpressionNode = static_cast<const FDetailsPanelExpressionNode&>(Node);

		OutText.Appendf(TEXT("Expression %s %s"), *ExpressionNode.GetStepLabel(), LexToString(ExpressionNode.GetExprKind()));

		if (const FVerseCodeModelExpr* Expr = ExpressionNode.ResolveExpr())
		{
			FString FirstLine = Expr->ToVerseText();
			int32 LineEnd = INDEX_NONE;
			if (FirstLine.FindChar(TEXT('\n'), LineEnd))
			{
				FirstLine.LeftInline(LineEnd);
			}
			OutText.Appendf(TEXT(" | %s"), *FirstLine);
		}
		else
		{
			OutText.Append(TEXT("  <unresolved>"));
		}
		break;
	}
	}

	OutText.Append(TEXT("\n"));

	for (const TSharedRef<FDetailsPanelNode>& Child : Node.GetChildren())
	{
		AppendNodeText(*Child, Indent + 1, OutText);
	}
}

} // namespace

namespace UE::VerseCodeModelDebugger
{

void PrintDetailsPanelTreeCommand(const TArray<FString>& Args)
{
	if (Args.IsEmpty())
	{
		UE_LOGF(LogVerseCodeModelDebugger, Error,
			"Usage: vce.CodeModelDebugger.DetailsPanelPrintTree /Domain/Module/class_name");
		return;
	}

	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr)
	{
		UE_LOGF(LogVerseCodeModelDebugger, Error, "No VerseCodeModel subsystem - no editor?");
		return;
	}

	const FVerseCodeModel& CodeModel = CodeModelSubsystem->GetCodeModel();

	const TSharedPtr<FDetailsPanelGroupNode> Root =
		FDetailsPanelTreeBuilder::BuildScopeTree(CodeModel, MakeVersePath(Args[0]));
	if (!Root.IsValid())
	{
		UE_LOGF(LogVerseCodeModelDebugger, Error, "No class at Verse path '%ls'.", *Args[0]);
		return;
	}

	// Built as one block and logged once, so the tree can be copied out of the log intact rather than
	// interleaved with whatever else is logging.
	TStringBuilder<4096> Text;
	Text.Append(TEXT("\n"));
	AppendNodeText(*Root, 0, Text);

	UE_LOGF(LogVerseCodeModelDebugger, Display, "Details panel tree for '%ls':%ls", *Args[0], Text.ToString());
}

} // namespace UE::VerseCodeModelDebugger
